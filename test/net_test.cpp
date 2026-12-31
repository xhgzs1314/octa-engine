#include "net/net.h"

#include <chrono>
#include <cstdio>
#include <cstring>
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
    std::printf("[net-test] RESULT: %d passed, %d failed\n", g_total - g_failed, g_failed);
    return g_failed ? 1 : 0;
}
