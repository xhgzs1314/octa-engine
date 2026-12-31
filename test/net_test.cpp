#include "net/net.h"
#include "net/persistence.h"
#include "net/router.h"
#include "net/gameplay_bridge.h"
#include "resource/vfs.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <thread>

using namespace octa;
using namespace octa::net;

static int g_total = 0;
static int g_failed = 0;
#define CHECK(...)                                                                       \
    do {                                                                                 \
        ++g_total;                                                                       \
        if (!(__VA_ARGS__)) {                                                            \
            ++g_failed;                                                                  \
            std::printf("  FAIL line %d: %s\n", __LINE__, #__VA_ARGS__);                 \
        }                                                                                \
    } while (0)

static void test_addr()
{
    NetAddr a;
    CHECK(NetAddr::parse("127.0.0.1:7777", a));
    CHECK(a.ip == std::array<u8, 4>{127, 0, 0, 1});
    CHECK(a.port == 7777);
    CHECK(a == NetAddr::loopback(7777));
    CHECK(a.str() == "127.0.0.1:7777");
    CHECK(!NetAddr::parse("256.1.1.1:80", a));
    CHECK(!NetAddr::parse("1.2.3:80", a));
    CHECK(!NetAddr::parse("1.2.3.4:70000", a));
    CHECK(!NetAddr::parse("1.2.3.4:", a));
    CHECK(!NetAddr::parse("", a));
    CHECK(!NetAddr::parse(nullptr, a));
}

static void test_packet()
{
    Packet p;
    p.kind = PacketKind::Data;
    p.channel = Channel::ReliableOrdered;
    p.seq = 12345;
    p.ack = 999;
    p.ack_bits = 0xA5A5A5A5u;
    p.payload = {1, 2, 3, 4, 255};
    std::vector<u8> wire;
    CHECK(encode_packet(p, wire));
    CHECK(wire.size() == kHeaderSize + 5);
    Packet q;
    CHECK(decode_packet(wire.data(), wire.size(), q));
    CHECK(q.kind == p.kind && q.channel == p.channel && q.seq == p.seq);
    CHECK(q.ack == p.ack && q.ack_bits == p.ack_bits && q.payload == p.payload);

    wire[0] ^= 1;
    CHECK(!decode_packet(wire.data(), wire.size(), q));
    wire[0] ^= 1;
    wire[4] = 99;
    CHECK(!decode_packet(wire.data(), wire.size(), q));
    wire[4] = kProtocolVersion;
    wire[5] = 99;
    CHECK(!decode_packet(wire.data(), wire.size(), q));
    wire[5] = static_cast<u8>(PacketKind::Data);
    wire[6] = 99;
    CHECK(!decode_packet(wire.data(), wire.size(), q));
    wire[6] = static_cast<u8>(Channel::ReliableOrdered);
    CHECK(!decode_packet(wire.data(), kHeaderSize - 1, q));
    CHECK(!decode_packet(nullptr, 0, q));

    Packet big;
    big.payload.assign(kMaxPayload + 1, 0);
    CHECK(!encode_packet(big, wire));
}

static void test_reliable_channel()
{
    ReliableChannel tx(Channel::ReliableOrdered);
    ReliableChannel rx(Channel::ReliableOrdered);
    std::vector<u8> wire;
    u32 seq = 0;
    CHECK(tx.send({'a'}, 0.0, seq, wire) == Status::Ok && seq == 0);
    CHECK(tx.send({'b'}, 0.0, seq, wire) == Status::Ok && seq == 1);
    CHECK(tx.send({'c'}, 0.0, seq, wire) == Status::Ok && seq == 2);

    std::vector<std::vector<u8>> deliver;
    CHECK(rx.on_data(2, Channel::ReliableOrdered, {'c'}, deliver) && deliver.empty());
    CHECK(rx.ack() == 2 && rx.ack_bits() == 0b001u);
    CHECK(!rx.on_data(2, Channel::ReliableOrdered, {'c'}, deliver));
    CHECK(rx.on_data(0, Channel::ReliableOrdered, {'a'}, deliver) &&
          deliver.size() == 1 && deliver[0][0] == 'a');
    CHECK(rx.ack_bits() == 0b101u);
    CHECK(rx.on_data(1, Channel::ReliableOrdered, {'b'}, deliver));
    CHECK(rx.ack_bits() == 0b111u);
    CHECK(deliver.size() == 2 && deliver[0][0] == 'b' && deliver[1][0] == 'c');
    CHECK(!rx.on_data(1, Channel::ReliableOrdered, {'b'}, deliver));

    u32 retransmits = 0, lost = 0;
    tx.on_ack(rx.ack(), rx.ack_bits(), 0.0, retransmits, lost);
    CHECK(tx.next_send_seq() == 3);
    std::vector<u8> rtx;
    f64 sent = 0.0;
    CHECK(!tx.has_retransmit(0.1, 0.25, rtx, sent));

    ReliableChannel t2(Channel::ReliableOrdered);
    CHECK(t2.send({'z'}, 0.0, seq, wire) == Status::Ok);
    std::vector<u8> first_wire = wire;
    CHECK(t2.has_retransmit(0.3, 0.25, rtx, sent) && rtx == first_wire && sent == 0.3);
    CHECK(!t2.has_retransmit(0.4, 0.25, rtx, sent));
    t2.on_ack(0, 1u, 0.4, retransmits, lost);
    CHECK(!t2.has_retransmit(10.0, 0.25, rtx, sent));

    ReliableChannel u(Channel::ReliableUnordered);
    CHECK(u.on_data(0, Channel::ReliableUnordered, {'u'}, deliver) && deliver.size() == 1);
    CHECK(deliver[0][0] == 'u');

    ReliableChannel full(Channel::ReliableOrdered);
    for (u32 i = 0; i < kReliableWindow; ++i) {
        CHECK(full.send({'x'}, 0.0, seq, wire) == Status::Ok);
    }
    CHECK(full.send({'x'}, 0.0, seq, wire) == Status::TooLarge);
}

static void test_udp_socket()
{
    UdpSocket a, b;
    CHECK(a.open(0, true) == Status::Ok && a.is_open() && a.local_port() > 0);
    CHECK(b.open(0, true) == Status::Ok && b.is_open() && b.local_port() > 0);
    NetAddr dst = NetAddr::loopback(b.local_port());
    const char *msg = "udp-loopback";
    CHECK(a.send_to(dst, msg, std::strlen(msg)) == Status::Ok);
    alignas(4) u8 buf[256];
    NetAddr src;
    std::size_t got = 0;
    CHECK(b.recv_from(buf, sizeof(buf), src, got) == Status::Ok);
    CHECK(got == std::strlen(msg) && std::memcmp(buf, msg, got) == 0);
    CHECK(src.ip == std::array<u8, 4>{127, 0, 0, 1} && src.port == a.local_port());
    CHECK(b.recv_from(buf, sizeof(buf), src, got) == Status::WouldBlock);
    CHECK(a.send_to(dst, nullptr, 0) == Status::InvalidArgument);
    std::vector<u8> too_big(kMaxPacketSize + 1, 0);
    CHECK(a.send_to(dst, too_big.data(), too_big.size()) == Status::InvalidArgument);
    UdpSocket moved = std::move(a);
    CHECK(moved.is_open() && !a.is_open());
    CHECK(a.send_to(dst, msg, 1) == Status::Closed);
    moved.close();
    CHECK(!moved.is_open());
    b.close();
    CHECK(!b.is_open());
}

static void test_host_loopback()
{
    NetConfig cfg;
    cfg.timeout = 5.0;
    cfg.retry_interval = 0.2;
    cfg.ping_interval = 0.5;
    NetHost server(HostMode::Server, cfg);
    NetHost client(HostMode::Client, cfg);
    CHECK(server.start(0) == Status::Ok);
    NetAddr srv = NetAddr::loopback(server.local_port());
    CHECK(client.start(0, &srv) == Status::Ok);

    int connect_ok = 0, reject = 0, filtered = 0;
    server.hooks.validate_connect = [&](u32, const NetAddr &) { return ++reject, true; };
    client.hooks.on_connect = [&](u32, const NetAddr &) { ++connect_ok; };
    server.hooks.on_packet = [&](u32, const void *, std::size_t) { ++filtered; return true; };

    CHECK(client.connect(srv) == Status::Ok);
    std::vector<NetEvent> se, ce;
    double now = 0.01;
    for (int i = 0; i < 100 && connect_ok == 0; ++i, now += 0.01) {
        se.clear(); ce.clear();
        server.tick(now, se);
        client.tick(now, ce);
    }
    CHECK(connect_ok == 1);
    CHECK(reject >= 1);
    CHECK(server.peer_count() == 1 && client.peer_count() == 1);
    const Peer *sp = server.peer(1);
    const Peer *cp = client.peer(1);
    CHECK(sp && sp->connected && cp && cp->connected);

    std::vector<NetEvent> got;
    const char *payload = "reliable-hello";
    CHECK(client.send(1, payload, std::strlen(payload), Channel::ReliableOrdered) == Status::Ok);
    for (int i = 0; i < 50 && got.empty(); ++i, now += 0.01) {
        se.clear(); ce.clear();
        server.tick(now, se);
        client.tick(now, ce);
        for (auto &e : se) if (e.type == NetEvent::Type::Receive) got.push_back(e);
    }
    CHECK(got.size() == 1);
    if (got.size() == 1) {
        CHECK(std::string(got[0].data.begin(), got[0].data.end()) == payload);
    }
    CHECK(filtered == 1);
    CHECK(client.send(1, payload, std::strlen(payload), Channel::Unreliable) == Status::Ok);
    got.clear();
    for (int i = 0; i < 20 && got.empty(); ++i, now += 0.01) {
        se.clear(); ce.clear();
        server.tick(now, se);
        client.tick(now, ce);
        for (auto &e : se) if (e.type == NetEvent::Type::Receive) got.push_back(e);
    }
    CHECK(got.size() == 1);
    CHECK(client.send(99, payload, 1) == Status::Closed);

    int disconnects = 0;
    client.hooks.on_disconnect = [&](u32, const NetAddr &) { ++disconnects; };
    CHECK(client.disconnect(1) == Status::Ok);
    for (int i = 0; i < 30 && disconnects == 0; ++i, now += 0.01) {
        se.clear(); ce.clear();
        server.tick(now, se);
        client.tick(now, ce);
    }
    CHECK(disconnects == 1);
    CHECK(client.peer_count() == 0);

    client.stop();
    server.stop();
}

static void test_host_deny_and_timeout()
{
    NetConfig cfg;
    cfg.timeout = 1.0;
    cfg.ping_interval = 10.0;
    NetHost server(HostMode::Server, cfg);
    CHECK(server.start(0) == Status::Ok);
    bool allowed = false;
    server.hooks.validate_connect = [&](u32, const NetAddr &) { return allowed; };
    UdpSocket probe;
    CHECK(probe.open(0, true) == Status::Ok);
    NetAddr srv = NetAddr::loopback(server.local_port());
    Packet p;
    p.kind = PacketKind::Connect;
    std::vector<u8> wire;
    CHECK(encode_packet(p, wire));
    CHECK(probe.send_to(srv, wire.data(), wire.size()) == Status::Ok);
    std::vector<NetEvent> ev;
    server.tick(0.01, ev);
    CHECK(server.peer_count() == 0);

    allowed = true;
    CHECK(probe.send_to(srv, wire.data(), wire.size()) == Status::Ok);
    server.tick(0.02, ev);
    CHECK(server.peer_count() == 1);
    ev.clear();
    for (int i = 0; i < 150; ++i) server.tick(0.03 + i * 0.01, ev);
    bool timeout_seen = false;
    for (auto &e : ev) if (e.type == NetEvent::Type::Timeout) timeout_seen = true;
    CHECK(timeout_seen);
    CHECK(server.peer_count() == 0);
    probe.close();
    server.stop();
}

static void test_delta()
{
    DeltaEncoder enc(4);
    Snapshot full;
    full.tick = 1;
    full.fields = {10, 20, 30, 40};
    full.mask = {0x0F};
    Snapshot d, out;
    CHECK(enc.encode(full, d) == Status::Ok);
    CHECK(d.base_tick == 0 && d.fields.size() == 4);
    std::vector<u8> wire;
    CHECK(enc.serialize(d, wire) == Status::Ok);
    Snapshot parsed;
    CHECK(enc.deserialize(wire.data(), wire.size(), parsed) == Status::Ok);
    CHECK(enc.decode(parsed, Snapshot{}, out) == Status::Ok);
    CHECK(out.fields == full.fields);

    Snapshot next;
    next.tick = 2;
    next.fields = {10, 21, 30, 40};
    next.mask = {0x0F};
    CHECK(enc.encode(next, d) == Status::Ok);
    CHECK(d.base_tick == 1 && d.fields.size() == 1 && d.fields[0] == 21);
    CHECK(enc.serialize(d, wire) == Status::Ok);
    CHECK(enc.deserialize(wire.data(), wire.size(), parsed) == Status::Ok);
    CHECK(enc.decode(parsed, out, out) == Status::Ok);
    CHECK(out.fields == next.fields && out.tick == 2);

    Snapshot wrong = full;
    wrong.tick = 99;
    CHECK(enc.decode(parsed, wrong, out) == Status::BadPacket);
    CHECK(enc.decode(parsed, full, out) == Status::Ok);
    CHECK(enc.deserialize(wire.data(), wire.size() - 1, parsed) == Status::BadPacket);
    wire.back() ^= 0xFF;
    CHECK(enc.deserialize(wire.data(), wire.size(), parsed) == Status::BadPacket ||
          enc.decode(parsed, out, out) == Status::BadPacket);
    Snapshot invalid = full;
    invalid.mask.clear();
    CHECK(enc.serialize(invalid, wire) == Status::InvalidArgument);
    enc.reset();
    CHECK(enc.encode(next, d) == Status::Ok && d.base_tick == 0);
}

static void test_authority()
{
    ServerAuthority auth(2);
    InputCommand c1;
    c1.sequence = 1; c1.tick = 1; c1.move_x = 3; c1.move_y = 5;
    CHECK(auth.submit_input(1, c1) == Status::Ok);
    CHECK(auth.pending_inputs(1).size() == 1);
    CHECK(auth.step(1) == Status::Ok);
    CHECK(auth.snapshot().fields == std::vector<u32>{3, 5});
    CHECK(auth.pending_inputs(1).empty());

    InputCommand bad = c1;
    bad.move_x = 5000;
    CHECK(auth.submit_input(1, bad) == Status::BadPacket);
    CHECK(auth.rejected_inputs() == 1);

    Snapshot predicted;
    CHECK(auth.predict(2, c1, predicted) == Status::Ok);
    CHECK(predicted.fields == std::vector<u32>{6, 10});
    u32 mismatches = 0;
    Snapshot corrected;
    CHECK(auth.reconcile(auth.snapshot(), {c1}, corrected, mismatches) == Status::Ok);
    CHECK(corrected.fields == predicted.fields && mismatches == 2);
    CHECK(auth.reconcile(auth.snapshot(), {}, corrected, mismatches) == Status::Ok);
    CHECK(mismatches == 0);

    ServerAuthority custom(2);
    int validated = 0, mismatch_cb = 0;
    custom.hooks.validate_input = [&](u32, const InputCommand &c) {
        ++validated;
        return c.move_x <= 10;
    };
    custom.hooks.step_simulation = [](u32, const std::vector<InputCommand> &cmds, const Snapshot &base) {
        Snapshot s = base;
        for (const auto &c : cmds) {
            s.fields[0] += c.move_x * 2;
            s.fields[1] += c.move_y;
        }
        return s;
    };
    custom.hooks.on_mismatch = [&](const Snapshot &, const Snapshot &) { ++mismatch_cb; };
    custom.submit_input(1, c1);
    custom.step(1);
    CHECK(custom.snapshot().fields == std::vector<u32>{6, 5});
    CHECK(validated == 1);
    CHECK(custom.reconcile(custom.snapshot(), {c1}, corrected, mismatches) == Status::Ok);
    CHECK(mismatch_cb == 1 && mismatches == 2);
}

static void test_http()
{
    std::vector<u8> raw;
    const char *req = "GET /index.html HTTP/1.1\r\nHost: localhost\r\nCoNtEnT-LeNgTh: 5\r\n\r\nhello";
    raw.assign(req, req + std::strlen(req));
    HttpMessage msg;
    CHECK(parse_http(raw, msg));
    CHECK(msg.method == "GET" && msg.target == "/index.html" && msg.status_code == 0);
    CHECK(msg.header("content-length") && *msg.header("Content-Length") == "5");
    CHECK(std::string(msg.body.begin(), msg.body.end()) == "hello");
    std::vector<u8> re;
    CHECK(encode_http(msg, re));
    CHECK(re == raw);

    const char *resp = "HTTP/1.1 200 OK\r\nServer: octa\r\n\r\n";
    raw.assign(resp, resp + std::strlen(resp));
    CHECK(parse_http(raw, msg));
    CHECK(msg.status_code == 200 && msg.target == "OK" && msg.body.empty());
    CHECK(*msg.header("server") == "octa");

    const char *bad = "GET / HTTP/1.1\r\nBadHeader\r\n\r\n";
    raw.assign(bad, bad + std::strlen(bad));
    CHECK(!parse_http(raw, msg));
    const char *bad_len = "POST / HTTP/1.1\r\nContent-Length: 10\r\n\r\nhi";
    raw.assign(bad_len, bad_len + std::strlen(bad_len));
    CHECK(!parse_http(raw, msg));
    raw.assign(resp, resp + 10);
    CHECK(!parse_http(raw, msg));
    HttpMessage inject;
    inject.method = "GET";
    inject.target = "/";
    inject.headers.emplace_back("X-Bad", "a\r\nInjected: 1");
    CHECK(!encode_http(inject, re));
}

static void test_websocket()
{
    CHECK(ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    CHECK(ws_base64("", 0) == "");
    const u8 abc[3] = {'a', 'b', 'c'};
    CHECK(ws_base64(abc, 3) == "YWJj");
    CHECK(ws_base64(abc, 2) == "YWI=");
    CHECK(ws_base64(abc, 1) == "YQ==");

    WebSocketFrame f;
    f.opcode = WsOpcode::Text;
    f.masked = true;
    f.mask_key = {0x37, 0xFA, 0x21, 0x3D};
    f.payload = {'H', 'e', 'l', 'l', 'o'};
    std::vector<u8> wire;
    CHECK(encode_ws_frame(f, wire));
    CHECK(wire.size() == 2 + 4 + 5);
    WebSocketFrame out;
    std::size_t consumed = 0;
    CHECK(decode_ws_frame(wire.data(), wire.size(), out, consumed, true));
    CHECK(consumed == wire.size());
    CHECK(out.fin && out.opcode == WsOpcode::Text && out.masked && out.payload == f.payload);
    CHECK(decode_ws_frame(wire.data(), wire.size(), out, consumed, false));
    std::vector<u8> plain = wire;
    plain[1] &= 0x7Fu;
    CHECK(!decode_ws_frame(plain.data(), plain.size(), out, consumed, true));

    WebSocketFrame big;
    big.opcode = WsOpcode::Binary;
    big.payload.assign(kWsMaxPayload, 0x5A);
    CHECK(encode_ws_frame(big, wire));
    CHECK(wire[1] == 127);
    CHECK(decode_ws_frame(wire.data(), wire.size(), out, consumed) && out.payload == big.payload);

    WebSocketFrame mid;
    mid.payload.assign(300, 0x11);
    CHECK(encode_ws_frame(mid, wire));
    CHECK(wire[1] == 126);
    CHECK(decode_ws_frame(wire.data(), wire.size(), out, consumed) && out.payload == mid.payload);

    WebSocketFrame small;
    small.payload.assign(10, 0x22);
    CHECK(encode_ws_frame(small, wire));
    CHECK((wire[1] & 0x7Fu) == 10);
    CHECK(decode_ws_frame(wire.data(), wire.size(), out, consumed) && out.payload == small.payload);

    wire[0] = static_cast<u8>(0x80u | 11u);
    CHECK(!decode_ws_frame(wire.data(), wire.size(), out, consumed));
    CHECK(!decode_ws_frame(wire.data(), 1, out, consumed));
    WebSocketFrame huge;
    huge.payload.assign(kWsMaxPayload + 1, 0);
    CHECK(!encode_ws_frame(huge, wire));

    std::vector<u8> hs;
    CHECK(ws_handshake_request("localhost:8080", "/chat", "dGhlIHNhbXBsZSBub25jZQ==", hs));
    HttpMessage req;
    CHECK(parse_http(hs, req));
    CHECK(req.method == "GET" && req.target == "/chat");
    CHECK(*req.header("Sec-WebSocket-Key") == "dGhlIHNhbXBsZSBub25jZQ==");
    CHECK(ws_handshake_response("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", hs));
    HttpMessage resp;
    CHECK(parse_http(hs, resp));
    CHECK(resp.status_code == 101 && *resp.header("Sec-WebSocket-Accept") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

static bool send_all(TcpSocket &s, const std::vector<u8> &data)
{
    std::size_t off = 0;
    for (int i = 0; i < 300 && off < data.size(); ++i) {
        std::size_t sent = 0;
        Status st = s.send(data.data() + off, data.size() - off, sent);
        if (st == Status::Ok) off += sent;
        else if (st != Status::WouldBlock) return false;
        if (off < data.size()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return off == data.size();
}

static bool recv_http_client(TcpSocket &s, HttpMessage &out)
{
    std::vector<u8> buf;
    for (int i = 0; i < 300; ++i) {
        if (parse_http(buf, out)) return true;
        Status w = s.wait_readable(0.01);
        if (w == Status::Timeout) continue;
        if (w != Status::Ok) return false;
        u8 tmp[1024];
        std::size_t got = 0;
        Status st = s.recv(tmp, sizeof(tmp), got);
        if (st == Status::Ok) buf.insert(buf.end(), tmp, tmp + got);
        else if (st != Status::WouldBlock) return false;
    }
    return parse_http(buf, out);
}

static bool recv_ws_client(TcpSocket &s, std::vector<u8> &buf, WebSocketFrame &out)
{
    for (int i = 0; i < 300; ++i) {
        std::size_t consumed = 0;
        if (decode_ws_frame(buf.data(), buf.size(), out, consumed, false)) {
            buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(consumed));
            return true;
        }
        Status w = s.wait_readable(0.01);
        if (w == Status::Timeout) continue;
        if (w != Status::Ok) return false;
        u8 tmp[1024];
        std::size_t got = 0;
        Status st = s.recv(tmp, sizeof(tmp), got);
        if (st == Status::Ok) buf.insert(buf.end(), tmp, tmp + got);
        else if (st != Status::WouldBlock) return false;
    }
    return false;
}

static void test_tcp_websocket()
{
    TcpListener listener;
    CHECK(listener.open(0, true) == Status::Ok && listener.local_port() > 0);
    TcpSocket client;
    CHECK(client.open(true) == Status::Ok);
    Status cs = client.connect(NetAddr::loopback(listener.local_port()));
    CHECK(cs == Status::Ok || cs == Status::WouldBlock);
    CHECK(client.wait_connect(2.0) == Status::Ok);
    TcpSocket accepted;
    for (int i = 0; i < 300 && !accepted.is_open(); ++i) {
        Status st = listener.accept(accepted);
        if (st == Status::WouldBlock) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(accepted.is_open());
    WebSocketEndpoint endpoint(std::move(accepted));

    std::vector<u8> hs;
    CHECK(ws_handshake_request("localhost", "/chat", "dGhlIHNhbXBsZSBub25jZQ==", hs));
    CHECK(send_all(client, hs));
    HttpMessage req;
    CHECK(endpoint.accept_handshake(req, 2.0) == Status::Ok);
    CHECK(req.method == "GET" && req.target == "/chat");
    CHECK(*req.header("Sec-WebSocket-Key") == "dGhlIHNhbXBsZSBub25jZQ==");
    HttpMessage resp;
    CHECK(recv_http_client(client, resp));
    CHECK(resp.status_code == 101);
    CHECK(*resp.header("Sec-WebSocket-Accept") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    WebSocketFrame f;
    f.opcode = WsOpcode::Text;
    f.masked = true;
    f.mask_key = {1, 2, 3, 4};
    f.payload = {'h', 'e', 'l', 'l', 'o'};
    std::vector<u8> wire;
    CHECK(encode_ws_frame(f, wire) && send_all(client, wire));
    WebSocketFrame got;
    CHECK(endpoint.recv_frame(got, 2.0) == Status::Ok);
    CHECK(got.opcode == WsOpcode::Text && std::string(got.payload.begin(), got.payload.end()) == "hello");
    CHECK(got.masked);

    WebSocketFrame reply;
    reply.opcode = WsOpcode::Binary;
    reply.payload = {10, 20, 30};
    CHECK(endpoint.send_frame(reply) == Status::Ok);
    std::vector<u8> client_rx;
    WebSocketFrame client_got;
    CHECK(recv_ws_client(client, client_rx, client_got));
    CHECK(client_got.opcode == WsOpcode::Binary && client_got.payload == reply.payload);

    WebSocketFrame ping;
    ping.opcode = WsOpcode::Ping;
    ping.masked = true;
    ping.payload = {'p'};
    CHECK(encode_ws_frame(ping, wire) && send_all(client, wire));
    WebSocketFrame close_f;
    close_f.opcode = WsOpcode::Close;
    close_f.masked = true;
    CHECK(encode_ws_frame(close_f, wire) && send_all(client, wire));
    CHECK(endpoint.recv_frame(got, 2.0) == Status::Closed);
    CHECK(!endpoint.is_open());
    CHECK(recv_ws_client(client, client_rx, client_got));
    CHECK(client_got.opcode == WsOpcode::Pong && client_got.payload == ping.payload);
    CHECK(recv_ws_client(client, client_rx, client_got));
    CHECK(client_got.opcode == WsOpcode::Close);

    // ws_server_handshake 负例
    HttpMessage bad;
    bad.method = "POST";
    std::vector<u8> resp_out;
    CHECK(!ws_server_handshake(bad, resp_out));
    HttpMessage bad2 = req;
    bad2.headers.clear();
    CHECK(!ws_server_handshake(bad2, resp_out));
}

static void test_fragmentation_and_auth()
{
    NetConfig cfg;
    cfg.mtu = 600;
    cfg.timeout = 3.0;
    cfg.ping_interval = 10.0;
    NetHost server(HostMode::Server, cfg);
    NetHost client(HostMode::Client, cfg);
    auto seal = [](u32, std::vector<u8> &wire) {
        for (auto &b : wire) b ^= 0x5Au;
        return true;
    };
    server.hooks.seal_packet = seal;
    server.hooks.open_packet = seal;
    client.hooks.seal_packet = seal;
    client.hooks.open_packet = seal;
    CHECK(server.start(0) == Status::Ok);
    NetAddr srv = NetAddr::loopback(server.local_port());
    CHECK(client.start(0, &srv) == Status::Ok);
    CHECK(client.connect(srv) == Status::Ok);
    std::vector<NetEvent> se, ce;
    double now = 0.01;
    for (int i = 0; i < 100; ++i, now += 0.01) {
        se.clear(); ce.clear();
        server.tick(now, se);
        client.tick(now, ce);
    }
    CHECK(client.peer(1) && client.peer(1)->connected);

    std::vector<u8> big(3000);
    for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<u8>(i * 31 + 7);
    CHECK(client.send(1, big.data(), big.size(), Channel::ReliableOrdered) == Status::Ok);
    std::vector<NetEvent> got;
    for (int i = 0; i < 150 && got.empty(); ++i, now += 0.01) {
        se.clear(); ce.clear();
        server.tick(now, se);
        client.tick(now, ce);
        for (auto &e : se) if (e.type == NetEvent::Type::Receive) got.push_back(e);
        for (auto &e : ce) if (e.type == NetEvent::Type::Receive) got.push_back(e);
    }
    CHECK(got.size() == 1);
    if (got.size() == 1) CHECK(got[0].data == big);
    CHECK(client.send(1, big.data(), 2, Channel::Unreliable) == Status::Ok);
    CHECK(client.send(1, big.data(), big.size(), Channel::Unreliable) == Status::InvalidArgument);
    CHECK(client.send(1, big.data(), kMaxMessageSize + 1, Channel::ReliableOrdered) == Status::TooLarge);

    CHECK(client.probe_mtu(1, 1200) == Status::Ok);
    for (int i = 0; i < 20; ++i, now += 0.01) {
        se.clear(); ce.clear();
        server.tick(now, se);
        client.tick(now, ce);
    }
    CHECK(client.peer(1)->stats.mtu >= 1200);
    CHECK(client.probe_mtu(1, 10) == Status::InvalidArgument);

    UdpSocket rogue;
    CHECK(rogue.open(0, true) == Status::Ok);
    Packet plain;
    plain.kind = PacketKind::Data;
    plain.channel = Channel::Unreliable;
    plain.payload = {'x'};
    std::vector<u8> wire;
    CHECK(encode_packet(plain, wire));
    CHECK(rogue.send_to(srv, wire.data(), wire.size()) == Status::Ok);
    se.clear();
    server.tick(now, se);
    bool rogue_accepted = false;
    for (auto &e : se) if (e.type == NetEvent::Type::Receive) rogue_accepted = true;
    CHECK(!rogue_accepted);

    // 单个分片无后续片：超过超时后不交付、重组槽清理
    Packet frag;
    frag.kind = PacketKind::Fragment;
    frag.channel = Channel::ReliableOrdered;
    frag.seq = 9000;
    frag.payload.assign(14 + 588, 0);
    frag.payload[0] = 7;
    frag.payload[4] = 0x10;  // total = 4096
    frag.payload[10] = 2;    // count = 2
    frag.payload[12] = 0x4C; // cap = 588
    frag.payload[13] = 0x02;
    CHECK(encode_packet(frag, wire));
    for (auto &b : wire) b ^= 0x5Au;
    CHECK(rogue.send_to(srv, wire.data(), wire.size()) == Status::Ok);
    got.clear();
    for (int i = 0; i < 400; ++i, now += 0.01) {
        se.clear(); ce.clear();
        server.tick(now, se);
        client.tick(now, ce);
        for (auto &e : se) if (e.type == NetEvent::Type::Receive) got.push_back(e);
    }
    CHECK(got.empty());
    rogue.close();
    client.stop();
    server.stop();
}

static void test_kinematic()
{
    KinematicSimulation sim;
    Snapshot s;
    InputCommand move;
    move.move_x = 255;
    move.move_y = 128;
    s = sim.step(1, {move}, s);
    CHECK(s.fields.size() == 4 && s.fields[0] > 128 && s.fields[1] == 128);
    CHECK(s.fields[2] > 128 && s.fields[3] == 128);
    u32 x0 = s.fields[0];
    s = sim.step(2, {move}, s);
    CHECK(s.fields[0] > x0);
    InputCommand idle;
    idle.move_x = 128;
    idle.move_y = 128;
    for (int i = 0; i < 200; ++i) s = sim.step(static_cast<u32>(3 + i), {idle}, s);
    CHECK(s.fields[0] <= 255 && s.fields[2] == 128);

    ServerAuthority auth(4);
    auth.hooks.step_simulation = [&sim](u32 tick, const std::vector<InputCommand> &cmds,
                                        const Snapshot &base) { return sim.step(tick, cmds, base); };
    CHECK(auth.submit_input(1, move) == Status::Ok);
    CHECK(auth.step(1) == Status::Ok);
    CHECK(auth.snapshot().fields.size() == 4 && auth.snapshot().fields[0] > 128);
    Snapshot corrected;
    u32 mismatches = 0;
    CHECK(auth.reconcile(auth.snapshot(), {move}, corrected, mismatches) == Status::Ok);
    CHECK(corrected.fields[0] >= auth.snapshot().fields[0]);
}

// ---------- M16: 服务端持久化 ----------

static void test_world_state_codec()
{
    WorldState s;
    s.tick = 17;
    s.put(9, {9, 8});
    s.put(2, {1, 2, 3});
    s.put(5, {});
    CHECK(s.size() == 3 && s.entries[0].key == 2 && s.entries[1].key == 5 && s.entries[2].key == 9);
    std::vector<u8> val;
    CHECK(s.get(2, val) && val == std::vector<u8>{1, 2, 3});
    CHECK(!s.get(3, val) && s.find(3) == nullptr);
    CHECK(s.erase(5) && !s.erase(5) && s.size() == 2);

    std::vector<u8> payload, frame, bad;
    CHECK(encode_world_state(s, payload));
    CHECK(decode_world_state(payload.data(), payload.size(), s));
    CHECK(s.tick == 17 && s.size() == 2);
    CHECK(!decode_world_state(nullptr, 0, s));
    bad = payload; bad.push_back(0);
    CHECK(!decode_world_state(bad.data(), bad.size(), s));
    CHECK(!decode_world_state(payload.data(), payload.size() - 1, s));

    CHECK(encode_state_frame(payload, frame));
    std::vector<u8> decoded;
    CHECK(decode_state_frame(kStateFrameMagic, frame.data(), frame.size(), decoded));
    CHECK(decoded == payload);
    CHECK(!decode_state_frame(kWalFrameMagic, frame.data(), frame.size(), decoded));
    bad = frame; bad[8] ^= 1;
    CHECK(!decode_state_frame(kStateFrameMagic, bad.data(), bad.size(), decoded));
    bad = frame; bad[4] ^= 1;
    CHECK(!decode_state_frame(kStateFrameMagic, bad.data(), bad.size(), decoded));
    bad = frame; bad[0] ^= 1;
    CHECK(!decode_state_frame(kStateFrameMagic, bad.data(), bad.size(), decoded));
    bad = frame; bad.push_back(0);
    CHECK(!decode_state_frame(kStateFrameMagic, bad.data(), bad.size(), decoded));
    bad = frame; bad.pop_back();
    CHECK(!decode_state_frame(kStateFrameMagic, bad.data(), bad.size(), decoded));

    Snapshot snap;
    snap.tick = 42; snap.base_tick = 41;
    snap.mask = {0xFF, 0x07}; // 11 个字段
    snap.fields = {1, 2, 3, 7, 8, 9, 10, 11, 12, 13, 14};
    std::vector<u8> blob;
    CHECK(encode_snapshot_blob(snap, blob));
    Snapshot restored;
    CHECK(decode_snapshot_blob(blob.data(), blob.size(), restored));
    CHECK(restored.tick == 42 && restored.base_tick == 41 &&
          restored.mask == snap.mask && restored.fields == snap.fields);
    bad = blob; bad[kPersistFrameHeaderSize + 13] ^= 0x40u; // mask 末字节多余位
    CHECK(!decode_snapshot_blob(bad.data(), bad.size(), restored));
    bad = blob; bad[kPersistFrameHeaderSize + 5] ^= 1; // CRC 破坏
    CHECK(!decode_snapshot_blob(bad.data(), bad.size(), restored));
    CHECK(!decode_snapshot_blob(nullptr, 0, restored));
    CHECK(!encode_snapshot_blob(Snapshot{0, 0, {0xFF}, {1}}, blob)); // mask 位数与 fields 不符

    CHECK(!encode_state_frame(std::vector<u8>(kMaxPersistPayload + 1, 0), frame));
}

struct FailingStore : SnapshotStore {
    std::map<std::string, std::vector<u8>> data;
    int fail_state_writes = 0;
    int fail_wal_writes = 0;

    bool read(const std::string &path, std::vector<u8> &out) const override
    {
        auto it = data.find(path);
        if (it == data.end()) return false;
        out = it->second;
        return true;
    }
    bool write(const std::string &path, const std::vector<u8> &d) override
    {
        if (path == "s.bin" && fail_state_writes > 0) { --fail_state_writes; return false; }
        if (path == "w.bin" && fail_wal_writes > 0) { --fail_wal_writes; return false; }
        data[path] = d;
        return true;
    }
    bool exists(const std::string &path) const override { return data.find(path) != data.end(); }
};

static void test_stores_and_journal()
{
    MemoryStore mem;
    std::vector<u8> tmp;
    CHECK(!mem.read("a", tmp));
    CHECK(!mem.write("", {1}));
    CHECK(mem.write("a", {1, 2}) && mem.exists("a"));
    std::vector<u8> out;
    CHECK(mem.read("a", out) && out == std::vector<u8>{1, 2});
    mem.clear();
    CHECK(!mem.exists("a"));

    FailingStore store;
    StateJournal j;
    CHECK(!j.open(nullptr, "s.bin"));
    CHECK(!j.open(&store, ""));
    CHECK(j.open(&store, "s.bin", "w.bin"));
    CHECK(j.is_open() && !j.dirty());
    CHECK(j.stage({WalOpType::Put, 1, 10, 1, {1, 2}}));
    CHECK(!j.stage({WalOpType::Put, 0, 10, 2, {}}));   // key 0 保留
    CHECK(!j.stage({WalOpType::Put, 1, 10, 1, {7}}));   // seq 非递增
    CHECK(!j.stage({static_cast<WalOpType>(9), 1, 10, 2, {}}));

    u32 commits = 0, rollbacks = 0, recovers = 0;
    j.hooks.on_commit = [&](const std::string &, u64) { ++commits; };
    j.hooks.on_rollback = [&](const std::string &) { ++rollbacks; };
    j.hooks.on_recover = [&](const std::string &, u32) { ++recovers; };

    CHECK(j.stage({WalOpType::Put, 2, 10, 2, {3, 4}}));
    CHECK(j.commit() && j.commits() == 1 && commits == 1 && !j.dirty());
    CHECK(j.committed().size() == 2 && j.wal().record_count() == 2);
    WorldState loaded;
    CHECK(j.load(loaded) && loaded.tick == 10 && loaded.size() == 2);
    std::vector<u8> v;
    CHECK(loaded.get(1, v) && v == std::vector<u8>{1, 2});

    CHECK(j.stage({WalOpType::Delete, 1, 11, 3, {}}));
    CHECK(j.staged().size() == 1);
    j.rollback();
    CHECK(j.rollbacks() == 1 && rollbacks == 1 && !j.dirty());
    CHECK(j.staged().size() == 2 && j.committed().size() == 2);

    std::vector<u8> snap_before = store.data["s.bin"];
    std::vector<u8> wal_before = store.data["w.bin"];
    CHECK(j.stage({WalOpType::Delete, 1, 12, 3, {}}));
    store.fail_state_writes = 1;
    CHECK(!j.commit());
    CHECK(store.data["s.bin"] == snap_before && store.data["w.bin"] == wal_before);
    CHECK(j.commits() == 1 && j.rollbacks() == 2 && j.committed().size() == 2);
    CHECK(!j.dirty());

    CHECK(j.stage({WalOpType::Delete, 1, 12, 3, {}}));
    store.fail_wal_writes = 1;
    CHECK(!j.commit());
    CHECK(store.data["s.bin"] == snap_before && store.data["w.bin"] == wal_before);
    CHECK(j.rollbacks() == 3);

    CHECK(j.stage({WalOpType::Delete, 1, 12, 3, {}}));
    CHECK(j.commit() && j.commits() == 2);
    CHECK(j.committed().size() == 1 && j.committed().tick == 12);
    std::vector<u8> wal_all = store.data["w.bin"];
    CHECK(j.save(j.committed()) && j.wal().record_count() == 0);
    std::vector<u8> saved_frame = store.data["s.bin"];
    std::vector<u8> saved_wal = store.data["w.bin"];

    // 模拟崩溃：快照停留在 commit1，WAL 仍含 3 条提交
    store.data["s.bin"] = snap_before;
    store.data["w.bin"] = wal_all;
    j.close();
    CHECK(!j.is_open() && !j.recover(loaded));
    CHECK(j.open(&store, "s.bin", "w.bin"));
    CHECK(j.recover(loaded));
    CHECK(loaded.tick == 12 && loaded.size() == 1 && recovers == 1);
    CHECK(j.recoveries() == 1 && j.applied_ops() == 6);
    CHECK(j.save(loaded) && j.wal().record_count() == 0);

    store.data["s.bin"][0] ^= 1;
    j.close();
    CHECK(!j.open(&store, "s.bin", "w.bin"));
    store.data["s.bin"] = saved_frame;
    store.data["w.bin"][0] ^= 1;
    CHECK(!j.open(&store, "s.bin", "w.bin"));
    store.data["w.bin"] = saved_wal;

    // 自定义状态编解码钩子
    FailingStore hstore;
    StateJournal hj;
    hj.hooks.encode_state = [](const WorldState &w, std::vector<u8> &o) {
        if (!encode_world_state(w, o)) return false;
        o.insert(o.begin(), 0xA5u);
        return true;
    };
    hj.hooks.decode_state = [](const u8 *d, std::size_t n, WorldState &w) {
        if (!d || n == 0 || d[0] != 0xA5u) return false;
        return decode_world_state(d + 1, n - 1, w);
    };
    CHECK(hj.open(&hstore, "s.bin"));
    CHECK(hj.stage({WalOpType::Put, 7, 3, 1, {42}}));
    CHECK(hj.commit());
    CHECK(hj.load(loaded) && loaded.tick == 3 && loaded.get(7, v) && v == std::vector<u8>{42});
}

static void test_vfs_journal()
{
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / "octa_m16_vfs_test";
    fs::remove_all(root);
    fs::create_directories(root);
    resource::Vfs vfs;
    CHECK(vfs.add_dir(root.string()));
    VfsStore store(&vfs);
    std::vector<u8> tmp;
    CHECK(!store.read("state/s.bin", tmp));
    CHECK(!store.exists("state/s.bin"));

    StateJournal j;
    CHECK(j.open(&store, "state/s.bin", "state/w.bin"));
    CHECK(j.stage({WalOpType::Put, 3, 5, 1, {10, 20}}));
    CHECK(j.commit());
    CHECK(j.stage({WalOpType::Put, 4, 6, 2, {30}}));
    CHECK(j.commit());
    WorldState loaded;
    CHECK(j.load(loaded) && loaded.tick == 6 && loaded.size() == 2);
    CHECK(store.exists("state/s.bin") && store.exists("state/w.bin"));
    j.close();
    CHECK(j.open(&store, "state/s.bin", "state/w.bin"));
    CHECK(j.recover(loaded) && loaded.tick == 6 && loaded.size() == 2);
    std::vector<u8> v;
    CHECK(loaded.get(3, v) && v == std::vector<u8>{10, 20});
    CHECK(loaded.get(4, v) && v == std::vector<u8>{30});
    j.close();
    vfs.clear();
    fs::remove_all(root);
}

// ---------- M16: 跨服路由与迁移 ----------

static void test_route_table_and_router()
{
    RouteTable table;
    RouteEntry a{1, "eu", "arena", NetAddr::loopback(9001), 10, 3, true};
    RouteEntry b{2, "eu", "arena", NetAddr::loopback(9002), 10, 1, true};
    RouteEntry c{3, "us", "arena", NetAddr::loopback(9003), 8, 0, true};
    CHECK(!table.register_route({0, "eu", "arena", NetAddr::loopback(9001), 10}));
    CHECK(!table.register_route({9, "", "arena", NetAddr::loopback(9001), 10}));
    CHECK(!table.register_route({9, "eu", "", NetAddr::loopback(9001), 10}));
    CHECK(!table.register_route({9, "eu", "arena", NetAddr{}, 10}));
    CHECK(!table.register_route({9, "eu", "arena", NetAddr::loopback(9001), 0}));
    CHECK(!table.register_route({9, "eu", "arena", NetAddr::loopback(9001), 5, 6}));
    CHECK(table.register_route(a) && table.register_route(b) && table.register_route(c));
    CHECK(!table.register_route(a));
    CHECK(table.size() == 3 && table.routes_in("eu", "arena") == 2 &&
          table.routes_in("eu", "") == 2);
    CHECK(table.pick_least_loaded("eu", "arena")->node_id == 2);
    CHECK(table.pick_least_loaded("none", "arena") == nullptr);
    CHECK(table.set_load(2, 9) && !table.set_load(2, 11));
    CHECK(table.pick_least_loaded("eu", "arena")->node_id == 1);
    CHECK(table.set_active(1, false) && table.pick_least_loaded("eu", "arena")->node_id == 2);
    CHECK(!table.set_active(99, false));
    CHECK(table.find(3) != nullptr && table.find(99) == nullptr);
    u32 seen = 0;
    table.each([&](const RouteEntry &) { ++seen; });
    CHECK(seen == 3);

    SubscriptionRegistry subs;
    CHECK(!subs.subscribe(0, "eu", "arena"));
    CHECK(!subs.subscribe(10, "", "arena"));
    CHECK(subs.subscribe(10, "eu", "arena"));
    CHECK(!subs.subscribe(10, "eu", "arena"));
    CHECK(subs.subscribe(11, "eu", "arena"));
    CHECK(subs.subscribe(12, "us", "arena"));
    std::vector<u32> list;
    CHECK(subs.subscribers_of("eu", "arena", list) == 2 && list[0] == 10 && list[1] == 11);
    CHECK(subs.unsubscribe(10, "eu", "arena"));
    CHECK(!subs.unsubscribe(10, "eu", "arena"));
    subs.unsubscribe_all(11);
    CHECK(subs.size() == 1);

    Router router(&table);
    MessageEnvelope msg;
    msg.zone = "eu"; msg.room = "arena"; msg.payload = {1, 2, 3};
    msg.dst_node = 3;
    RouteDecision d;
    CHECK(!router.route(msg, d)); // 目标不在同一区域
    msg.dst_node = 2;
    CHECK(router.route(msg, d) && d.target_node == 2 &&
          d.addr == NetAddr::loopback(9002) && d.subscribers.empty());
    msg.dst_node = 0;
    CHECK(router.route(msg, d) && d.target_node == 2);
    u32 forwarded = 0;
    router.hooks.on_forward = [&](const MessageEnvelope &, const RouteDecision &) { ++forwarded; };
    CHECK(router.route(msg, d) && forwarded == 1);
    router.hooks.select_target = [](const MessageEnvelope &, const RouteTable &) -> u32 { return 2; };
    CHECK(router.route(msg, d) && d.target_node == 2);
    router.hooks.select_target = nullptr;
    CHECK(table.set_active(2, false));
    CHECK(!router.route(msg, d));
    CHECK(table.set_active(2, true));
    msg.payload.assign(kMaxRoutePayload + 1, 0);
    CHECK(!router.route(msg, d));
    msg.payload = {1};

    CHECK(table.set_active(1, true));
    std::vector<RouteDecision> broadcast;
    CHECK(router.publish(msg, broadcast) && broadcast.size() == 2);
    CHECK(router.subscriptions.subscribe(77, "eu", "arena"));
    CHECK(router.route(msg, d) && d.subscribers.size() == 1 && d.subscribers[0] == 77);
    CHECK(router.publish(msg, broadcast) && broadcast[0].subscribers.size() == 1);
    CHECK(table.set_active(1, false) && table.set_active(2, false));
    broadcast.clear();
    CHECK(router.publish(msg, broadcast) && broadcast.empty());
    CHECK(router.subscriptions.unsubscribe(77, "eu", "arena"));
    CHECK(!router.publish(msg, broadcast));
}

static void test_handoff()
{
    RouteTable table;
    CHECK(table.register_route({1, "eu", "arena", NetAddr::loopback(9001), 4, 1, true}));
    CHECK(table.register_route({2, "eu", "arena", NetAddr::loopback(9002), 4, 0, true}));
    Router router(&table);

    HandoffTicket t;
    t.entity_id = 42; t.src_node = 1; t.dst_node = 2;
    t.zone = "eu"; t.room = "arena"; t.token = 12345; t.expires_at = 100.0;
    t.state = {1, 2, 3, 4};
    std::vector<u8> wire, bad;
    CHECK(encode_handoff_ticket(t, wire));
    HandoffTicket decoded;
    CHECK(decode_handoff_ticket(wire.data(), wire.size(), decoded));
    CHECK(decoded.entity_id == 42 && decoded.token == 12345 &&
          decoded.expires_at == 100.0 && decoded.state == t.state &&
          decoded.zone == "eu" && decoded.room == "arena");
    bad = wire; bad[kHandoffHeaderSize + 5] ^= 1;
    CHECK(!decode_handoff_ticket(bad.data(), bad.size(), decoded));
    bad = wire; bad[0] ^= 1;
    CHECK(!decode_handoff_ticket(bad.data(), bad.size(), decoded));
    bad = wire; bad.push_back(0);
    CHECK(!decode_handoff_ticket(bad.data(), bad.size(), decoded));
    bad = wire; bad.pop_back();
    CHECK(!decode_handoff_ticket(bad.data(), bad.size(), decoded));
    CHECK(!decode_handoff_ticket(nullptr, 0, decoded));
    CHECK(!encode_handoff_ticket(HandoffTicket{}, wire));

    u32 hooks_fired = 0;
    router.hooks.on_handoff = [&](const HandoffTicket &) { ++hooks_fired; };
    std::vector<u8> migration_wire;
    CHECK(router.begin_migration(t, migration_wire));
    CHECK(router.pending_migrations() == 1 && hooks_fired == 1);
    HandoffTicket arrived;
    CHECK(router.complete_handoff(migration_wire.data(), migration_wire.size(), arrived, 50.0));
    CHECK(arrived.entity_id == 42 && arrived.state == t.state && arrived.token == t.token);
    CHECK(!router.complete_handoff(migration_wire.data(), migration_wire.size(), arrived, 101.0));
    CHECK(router.complete_migration(42, arrived.token));
    CHECK(router.pending_migrations() == 0 && table.find(1)->load == 0 && table.find(2)->load == 1);
    CHECK(!router.complete_migration(42, arrived.token));
    CHECK(!router.cancel_migration(42, arrived.token));

    CHECK(router.begin_migration(t, migration_wire));
    CHECK(!router.begin_migration(t, migration_wire)); // 重复 entity 拒绝
    CHECK(router.cancel_migration(42, arrived.token));
    CHECK(router.pending_migrations() == 0);
    HandoffTicket pending;
    CHECK(!router.find_pending(42, pending));

    router.hooks.authorize_handoff = [](const HandoffTicket &) { return false; };
    CHECK(!router.begin_migration(t, migration_wire));
    router.hooks.authorize_handoff = nullptr;
    router.hooks.encode_handoff = [](const HandoffTicket &in, std::vector<u8> &o) {
        if (!encode_handoff_ticket(in, o)) return false;
        for (u8 &b : o) b ^= 0x5Au;
        return true;
    };
    router.hooks.decode_handoff = [](const u8 *d, std::size_t n, HandoffTicket &o) {
        std::vector<u8> copy(d, d + n);
        for (u8 &b : copy) b ^= 0x5Au;
        return decode_handoff_ticket(copy.data(), copy.size(), o);
    };
    t.nonce = 999;
    CHECK(router.begin_migration(t, migration_wire));
    CHECK(router.complete_handoff(migration_wire.data(), migration_wire.size(), arrived, -1.0));
    CHECK(arrived.entity_id == 42 && arrived.state == t.state && arrived.nonce == 999);
    CHECK(!router.complete_handoff(migration_wire.data(), migration_wire.size(), arrived, -1.0));
    CHECK(router.cancel_migration(42, arrived.token));
    router.hooks.encode_handoff = nullptr;
    router.hooks.decode_handoff = nullptr;
    CHECK(!router.complete_handoff(nullptr, 0, arrived));
}

// ---------- M16: 玩法与网络衔接 ----------

static gameplay::Combatant make_test_combatant(u32 weapon)
{
    gameplay::Combatant c;
    c.pos = {1.25f, -2.5f, 0.0f};
    c.vel = {0.5f, -0.25f, 0.0f};
    c.yaw = 0.75f;
    c.pitch = -0.2f;
    c.health = 73.5f;
    c.armor = 42.25f;
    c.alive = true;
    c.grounded = true;
    c.team = gameplay::Team::A;
    c.weapon = weapon;
    c.ammo = 17;
    c.life_sequence = 9;
    return c;
}

static void test_gameplay_snapshot_mapping()
{
    CHECK(gameplay_snapshot_field_count(256) <= 4096);
    CHECK(gameplay_snapshot_field_count(999) == gameplay_snapshot_field_count(256));

    gameplay::GameplayWorld w;
    gameplay::WeaponSpec spec;
    spec.name = "rifle";
    CHECK(w.add_weapon(spec) == 1);
    u32 id1 = w.add_actor(make_test_combatant(1));
    gameplay::Combatant c2 = make_test_combatant(1);
    c2.pos = {3.0f, 4.0f, 0.0f};
    c2.team = gameplay::Team::B;
    c2.alive = false;
    c2.health = 0.0f;
    u32 id2 = w.add_actor(c2);
    CHECK(id1 != kInvalidHandle && id2 != kInvalidHandle);
    w.rules().score[0] = 3;
    w.rules().score[1] = 5;
    w.rules().kills = 8;
    w.rules().team_mode = true;
    w.rules().score_limit = 20;

    Snapshot snap;
    CHECK(world_to_snapshot(w, snap));
    CHECK(snap.fields.size() == kBridgeRuleFields + 2 * kBridgeActorFields);
    CHECK(snap.fields[0] == 2 && static_cast<i32>(snap.fields[1]) == 3 &&
          snap.fields[3] == 8 && (snap.fields[4] & 1u) == 1 &&
          (snap.fields[4] >> 2) == 20u);
    std::vector<u8> blob;
    CHECK(encode_snapshot_blob(snap, blob));
    Snapshot decoded;
    CHECK(decode_snapshot_blob(blob.data(), blob.size(), decoded));
    CHECK(decoded.fields == snap.fields);

    gameplay::GameplayWorld w2;
    CHECK(w2.add_weapon(spec) == 1);
    CHECK(apply_snapshot_to_world(snap, w2));
    CHECK(w2.actor_count() == 2 && w2.rules().score[0] == 3 &&
          w2.rules().score[1] == 5 && w2.rules().kills == 8 &&
          w2.rules().team_mode && w2.rules().score_limit == 20);
    std::vector<gameplay::Combatant> restored;
    w2.each_actor([&](const gameplay::Combatant &c) { restored.push_back(c); });
    CHECK(restored.size() == 2);
    CHECK(std::fabs(restored[0].pos.x - 1.25f) < 0.02f &&
          std::fabs(restored[0].pos.y + 2.5f) < 0.02f &&
          std::fabs(restored[0].vel.x - 0.5f) < 0.02f &&
          std::fabs(restored[0].yaw - 0.75f) < 0.001f &&
          std::fabs(restored[0].health - 73.5f) < 0.02f &&
          restored[0].team == gameplay::Team::A && restored[0].weapon == 1 &&
          restored[0].ammo == 17 && restored[0].life_sequence == 9);
    CHECK(!restored[1].alive && restored[1].team == gameplay::Team::B);

    Snapshot bad = snap;
    bad.fields.pop_back();
    gameplay::GameplayWorld w3;
    CHECK(!apply_snapshot_to_world(bad, w3) && w3.actor_count() == 0);
    bad = snap; bad.fields[0] = 0;
    CHECK(!apply_snapshot_to_world(bad, w3));
    bad = snap; bad.fields[kBridgeRuleFields + 9] = static_cast<u32>(-1); // 负血量
    CHECK(!apply_snapshot_to_world(bad, w3));
    bad = snap; bad.fields[kBridgeRuleFields + 12] |= 3u << 2; // 非法 team=3
    CHECK(!apply_snapshot_to_world(bad, w3));
    bad = snap; bad.fields[kBridgeRuleFields + 12] |= 63u << 4; // 武器越界
    CHECK(!apply_snapshot_to_world(bad, w3));

    gameplay::GameplayWorld bad_world;
    u32 bad_id = bad_world.add_actor(make_test_combatant(1));
    bad_world.actor(bad_id)->pos.x = std::numeric_limits<f32>::quiet_NaN();
    Snapshot untouched = snap;
    CHECK(!world_to_snapshot(bad_world, untouched) && untouched.fields == snap.fields);

    std::vector<u8> wblob;
    CHECK(encode_gameplay_world(w, wblob));
    gameplay::GameplayWorld w4;
    CHECK(w4.add_weapon(spec) == 1);
    CHECK(decode_gameplay_world(wblob.data(), wblob.size(), w4));
    CHECK(w4.actor_count() == 2 && w4.rules().kills == 8 && w4.rules().score[1] == 5);
    std::vector<gameplay::Combatant> full;
    w4.each_actor([&](const gameplay::Combatant &c) { full.push_back(c); });
    CHECK(std::fabs(full[0].health - 73.5f) < 1e-5f &&
          std::fabs(full[0].armor - 42.25f) < 1e-5f &&
          std::fabs(full[0].yaw - 0.75f) < 1e-5f &&
          full[0].life_sequence == 9 && full[0].ammo == 17);
    std::vector<u8> bad_wblob = wblob;
    bad_wblob[kGameplayWorldHeaderSize + 5] ^= 1;
    CHECK(!decode_gameplay_world(bad_wblob.data(), bad_wblob.size(), w4));
    CHECK(!decode_gameplay_world(nullptr, 0, w4));
    bad_wblob = wblob; bad_wblob.push_back(0);
    CHECK(!decode_gameplay_world(bad_wblob.data(), bad_wblob.size(), w4));

    InputCommand cmd;
    cmd.sequence = 3; cmd.tick = 7; cmd.move_x = 200; cmd.move_y = 128; cmd.buttons = 3;
    gameplay::MoveIntent intent;
    input_to_intent(cmd, intent);
    CHECK(std::fabs(intent.forward - 0.0f) < 1e-6f &&
          std::fabs(intent.strafe - (72.0f / 127.0f)) < 1e-5f &&
          intent.jump && intent.firing);
    InputCommand roundtrip;
    intent_to_input(cmd.sequence, cmd.tick, intent, roundtrip);
    CHECK(roundtrip.move_x == 200 && roundtrip.move_y == 128 && roundtrip.buttons == 3);
    CHECK(validate_gameplay_input(1, cmd) && !validate_gameplay_input(0, cmd));
    cmd.move_x = 256;
    CHECK(!validate_gameplay_input(1, cmd));
}

static void test_gameplay_authority()
{
    gameplay::WeaponSpec spec;
    spec.name = "rifle";
    GameplayAuthority ga(4, 1.0f / 60.0f);
    CHECK(ga.world().add_weapon(spec) == 1);
    CHECK(ga.field_count() == gameplay_snapshot_field_count(4));
    u32 id = ga.world().add_actor(make_test_combatant(1));
    CHECK(id != kInvalidHandle);
    CHECK(ga.sync_from_world() == Status::Ok);
    CHECK(ga.authority().snapshot().fields[0] == 1);

    InputCommand cmd;
    cmd.sequence = 1; cmd.tick = 1;
    cmd.move_y = 220; // forward
    cmd.move_x = 128;
    CHECK(ga.submit_input(1, cmd) == Status::Ok);
    CHECK(ga.submit_input(0, cmd) == Status::InvalidArgument);
    cmd.move_x = 999;
    CHECK(ga.submit_input(1, cmd) == Status::BadPacket);
    CHECK(ga.authority().rejected_inputs() == 1);
    cmd.move_x = 128;

    CHECK(ga.submit_input(1, cmd) == Status::Ok);
    CHECK(ga.step(1) == Status::Ok);
    CHECK(ga.authority().snapshot().tick == 1 && ga.authority().snapshot().fields[0] == 1);
    std::vector<gameplay::Combatant> actors;
    ga.world().each_actor([&](const gameplay::Combatant &c) { actors.push_back(c); });
    CHECK(actors.size() == 1 && actors[0].pos.x > 1.25f);

    Snapshot pred;
    CHECK(ga.predict(2, cmd, pred) == Status::Ok); // cmd 已于上方恢复合法值
    CHECK(pred.fields.size() == ga.field_count());
    u32 mismatches = 0;
    Snapshot corrected;
    CHECK(ga.reconcile(ga.authority().snapshot(), {cmd}, corrected, mismatches) == Status::Ok);
    int reconciled = 0;
    ga.hooks.on_reconcile = [&](const Snapshot &, const Snapshot &) { ++reconciled; };
    CHECK(ga.reconcile(ga.authority().snapshot(), {cmd}, corrected, mismatches) == Status::Ok);
    CHECK(reconciled == 1);

    WorldState state;
    CHECK(ga.export_state(state));
    CHECK(state.size() == 3 && state.find(kBridgeSnapshotKey) &&
          state.find(kBridgeWorldKey) && state.find(kBridgeAiBrainKey));
    GameplayAuthority restored(4, 1.0f / 60.0f);
    CHECK(restored.world().add_weapon(spec) == 1);
    CHECK(restored.import_state(state));
    CHECK(restored.authority().snapshot().fields == ga.authority().snapshot().fields);
    restored.world().each_actor([&](const gameplay::Combatant &c) { actors.push_back(c); });
    CHECK(restored.world().actor_count() == 1);
    WorldState bad_state = state;
    bad_state.put(kBridgeWorldKey, {1, 2, 3});
    CHECK(!restored.import_state(bad_state));

    RouteTable table;
    CHECK(table.register_route({1, "eu", "arena", NetAddr::loopback(9001), 4, 0, true}));
    CHECK(table.register_route({2, "eu", "arena", NetAddr::loopback(9002), 4, 0, true}));
    Router router(&table);
    HandoffTicket ticket;
    CHECK(ga.export_handoff(ticket, 42, 1, 2, "eu", "arena"));
    std::vector<u8> wire;
    CHECK(router.begin_migration(ticket, wire));
    HandoffTicket arrived;
    CHECK(router.complete_handoff(wire.data(), wire.size(), arrived));
    GameplayAuthority target(4, 1.0f / 60.0f);
    CHECK(target.world().add_weapon(spec) == 1);
    CHECK(target.import_handoff(arrived));
    CHECK(target.authority().snapshot().fields == ga.authority().snapshot().fields);
    CHECK(router.complete_migration(42, arrived.token) && router.pending_migrations() == 0);
    CHECK(!target.import_handoff(HandoffTicket{}));

    ServerAuthority auth(ga.field_count());
    CHECK(auth.restore(ga.authority().snapshot()) == Status::Ok);
    CHECK(auth.snapshot().fields == ga.authority().snapshot().fields);
    CHECK(auth.submit_input(1, cmd) == Status::Ok);
    CHECK(auth.restore(ga.authority().snapshot()) == Status::Ok);
    CHECK(auth.pending_inputs(1).empty());
    CHECK(auth.restore(Snapshot{0, 0, {0x0F}, {1, 2}}) == Status::InvalidArgument);

    int custom_steps = 0;
    u32 prev_pos_x = ga.authority().snapshot().fields[6];
    ga.hooks.step_simulation = [&](u32 tick, const std::vector<InputCommand> &,
                                   const Snapshot &base) {
        ++custom_steps;
        Snapshot s = base;
        s.tick = tick;
        if (s.fields.size() > 6) ++s.fields[6];
        return s;
    };
    CHECK(ga.step(2) == Status::Ok && custom_steps == 1);
    CHECK(ga.authority().snapshot().tick == 2 &&
          ga.authority().snapshot().fields[6] == prev_pos_x + 1);
}

static void test_persistence_closure()
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "octa_m16_close_lock";
    fs::remove_all(root);
    fs::create_directories(root);
    const std::string lock_path = (root / "j.lock").string();

    platform::FileLock l1, l2;
    CHECK(l1.lock(lock_path) && l1.is_locked());
    CHECK(!l2.lock(lock_path) && !l2.is_locked());
    l1.unlock();
    CHECK(!l1.is_locked() && l2.lock(lock_path));
    platform::FileLock moved = std::move(l2);
    CHECK(moved.is_locked() && !l2.is_locked());
    moved.unlock();

    const u64 key = 0x123456789ABCDEF0ull;
    std::vector<u8> payload = {1, 2, 3, 4, 5};
    std::vector<u8> frame;
    CHECK(encode_state_frame(payload, frame, key));
    std::vector<u8> decoded;
    CHECK(decode_state_frame(kStateFrameMagic, frame.data(), frame.size(), decoded, key));
    CHECK(decoded == payload);
    CHECK(!decode_state_frame(kStateFrameMagic, frame.data(), frame.size(), decoded, 0));
    CHECK(!decode_state_frame(kStateFrameMagic, frame.data(), frame.size(), decoded, key + 1));
    std::vector<u8> bad = frame;
    bad[8] ^= 1;
    CHECK(!decode_state_frame(kStateFrameMagic, bad.data(), bad.size(), decoded, key));
    bad = frame; bad[2] = 1; bad.resize(frame.size() - kPersistAuthTagSize); // 降级为 v1
    CHECK(!decode_state_frame(kStateFrameMagic, bad.data(), bad.size(), decoded, key));

    Snapshot snap;
    snap.tick = 7; snap.fields = {1, 2, 3, 4};
    snap.mask.assign(1, 0x0Fu);
    std::vector<u8> sblob;
    CHECK(encode_snapshot_blob(snap, sblob, key));
    Snapshot sdec;
    CHECK(decode_snapshot_blob(sblob.data(), sblob.size(), sdec, key) && sdec.fields == snap.fields);
    CHECK(!decode_snapshot_blob(sblob.data(), sblob.size(), sdec, 0));

    Wal wal;
    CHECK(wal.append({WalOpType::Put, 9, 3, 1, {42}}) && wal.serialize(sblob, key));
    Wal wdec;
    CHECK(wdec.deserialize(sblob.data(), sblob.size(), key) && wdec.record_count() == 1);
    CHECK(!wdec.deserialize(sblob.data(), sblob.size(), 0));

    resource::Vfs vfs;
    CHECK(vfs.add_dir(root.string()));
    VfsStore vs(&vfs), vs2(&vfs);
    CHECK(vs.lock("state/a.bin") && !vs2.lock("state/a.bin") && vs.exists("state/a.bin") == false);
    CHECK(vs.atomic_write("state/a.bin", frame));
    CHECK(!vfs.exists("state/a.bin.octatmp") && vfs.exists("state/a.bin"));
    CHECK(!vs2.lock("state/a.bin"));
    vs.unlock();
    CHECK(vs2.lock("state/a.bin"));
    vs2.unlock();

    MemoryStore mem;
    StateJournal j;
    j.hooks.mac_key = key;
    CHECK(j.open(&mem, "s.bin", "w.bin"));
    CHECK(j.stage({WalOpType::Put, 3, 1, 1, {7, 8}}));
    CHECK(j.commit());
    WorldState loaded;
    std::vector<u8> vv;
    CHECK(j.load(loaded) && loaded.tick == 1 && loaded.get(3, vv) &&
          vv == std::vector<u8>{7, 8});
    j.close();
    StateJournal wrong;
    CHECK(!wrong.open(&mem, "s.bin", "w.bin"));
    StateJournal reopened;
    reopened.hooks.mac_key = key;
    CHECK(reopened.open(&mem, "s.bin", "w.bin"));
    CHECK(reopened.recover(loaded) && loaded.size() == 1);
    reopened.close();

    CHECK(vfs.rename_file("state/a.bin", "state/b.bin"));
    CHECK(!vfs.exists("state/a.bin") && vfs.exists("state/b.bin"));
    CHECK(vfs.remove_file("state/b.bin") && !vfs.exists("state/b.bin"));
    vfs.clear();
    fs::remove_all(root);
}

static void test_router_closure()
{
    const u64 key = 0xCAFEBABE12345678ull;
    MessageEnvelope m;
    m.id = 11; m.src_node = 1; m.dst_node = 2;
    m.zone = "eu"; m.room = "arena"; m.channel = 3; m.timestamp = 1.5;
    m.payload = {10, 20, 30};
    std::vector<u8> wire;
    CHECK(encode_route_message(m, wire, key));
    MessageEnvelope got;
    CHECK(decode_route_message(wire.data(), wire.size(), got, key));
    CHECK(got.id == 11 && got.payload == m.payload && got.timestamp == 1.5);
    CHECK(!decode_route_message(wire.data(), wire.size(), got, 0));
    CHECK(!decode_route_message(wire.data(), wire.size(), got, key + 1));
    std::vector<u8> bad = wire; bad[7] ^= 1;
    CHECK(!decode_route_message(bad.data(), bad.size(), got, key));

    HandoffTicket t;
    t.entity_id = 77; t.src_node = 1; t.dst_node = 2;
    t.zone = "eu"; t.room = "arena"; t.token = 0; t.nonce = 4242;
    t.expires_at = 100.0; t.state = {5, 6, 7};
    CHECK(encode_handoff_ticket(t, wire, key));
    HandoffTicket dec;
    CHECK(decode_handoff_ticket(wire.data(), wire.size(), dec, key));
    CHECK(dec.nonce == 4242 && dec.state == t.state && dec.expires_at == 100.0);
    CHECK(!decode_handoff_ticket(wire.data(), wire.size(), dec, 0));
    bad = wire; bad[0] ^= 1;
    CHECK(!decode_handoff_ticket(bad.data(), bad.size(), dec, key));

    // 无 nonce 的 v1 票据仍可解码（兼容旧格式）
    std::vector<u8> legacy(wire.begin() + 0, wire.end() - kHandoffTagSize - 8);
    legacy[4] = 1;
    const u32 plen = static_cast<u32>(legacy.size() - kHandoffHeaderSize);
    for (int i = 0; i < 4; ++i) legacy[8 + i] = static_cast<u8>((plen >> (8 * i)) & 0xFFu);
    const u32 crc = resource::crc32_bytes(legacy.data() + kHandoffHeaderSize, plen);
    for (int i = 0; i < 4; ++i) legacy[12 + i] = static_cast<u8>((crc >> (8 * i)) & 0xFFu);
    CHECK(decode_handoff_ticket(legacy.data(), legacy.size(), dec, 0) && dec.nonce == 0);

    RouteTable table;
    CHECK(table.register_route({1, "eu", "arena", NetAddr::loopback(9001), 10, 0, true}));
    CHECK(table.register_route({2, "eu", "arena", NetAddr::loopback(9002), 10, 0, true}));
    Router r(&table);
    r.set_ticket_key(key);
    t.nonce = 0;
    std::vector<u8> mig_wire;
    CHECK(r.begin_migration(t, mig_wire));
    HandoffTicket arrived;
    CHECK(r.complete_handoff(mig_wire.data(), mig_wire.size(), arrived, 50.0));
    CHECK(arrived.nonce != 0 && arrived.entity_id == 77);
    CHECK(!r.complete_handoff(mig_wire.data(), mig_wire.size(), arrived, 50.0)); // nonce 重放拒绝
    CHECK(r.seen_nonces() == 1);
    CHECK(r.complete_migration(77, arrived.token));

    MemoryStore ms;
    t.entity_id = 78; t.nonce = 0;
    CHECK(r.begin_migration(t, mig_wire));
    CHECK(r.save_pending(ms, "mig.bin"));
    Router restored(&table);
    restored.set_ticket_key(key);
    CHECK(!restored.find_pending(78, arrived) && !restored.complete_migration(78, arrived.token));
    CHECK(restored.load_pending(ms, "mig.bin"));
    CHECK(restored.pending_migrations() == 1 && restored.find_pending(78, arrived));
    CHECK(restored.seen_nonces() == 1);
    CHECK(restored.complete_handoff(mig_wire.data(), mig_wire.size(), arrived, 50.0));
    CHECK(restored.seen_nonces() == 2);
    CHECK(!restored.complete_handoff(mig_wire.data(), mig_wire.size(), arrived, 50.0));
    CHECK(restored.complete_migration(78, arrived.token));

    NetHost server(HostMode::Server), client(HostMode::Client);
    CHECK(server.start(0) == Status::Ok);
    const NetAddr sa{std::array<u8, 4>{127, 0, 0, 1}, server.local_port()};
    CHECK(client.start(0, &sa) == Status::Ok && client.connect(sa) == Status::Ok);
    RouteTable ta, tb;
    CHECK(ta.register_route({1, "eu", "arena", sa, 10, 0, true}));
    CHECK(tb.register_route({2, "eu", "arena", NetAddr::loopback(client.local_port()), 10, 0, true}));
    Router ra(&ta), rb(&tb);
    ra.set_ticket_key(key); rb.set_ticket_key(key);
    ra.attach_host(&server); rb.attach_host(&client);
    for (int i = 0; i < 20; ++i) {
        std::vector<MessageEnvelope> tmp;
        ra.poll(tmp); rb.poll(tmp);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    MessageEnvelope forward_msg;
    forward_msg.zone = "eu"; forward_msg.room = "arena"; forward_msg.payload = {9, 8, 7};
    RouteDecision fwd_dec;
    CHECK(ra.forward(forward_msg, 1, &fwd_dec) && fwd_dec.target_node == 1);
    bool delivered = false;
    for (int i = 0; i < 40; ++i) {
        std::vector<MessageEnvelope> list;
        rb.poll(list);
        for (const auto &e : list) {
            if (e.payload == forward_msg.payload) delivered = true;
        }
        if (delivered) break;
        std::vector<MessageEnvelope> tmp;
        ra.poll(tmp);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(delivered);
    forward_msg.payload = {4, 5, 6};
    CHECK(rb.forward(forward_msg, 1));
    bool back_delivered = false;
    for (int i = 0; i < 40; ++i) {
        std::vector<MessageEnvelope> list;
        ra.poll(list);
        for (const auto &e : list) {
            if (e.payload == forward_msg.payload) back_delivered = true;
        }
        if (back_delivered) break;
        std::vector<MessageEnvelope> tmp;
        rb.poll(tmp);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(back_delivered);
    client.stop(); server.stop();
}

static void test_gameplay_closure()
{
    const u64 key = 0x1122334455667788ull;
    gameplay::GameplayWorld w;
    gameplay::WeaponSpec spec;
    spec.name = "plasma";
    spec.mode = gameplay::FireMode::Projectile;
    spec.damage = 17.5f;
    spec.cooldown = 0.3f;
    spec.speed = 24.0f;
    spec.magazine = 12;
    const u32 wid = w.add_weapon(spec);
    CHECK(wid == 1 && w.set_weapon_name(wid, "plasma") != nullptr);
    CHECK(std::strcmp(w.weapon(wid)->name, "plasma") == 0);
    gameplay::Combatant c = make_test_combatant(wid);
    const u32 id1 = w.add_actor(c);
    CHECK(w.remove_actor(id1));
    const u32 id2 = w.add_actor(c);
    CHECK(id2 != id1 && w.actor(id2) != nullptr);
    w.rules().respawn_delay = 3.25f;
    gameplay::Projectile pr;
    pr.owner = id2; pr.owner_seq = 4; pr.weapon = wid;
    pr.pos = {1.0f, 2.0f, 3.0f}; pr.vel = {4.0f, 5.0f, 6.0f};
    pr.damage = 17.5f; pr.blast_radius = 1.25f; pr.knockback = 2.0f; pr.ttl = 1.5f;
    pr.bounces = 2; pr.active = true;
    w.set_projectiles({pr});

    Snapshot base;
    CHECK(world_to_snapshot(w, base) && base.fields[kBridgeRuleFields] == id2);
    gameplay::GameplayWorld w2;
    CHECK(w2.add_weapon(spec) == wid && apply_snapshot_to_world(base, w2));
    Snapshot base2;
    CHECK(world_to_snapshot(w2, base2) && base2.fields == base.fields);
    CHECK(w2.actor(id2) != nullptr);

    std::vector<u8> blob;
    CHECK(encode_gameplay_world(w, blob, key));
    gameplay::GameplayWorld w3;
    CHECK(decode_gameplay_world(blob.data(), blob.size(), w3, key));
    CHECK(!decode_gameplay_world(blob.data(), blob.size(), w3, key + 1));
    CHECK(w3.weapon_count() == 1 && w3.projectile_count() == 1);
    CHECK(std::strcmp(w3.weapon(1)->name, "plasma") == 0 &&
          w3.weapon(1)->magazine == 12 && w3.weapon(1)->mode == gameplay::FireMode::Projectile);
    CHECK(std::fabs(w3.rules().respawn_delay - 3.25f) < 1e-6f);
    CHECK(std::fabs(w3.projectiles()[0].blast_radius - 1.25f) < 1e-6f &&
          w3.projectiles()[0].bounces == 2 && w3.projectiles()[0].owner == id2);
    CHECK(w3.actor(id2) != nullptr);
    gameplay::GameplayWorld w3_copy = w3;
    CHECK(std::strcmp(w3_copy.weapon(1)->name, "plasma") == 0);

    gameplay::AiBrain brain;
    CHECK(brain.add_agent(id2) == id2);
    gameplay::AiAgent *agent = brain.agent(id2);
    agent->skill.sight_max = 55.0f;
    agent->target_id = 99;
    agent->stack.push_back({gameplay::AiState::Pursue, 12, 7, 2.5f});
    agent->route.push_back(3);
    agent->avoid.add(5, 1.5f);
    std::vector<u8> ai_blob;
    CHECK(encode_ai_brain(brain, ai_blob, key));
    gameplay::AiBrain brain2;
    CHECK(decode_ai_brain(ai_blob.data(), ai_blob.size(), brain2, key));
    CHECK(!decode_ai_brain(ai_blob.data(), ai_blob.size(), brain2, 0));
    CHECK(brain2.agent_count() == 1 && brain2.agent(id2) != nullptr);
    CHECK(std::fabs(brain2.agent(id2)->skill.sight_max - 55.0f) < 1e-6f &&
          brain2.agent(id2)->target_id == 99 &&
          brain2.agent(id2)->stack.size() == 3 &&
          brain2.agent(id2)->route.size() == 1 &&
          brain2.agent(id2)->avoid.entries.size() == 1);

    Snapshot ext;
    CHECK(world_to_snapshot_ext(w, ext, &brain));
    std::vector<u8> ext_blob;
    CHECK(encode_snapshot_blob(ext, ext_blob, key));
    Snapshot ext_dec;
    CHECK(decode_snapshot_blob(ext_blob.data(), ext_blob.size(), ext_dec, key));
    gameplay::GameplayWorld w5;
    gameplay::AiBrain b5;
    CHECK(apply_snapshot_ext(ext_dec, w5, &b5));
    Snapshot ext5;
    CHECK(world_to_snapshot_ext(w5, ext5, &b5) && ext5.fields == ext.fields);
    const std::size_t ext_marker_index =
        kBridgeRuleFields + 1 * kBridgeActorFields;
    Snapshot bad_ext = ext;
    bad_ext.fields[ext_marker_index] ^= 1;
    CHECK(!apply_snapshot_ext(bad_ext, w5, &b5));
    bad_ext = ext;
    bad_ext.fields.back() = 0x7FC00000u; // NaN 半径
    CHECK(!apply_snapshot_ext(bad_ext, w5, &b5));

    GameplayAuthority ga(4, 1.0f / 30.0f);
    ga.mac_key = key;
    CHECK(ga.world().add_weapon(spec) == wid);
    const u32 gid = ga.world().add_actor(make_test_combatant(wid));
    CHECK(ga.ai().add_agent(gid) == gid);
    ga.ai().agent(gid)->target_id = 42;
    ga.world().rules().respawn_delay = 2.75f;
    CHECK(ga.sync_from_world() == Status::Ok);
    InputCommand cmd;
    cmd.move_x = 200; cmd.move_y = 160;
    CHECK(ga.submit_input(1, cmd) == Status::Ok && ga.step(1) == Status::Ok);
    Snapshot snap1 = ga.authority().snapshot();
    CHECK(snap1.tick == 1 && ga.history().size() == 2);
    Snapshot replayed;
    CHECK(ga.rewind_and_replay(0, {cmd}, replayed) == Status::Ok);
    CHECK(replayed.tick == snap1.tick && replayed.fields == snap1.fields);
    CHECK(ga.rewind_and_replay(999, {cmd}, replayed) == Status::InvalidArgument);

    WorldState state;
    CHECK(ga.export_state(state) && state.size() == 3);
    GameplayAuthority restored_ga(4, 1.0f / 30.0f);
    restored_ga.mac_key = key;
    CHECK(restored_ga.import_state(state));
    CHECK(restored_ga.authority().snapshot().fields == snap1.fields);
    CHECK(std::fabs(restored_ga.world().rules().respawn_delay - 2.75f) < 1e-6f);
    CHECK(restored_ga.ai().agent_count() == 1 &&
          restored_ga.ai().agent(gid)->target_id == 42);

    HandoffTicket ht;
    CHECK(ga.export_handoff(ht, 5, 1, 2, "eu", "arena"));
    GameplayAuthority handoff_ga(4, 1.0f / 30.0f);
    handoff_ga.mac_key = key;
    CHECK(handoff_ga.import_handoff(ht));
    CHECK(handoff_ga.authority().snapshot().fields == snap1.fields);
    CHECK(handoff_ga.ai().agent_count() == 1);

    SnapshotJitterBuffer jb(0.10);
    Snapshot s0; s0.tick = 1; s0.fields = {100, 200}; s0.mask = {0x03};
    Snapshot s1; s1.tick = 2; s1.fields = {300, 400}; s1.mask = {0x03};
    Snapshot sampled;
    CHECK(jb.push(s0, 0.0) && jb.push(s1, 0.1));
    CHECK(!jb.push(s0, 0.2) && jb.dropped() == 1);
    CHECK(!jb.sample(0.0, sampled));
    CHECK(jb.sample(0.10, sampled) && sampled.fields == s0.fields);
    CHECK(jb.sample(0.15, sampled) && sampled.fields == std::vector<u32>{200, 300});
    jb.reset();
    CHECK(jb.size() == 0 && jb.dropped() == 0);

    SnapshotHistory hist;
    hist.push(s0); hist.push(s1);
    Snapshot found;
    CHECK(hist.size() == 2 && hist.find(1, found) && found.fields == s0.fields);
    CHECK(!hist.find(3, found));
    hist.clear();
    CHECK(hist.size() == 0);
}

int main()
{
    test_addr();
    test_packet();
    test_reliable_channel();
    test_udp_socket();
    test_host_loopback();
    test_host_deny_and_timeout();
    test_delta();
    test_authority();
    test_http();
    test_websocket();
    test_tcp_websocket();
    test_fragmentation_and_auth();
    test_kinematic();
    test_world_state_codec();
    test_stores_and_journal();
    test_vfs_journal();
    test_route_table_and_router();
    test_handoff();
    test_gameplay_snapshot_mapping();
    test_gameplay_authority();
    test_persistence_closure();
    test_router_closure();
    test_gameplay_closure();
    std::printf("[net-test] RESULT: %d passed, %d failed\n", g_total - g_failed, g_failed);
    return g_failed ? 1 : 0;
}
