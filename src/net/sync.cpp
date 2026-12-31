#include "net/net.h"

#include <algorithm>
#include <cstring>

namespace octa::net {

namespace {

constexpr std::size_t kMaxSnapshotFields = 4096;
constexpr std::size_t kMaxHttpHeaders = 64;
constexpr std::size_t kMaxHttpSize = 65536;
constexpr char kWsGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

bool put_varint(std::vector<u8> &out, u32 v)
{
    for (int i = 0; i < 5; ++i) {
        u8 b = static_cast<u8>(v & 0x7Fu);
        v >>= 7;
        out.push_back(static_cast<u8>(b | (v ? 0x80u : 0u)));
        if (!v) return true;
    }
    return false;
}

bool get_varint(const u8 *data, std::size_t len, std::size_t &pos, u32 &out)
{
    u32 v = 0;
    for (int i = 0; i < 5; ++i) {
        if (pos >= len) return false;
        u8 b = data[pos++];
        if (i == 4 && (b & 0xF0u) != 0) return false;
        v |= static_cast<u32>(b & 0x7Fu) << (7 * i);
        if ((b & 0x80u) == 0) {
            out = v;
            return true;
        }
    }
    return false;
}

std::size_t mask_bytes(std::size_t field_count)
{
    return (field_count + 7) / 8;
}

bool mask_has(const std::vector<u8> &mask, std::size_t i)
{
    std::size_t byte = i / 8;
    return byte < mask.size() && (mask[byte] & (1u << (i % 8))) != 0;
}

void mask_set(std::vector<u8> &mask, std::size_t i)
{
    mask[i / 8] = static_cast<u8>(mask[i / 8] | (1u << (i % 8)));
}

std::vector<u8> full_mask(std::size_t field_count)
{
    std::vector<u8> mask(mask_bytes(field_count), 0xFF);
    std::size_t rem = field_count % 8;
    if (rem != 0 && !mask.empty()) mask.back() = static_cast<u8>((1u << rem) - 1u);
    return mask;
}

u32 rotl32(u32 v, int n)
{
    return (v << n) | (v >> (32 - n));
}

std::array<u32, 5> sha1(const u8 *data, std::size_t len)
{
    std::array<u32, 5> h{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    std::vector<u8> msg(data, data + len);
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0);
    u64 bit_len = static_cast<u64>(len) * 8;
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<u8>((bit_len >> (8 * i)) & 0xFF));

    for (std::size_t off = 0; off < msg.size(); off += 64) {
        u32 w[80];
        for (int i = 0; i < 16; ++i) {
            const u8 *p = msg.data() + off + i * 4;
            w[i] = (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
                   (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
        }
        for (int i = 16; i < 80; ++i) w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            u32 f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            u32 t = rotl32(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl32(b, 30);
            b = a;
            a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    return h;
}

std::string ascii_lower(const std::string &s)
{
    std::string out = s;
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

}  // namespace

// ---------- DeltaEncoder ----------

DeltaEncoder::DeltaEncoder(std::size_t field_count)
    : field_count_(std::min(field_count, kMaxSnapshotFields))
{
    last_.mask = full_mask(field_count_);
    last_.fields.assign(field_count_, 0);
}

Status DeltaEncoder::encode(const Snapshot &full, Snapshot &delta_out)
{
    if (full.fields.size() != field_count_) return Status::InvalidArgument;
    bool full_needed = !has_base_ || full.tick < last_.tick ||
                       last_.fields.size() != field_count_;
    if (full_needed) {
        delta_out.tick = full.tick;
        delta_out.base_tick = 0;
        delta_out.mask = full_mask(field_count_);
        delta_out.fields = full.fields;
        last_ = full;
        last_.mask = delta_out.mask;
        has_base_ = true;
        return Status::Ok;
    }
    delta_out.tick = full.tick;
    delta_out.base_tick = last_.tick;
    delta_out.mask.assign(mask_bytes(field_count_), 0);
    delta_out.fields.clear();
    for (std::size_t i = 0; i < field_count_; ++i) {
        if (full.fields[i] != last_.fields[i]) {
            mask_set(delta_out.mask, i);
            delta_out.fields.push_back(full.fields[i]);
        }
    }
    last_ = full;
    last_.mask = full_mask(field_count_);
    return Status::Ok;
}

Status DeltaEncoder::decode(const Snapshot &delta, const Snapshot &base, Snapshot &full_out) const
{
    if (delta.mask.size() != mask_bytes(field_count_)) return Status::BadPacket;
    std::size_t changed = 0;
    for (std::size_t i = 0; i < field_count_; ++i) if (mask_has(delta.mask, i)) ++changed;
    if (delta.fields.size() != changed) return Status::BadPacket;
    if (delta.base_tick != 0 &&
        (base.fields.size() != field_count_ || base.tick != delta.base_tick)) return Status::BadPacket;

    full_out.tick = delta.tick;
    full_out.base_tick = delta.base_tick;
    full_out.mask = full_mask(field_count_);
    if (delta.base_tick == 0) {
        full_out.fields = delta.fields;
        return Status::Ok;
    }
    full_out.fields = base.fields;
    std::size_t k = 0;
    for (std::size_t i = 0; i < field_count_; ++i) {
        if (mask_has(delta.mask, i)) full_out.fields[i] = delta.fields[k++];
    }
    return Status::Ok;
}

Status DeltaEncoder::serialize(const Snapshot &snap, std::vector<u8> &out) const
{
    if (snap.fields.size() > kMaxSnapshotFields || snap.mask.size() != mask_bytes(field_count_))
        return Status::InvalidArgument;
    out.clear();
    if (!put_varint(out, snap.tick) || !put_varint(out, snap.base_tick) ||
        !put_varint(out, static_cast<u32>(snap.mask.size()))) {
        return Status::TooLarge;
    }
    out.insert(out.end(), snap.mask.begin(), snap.mask.end());
    if (!put_varint(out, static_cast<u32>(snap.fields.size()))) return Status::TooLarge;
    for (u32 v : snap.fields) {
        if (!put_varint(out, v)) return Status::TooLarge;
    }
    return Status::Ok;
}

Status DeltaEncoder::deserialize(const u8 *data, std::size_t len, Snapshot &out) const
{
    if (!data || len == 0) return Status::BadPacket;
    std::size_t pos = 0;
    Snapshot s;
    u32 mask_len = 0, field_len = 0;
    if (!get_varint(data, len, pos, s.tick) ||
        !get_varint(data, len, pos, s.base_tick) ||
        !get_varint(data, len, pos, mask_len)) return Status::BadPacket;
    if (mask_len != mask_bytes(field_count_) || mask_len > len - pos) return Status::BadPacket;
    s.mask.assign(data + pos, data + pos + mask_len);
    pos += mask_len;
    if (!get_varint(data, len, pos, field_len)) return Status::BadPacket;
    if (field_len > kMaxSnapshotFields || field_len > len - pos) return Status::BadPacket;
    s.fields.reserve(field_len);
    for (u32 i = 0; i < field_len; ++i) {
        u32 v = 0;
        if (!get_varint(data, len, pos, v)) return Status::BadPacket;
        s.fields.push_back(v);
    }
    out = std::move(s);
    return Status::Ok;
}

void DeltaEncoder::reset()
{
    has_base_ = false;
    last_.tick = 0;
    last_.base_tick = 0;
    last_.mask = full_mask(field_count_);
    last_.fields.assign(field_count_, 0);
}

// ---------- ServerAuthority ----------

ServerAuthority::ServerAuthority(std::size_t field_count)
    : field_count_(std::min(field_count, kMaxSnapshotFields))
{
    state_.mask = full_mask(field_count_);
    state_.fields.assign(field_count_, 0);
    inputs_.resize(kMaxPeers + 1);
}

Snapshot ServerAuthority::apply_inputs(const Snapshot &base,
                                       const std::vector<InputCommand> &cmds) const
{
    if (hooks.step_simulation) {
        return hooks.step_simulation(base.tick, cmds, base);
    }
    Snapshot out = base;
    if (out.fields.size() != field_count_) {
        out.fields.assign(field_count_, 0);
        out.mask = full_mask(field_count_);
    }
    for (const auto &c : cmds) {
        if (field_count_ > 0) out.fields[0] += c.move_x;
        if (field_count_ > 1) out.fields[1] += c.move_y;
    }
    return out;
}

Status ServerAuthority::submit_input(u32 peer_id, const InputCommand &cmd)
{
    if (peer_id == 0 || peer_id > kMaxPeers) return Status::InvalidArgument;
    bool ok = cmd.move_x <= 4096u && cmd.move_y <= 4096u && cmd.buttons <= 0xFFFFu;
    if (hooks.validate_input && !hooks.validate_input(peer_id, cmd)) ok = false;
    if (!ok) {
        ++rejected_;
        return Status::BadPacket;
    }
    auto &q = inputs_[peer_id];
    if (q.size() >= 64) q.erase(q.begin());
    InputCommand stored = cmd;
    stored.peer_id = peer_id;
    q.push_back(stored);
    return Status::Ok;
}

Status ServerAuthority::step(u32 tick)
{
    std::vector<InputCommand> all;
    for (const auto &q : inputs_) {
        all.insert(all.end(), q.begin(), q.end());
    }
    for (auto &q : inputs_) q.clear();
    state_ = apply_inputs(state_, all);
    state_.tick = tick;
    state_.base_tick = 0;
    state_.mask = full_mask(field_count_);
    return Status::Ok;
}

Status ServerAuthority::restore(const Snapshot &state)
{
    if (state.fields.size() != field_count_) return Status::InvalidArgument;
    state_ = state;
    state_.mask = full_mask(field_count_);
    state_.base_tick = 0;
    for (auto &q : inputs_) q.clear();
    return Status::Ok;
}

const std::vector<InputCommand> &ServerAuthority::pending_inputs(u32 peer_id) const
{
    static const std::vector<InputCommand> empty;
    if (peer_id == 0 || peer_id >= inputs_.size()) return empty;
    return inputs_[peer_id];
}

Status ServerAuthority::predict(u32 tick, const InputCommand &cmd, Snapshot &predicted_out) const
{
    if (cmd.move_x > 4096u || cmd.move_y > 4096u || cmd.buttons > 0xFFFFu)
        return Status::BadPacket;
    predicted_out = apply_inputs(state_, {cmd});
    predicted_out.tick = tick;
    return Status::Ok;
}

Status ServerAuthority::reconcile(const Snapshot &authoritative,
                                  const std::vector<InputCommand> &unacked_inputs,
                                  Snapshot &corrected_out, u32 &mismatches) const
{
    if (authoritative.fields.size() != field_count_) return Status::InvalidArgument;
    corrected_out = apply_inputs(authoritative, unacked_inputs);
    mismatches = 0;
    for (std::size_t i = 0; i < field_count_; ++i) {
        if (corrected_out.fields[i] != authoritative.fields[i]) ++mismatches;
    }
    if (mismatches && hooks.on_mismatch) hooks.on_mismatch(authoritative, corrected_out);
    return Status::Ok;
}

// ---------- HTTP/1.1 ----------

const std::string *HttpMessage::header(const char *name) const
{
    if (!name) return nullptr;
    std::string want = ascii_lower(name);
    for (const auto &kv : headers) {
        if (ascii_lower(kv.first) == want) return &kv.second;
    }
    return nullptr;
}

bool parse_http(const std::vector<u8> &raw, HttpMessage &out)
{
    if (raw.empty() || raw.size() > kMaxHttpSize) return false;
    const std::string text(reinterpret_cast<const char *>(raw.data()), raw.size());
    std::size_t sep = text.find("\r\n\r\n");
    if (sep == std::string::npos) return false;
    std::string head = text.substr(0, sep);
    out.body.assign(raw.begin() + static_cast<std::ptrdiff_t>(sep + 4), raw.end());
    out.headers.clear();
    out.method.clear();
    out.target.clear();
    out.status_code = 0;

    std::size_t line_end = head.find("\r\n");
    std::string first = head.substr(0, line_end == std::string::npos ? head.size() : line_end);
    if (first.empty() || first.size() > 4096) return false;
    std::size_t sp1 = first.find(' ');
    if (sp1 == std::string::npos) return false;
    std::string token = first.substr(0, sp1);
    if (token.size() >= 5 && token.substr(0, 5) == "HTTP/") {
        std::size_t sp2 = first.find(' ', sp1 + 1);
        if (sp2 == std::string::npos || sp2 - (sp1 + 1) != 3) return false;
        for (std::size_t i = sp1 + 1; i < sp2; ++i) {
            if (first[i] < '0' || first[i] > '9') return false;
            out.status_code = out.status_code * 10 + static_cast<u32>(first[i] - '0');
        }
        out.method = token;
        out.target = first.substr(sp2 + 1);
    } else {
        std::size_t sp2 = first.find(' ', sp1 + 1);
        if (sp2 == std::string::npos) return false;
        out.method = token;
        out.target = first.substr(sp1 + 1, sp2 - sp1 - 1);
    }

    std::size_t pos = line_end == std::string::npos ? head.size() : line_end + 2;
    while (pos < head.size()) {
        std::size_t end = head.find("\r\n", pos);
        if (end == std::string::npos) end = head.size();
        std::string line = head.substr(pos, end - pos);
        if (line.size() > 4096 || out.headers.size() >= kMaxHttpHeaders) return false;
        std::size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) return false;
        std::string value = line.substr(colon + 1);
        std::size_t b = 0, e = value.size();
        while (b < e && value[b] == ' ') ++b;
        while (e > b && (value[e - 1] == ' ' || value[e - 1] == '\r')) --e;
        out.headers.emplace_back(line.substr(0, colon), value.substr(b, e - b));
        pos = end == head.size() ? end : end + 2;
    }
    if (const std::string *cl = out.header("Content-Length")) {
        unsigned long long want = 0;
        for (char c : *cl) {
            if (c < '0' || c > '9') return false;
            want = want * 10 + static_cast<unsigned long long>(c - '0');
            if (want > kMaxHttpSize) return false;
        }
        if (out.body.size() < want) return false;
    }
    return true;
}

bool encode_http(const HttpMessage &msg, std::vector<u8> &out)
{
    out.clear();
    std::string head;
    if (msg.status_code != 0) {
        head = "HTTP/1.1 " + std::to_string(msg.status_code) + " " + msg.target + "\r\n";
    } else {
        if (msg.method.empty() || msg.target.empty()) return false;
        head = msg.method + " " + msg.target + " HTTP/1.1\r\n";
    }
    for (const auto &kv : msg.headers) {
        if (kv.first.empty() || kv.first.find('\r') != std::string::npos ||
            kv.first.find('\n') != std::string::npos ||
            kv.second.find('\r') != std::string::npos ||
            kv.second.find('\n') != std::string::npos) return false;
        head += kv.first + ": " + kv.second + "\r\n";
    }
    head += "\r\n";
    out.assign(head.begin(), head.end());
    if (out.size() + msg.body.size() > kMaxHttpSize) return false;
    out.insert(out.end(), msg.body.begin(), msg.body.end());
    return true;
}

// ---------- WebSocket RFC6455 ----------

std::string ws_base64(const void *data, std::size_t len)
{
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const u8 *p = static_cast<const u8 *>(data);
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 3 <= len) {
        u32 v = (static_cast<u32>(p[i]) << 16) | (static_cast<u32>(p[i + 1]) << 8) | p[i + 2];
        out.push_back(table[(v >> 18) & 63]);
        out.push_back(table[(v >> 12) & 63]);
        out.push_back(table[(v >> 6) & 63]);
        out.push_back(table[v & 63]);
        i += 3;
    }
    if (i < len) {
        u32 v = static_cast<u32>(p[i]) << 16;
        if (i + 1 < len) v |= static_cast<u32>(p[i + 1]) << 8;
        out.push_back(table[(v >> 18) & 63]);
        out.push_back(table[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? table[(v >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

std::string ws_accept_key(const char *client_key)
{
    if (!client_key) return {};
    std::string input(client_key);
    input += kWsGuid;
    auto digest = sha1(reinterpret_cast<const u8 *>(input.data()), input.size());
    u8 bytes[20];
    for (int i = 0; i < 5; ++i) {
        for (int j = 0; j < 4; ++j) {
            bytes[i * 4 + j] = static_cast<u8>((digest[i] >> (24 - 8 * j)) & 0xFF);
        }
    }
    return ws_base64(bytes, sizeof(bytes));
}

bool encode_ws_frame(const WebSocketFrame &f, std::vector<u8> &out)
{
    u8 op = static_cast<u8>(f.opcode);
    if (op > 15) return false;
    if (f.payload.size() > kWsMaxPayload) return false;
    if (f.masked && f.opcode != WsOpcode::Text && f.opcode != WsOpcode::Binary &&
        f.opcode != WsOpcode::Close && f.opcode != WsOpcode::Ping && f.opcode != WsOpcode::Pong &&
        f.opcode != WsOpcode::Continuation) return false;
    out.clear();
    out.push_back(static_cast<u8>((f.fin ? 0x80u : 0u) | op));
    std::size_t n = f.payload.size();
    if (n < 126) {
        out.push_back(static_cast<u8>((f.masked ? 0x80u : 0u) | n));
    } else if (n <= 65535) {
        out.push_back(static_cast<u8>((f.masked ? 0x80u : 0u) | 126u));
        out.push_back(static_cast<u8>((n >> 8) & 0xFF));
        out.push_back(static_cast<u8>(n & 0xFF));
    } else {
        out.push_back(static_cast<u8>((f.masked ? 0x80u : 0u) | 127u));
        u64 v = n;
        for (int i = 7; i >= 0; --i) out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFF));
    }
    if (f.masked) out.insert(out.end(), f.mask_key.begin(), f.mask_key.end());
    for (std::size_t i = 0; i < n; ++i) {
        u8 b = f.payload[i];
        if (f.masked) b = static_cast<u8>(b ^ f.mask_key[i % 4]);
        out.push_back(b);
    }
    return true;
}

bool decode_ws_frame(const u8 *data, std::size_t len, WebSocketFrame &out,
                     std::size_t &consumed, bool require_mask)
{
    consumed = 0;
    if (!data || len < 2) return false;
    out.fin = (data[0] & 0x80u) != 0;
    u8 op = data[0] & 0x0Fu;
    if (op > 10) return false;
    out.opcode = static_cast<WsOpcode>(op);
    out.masked = (data[1] & 0x80u) != 0;
    if (require_mask && !out.masked) return false;
    u64 n = data[1] & 0x7Fu;
    std::size_t pos = 2;
    if (n == 126) {
        if (len < pos + 2) return false;
        n = (static_cast<u64>(data[pos]) << 8) | data[pos + 1];
        pos += 2;
    } else if (n == 127) {
        if (len < pos + 8) return false;
        n = 0;
        for (int i = 0; i < 8; ++i) n = (n << 8) | data[pos + static_cast<std::size_t>(i)];
        pos += 8;
    }
    if (n > kWsMaxPayload) return false;
    if (out.masked) {
        if (len < pos + 4) return false;
        std::memcpy(out.mask_key.data(), data + pos, 4);
        pos += 4;
    } else {
        out.mask_key = {};
    }
    if (n > len - pos) return false;
    out.payload.resize(static_cast<std::size_t>(n));
    for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
        u8 b = data[pos + i];
        if (out.masked) b = static_cast<u8>(b ^ out.mask_key[i % 4]);
        out.payload[i] = b;
    }
    consumed = pos + static_cast<std::size_t>(n);
    return true;
}

bool ws_handshake_request(const char *host, const char *path, const char *key, std::vector<u8> &out)
{
    if (!host || !path || !key) return false;
    HttpMessage req;
    req.method = "GET";
    req.target = path;
    req.headers.emplace_back("Host", host);
    req.headers.emplace_back("Upgrade", "websocket");
    req.headers.emplace_back("Connection", "Upgrade");
    req.headers.emplace_back("Sec-WebSocket-Key", key);
    req.headers.emplace_back("Sec-WebSocket-Version", "13");
    return encode_http(req, out);
}

bool ws_handshake_response(const char *accept, std::vector<u8> &out)
{
    if (!accept) return false;
    HttpMessage resp;
    resp.status_code = 101;
    resp.target = "Switching Protocols";
    resp.headers.emplace_back("Upgrade", "websocket");
    resp.headers.emplace_back("Connection", "Upgrade");
    resp.headers.emplace_back("Sec-WebSocket-Accept", accept);
    return encode_http(resp, out);
}

namespace {

bool iequals_ci(const std::string &a, const char *b)
{
    std::size_t i = 0;
    for (; i < a.size() && b[i]; ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return i == a.size() && b[i] == '\0';
}

bool icontains_ci(const std::string &a, const char *needle)
{
    if (!needle || !*needle) return false;
    std::size_t n = std::strlen(needle);
    if (a.size() < n) return false;
    for (std::size_t i = 0; i + n <= a.size(); ++i) {
        std::size_t j = 0;
        for (; j < n; ++j) {
            char x = a[i + j], y = needle[j];
            if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
            if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
            if (x != y) break;
        }
        if (j == n) return true;
    }
    return false;
}

i32 clamp_i32(i32 v, i32 lo, i32 hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace

Snapshot KinematicSimulation::step(u32 tick, const std::vector<InputCommand> &cmds,
                                   const Snapshot &base) const
{
    Snapshot s = base;
    bool uninitialized = std::all_of(s.fields.begin(), s.fields.end(), [](u32 v) { return v == 0; });
    if (s.fields.size() < 4 || uninitialized) s.fields = {128, 128, 128, 128};
    KinematicParams p = params;
    p.max_speed = std::max(0, p.max_speed);
    p.damping_pct = clamp_i32(p.damping_pct, 0, 100);
    if (p.min_pos > p.max_pos) std::swap(p.min_pos, p.max_pos);
    for (const auto &cmd : cmds) {
        i32 dx = clamp_i32(static_cast<i32>(cmd.move_x) - 128, -127, 127);
        i32 dy = clamp_i32(static_cast<i32>(cmd.move_y) - 128, -127, 127);
        i32 vx = (static_cast<i32>(s.fields[2]) - 128) + dx * p.accel / 127;
        i32 vy = (static_cast<i32>(s.fields[3]) - 128) + dy * p.accel / 127;
        vx = clamp_i32(vx, -p.max_speed, p.max_speed) * p.damping_pct / 100;
        vy = clamp_i32(vy, -p.max_speed, p.max_speed) * p.damping_pct / 100;
        s.fields[0] = static_cast<u32>(clamp_i32(static_cast<i32>(s.fields[0]) + vx, p.min_pos, p.max_pos));
        s.fields[1] = static_cast<u32>(clamp_i32(static_cast<i32>(s.fields[1]) + vy, p.min_pos, p.max_pos));
        s.fields[2] = static_cast<u32>(clamp_i32(vx, -127, 127) + 128);
        s.fields[3] = static_cast<u32>(clamp_i32(vy, -127, 127) + 128);
    }
    s.tick = tick;
    s.base_tick = tick > 0 ? tick - 1 : 0;
    s.mask = {0x0F};
    return s;
}

bool ws_server_handshake(const HttpMessage &request, std::vector<u8> &response_out)
{
    if (request.method != "GET") return false;
    const std::string *upgrade = request.header("Upgrade");
    const std::string *connection = request.header("Connection");
    const std::string *version = request.header("Sec-WebSocket-Version");
    const std::string *key = request.header("Sec-WebSocket-Key");
    if (!upgrade || !connection || !version || !key) return false;
    if (!icontains_ci(*upgrade, "websocket") || !icontains_ci(*connection, "upgrade")) return false;
    if (!iequals_ci(*version, "13") || key->empty()) return false;
    std::string accept = ws_accept_key(key->c_str());
    return ws_handshake_response(accept.c_str(), response_out);
}

WebSocketEndpoint::WebSocketEndpoint(TcpSocket sock) : sock_(std::move(sock))
{
}

WebSocketEndpoint::~WebSocketEndpoint()
{
    close();
}

WebSocketEndpoint::WebSocketEndpoint(WebSocketEndpoint &&other) noexcept
    : sock_(std::move(other.sock_)), rx_buffer_(std::move(other.rx_buffer_)), closed_(other.closed_)
{
    other.closed_ = true;
}

WebSocketEndpoint &WebSocketEndpoint::operator=(WebSocketEndpoint &&other) noexcept
{
    if (this != &other) {
        close();
        sock_ = std::move(other.sock_);
        rx_buffer_ = std::move(other.rx_buffer_);
        closed_ = other.closed_;
        other.closed_ = true;
    }
    return *this;
}

void WebSocketEndpoint::close()
{
    closed_ = true;
    sock_.close();
    rx_buffer_.clear();
}

Status WebSocketEndpoint::accept_handshake(HttpMessage &request_out, f64 timeout_sec)
{
    if (closed_ || !sock_.is_open()) return Status::Closed;
    for (;;) {
        std::vector<u8> raw(rx_buffer_.begin(), rx_buffer_.end());
        if (parse_http(raw, request_out)) {
            std::vector<u8> resp;
            if (!ws_server_handshake(request_out, resp)) return Status::BadPacket;
            rx_buffer_.clear();
            std::size_t sent = 0;
            Status st = sock_.send(resp.data(), resp.size(), sent);
            if (st != Status::Ok || sent != resp.size()) return Status::SocketError;
            return Status::Ok;
        }
        if (rx_buffer_.size() > kMaxHttpSize) return Status::TooLarge;
        Status w = sock_.wait_readable(timeout_sec);
        if (w == Status::Timeout) return Status::Timeout;
        if (w != Status::Ok) return w;
        u8 tmp[4096];
        std::size_t got = 0;
        Status st = sock_.recv(tmp, sizeof(tmp), got);
        if (st == Status::WouldBlock) continue;
        if (st != Status::Ok) return st;
        rx_buffer_.insert(rx_buffer_.end(), tmp, tmp + got);
    }
}

Status WebSocketEndpoint::send_frame(const WebSocketFrame &f)
{
    if (closed_ || !sock_.is_open()) return Status::Closed;
    WebSocketFrame out_frame = f;
    out_frame.masked = false;
    std::vector<u8> wire;
    if (!encode_ws_frame(out_frame, wire)) return Status::InvalidArgument;
    std::size_t sent = 0;
    Status st = sock_.send(wire.data(), wire.size(), sent);
    if (st == Status::Ok && sent != wire.size()) st = Status::WouldBlock;
    if (st == Status::Ok && out_frame.opcode == WsOpcode::Close) close();
    return st;
}

Status WebSocketEndpoint::recv_frame(WebSocketFrame &out, f64 timeout_sec)
{
    if (closed_ || !sock_.is_open()) return Status::Closed;
    for (;;) {
        WebSocketFrame f;
        std::size_t consumed = 0;
        if (decode_ws_frame(rx_buffer_.data(), rx_buffer_.size(), f, consumed, true)) {
            rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + static_cast<std::ptrdiff_t>(consumed));
            if (f.opcode == WsOpcode::Ping) {
                WebSocketFrame pong;
                pong.opcode = WsOpcode::Pong;
                pong.payload = f.payload;
                send_frame(pong);
                continue;
            }
            if (f.opcode == WsOpcode::Close) {
                WebSocketFrame bye;
                bye.opcode = WsOpcode::Close;
                send_frame(bye);
                return Status::Closed;
            }
            out = std::move(f);
            return Status::Ok;
        }
        if (rx_buffer_.size() > kWsMaxPayload * 2 + 16) return Status::BadPacket;
        Status w = sock_.wait_readable(timeout_sec);
        if (w == Status::Timeout) return Status::Timeout;
        if (w != Status::Ok) return w;
        u8 tmp[4096];
        std::size_t got = 0;
        Status st = sock_.recv(tmp, sizeof(tmp), got);
        if (st == Status::WouldBlock) continue;
        if (st != Status::Ok) return st;
        rx_buffer_.insert(rx_buffer_.end(), tmp, tmp + got);
    }
}

}  // namespace octa::net
