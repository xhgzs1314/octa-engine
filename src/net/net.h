#pragma once

#include "core/types.h"

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace octa::net {

constexpr u32 kProtocolMagic = 0x4F435441u;
constexpr u16 kProtocolVersion = 1;
constexpr std::size_t kMaxPacketSize = 4096;
constexpr std::size_t kMaxPayload = 1400;
constexpr u32 kMaxPeers = 64;
constexpr u32 kReliableWindow = 64;
constexpr u32 kAckBits = 32;
constexpr std::size_t kHeaderSize = 19;
constexpr std::size_t kFragmentHeaderSize = 14;
constexpr std::size_t kMaxFragmentPayload = kMaxPayload - kFragmentHeaderSize;
constexpr u32 kMaxFragments = 64;
constexpr std::size_t kMaxMessageSize = kMaxFragmentPayload * kMaxFragments;

enum class Status {
    Ok,
    InvalidArgument,
    WouldBlock,
    Closed,
    TooLarge,
    BadPacket,
    Timeout,
    SocketError,
    Unsupported,
};

const char *status_name(Status s);

struct NetAddr {
    std::array<u8, 4> ip{127, 0, 0, 1};
    u16 port = 0;

    bool operator==(const NetAddr &o) const { return ip == o.ip && port == o.port; }
    bool operator!=(const NetAddr &o) const { return !(*this == o); }
    std::string str() const;
    static NetAddr loopback(u16 port);
    static bool parse(const char *text, NetAddr &out);
};

// 平台无关的非阻塞 UDP 句柄（Win32/Winsock2 实现隐藏在 .cpp）
class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket &) = delete;
    UdpSocket &operator=(const UdpSocket &) = delete;
    UdpSocket(UdpSocket &&other) noexcept;
    UdpSocket &operator=(UdpSocket &&other) noexcept;

    Status open(u16 port = 0, bool nonblocking = true);
    void close();
    bool is_open() const { return impl_ != 0; }
    u16 local_port() const { return port_; }
    Status send_to(const NetAddr &dst, const void *data, std::size_t len);
    Status recv_from(void *buf, std::size_t cap, NetAddr &src, std::size_t &received);

private:
    std::uintptr_t impl_ = 0;
    u16 port_ = 0;
};

// 平台无关的非阻塞 TCP 句柄与监听（Win32/Winsock2 实现隐藏在 .cpp）
class TcpSocket {
public:
    TcpSocket() = default;
    ~TcpSocket();
    TcpSocket(const TcpSocket &) = delete;
    TcpSocket &operator=(const TcpSocket &) = delete;
    TcpSocket(TcpSocket &&other) noexcept;
    TcpSocket &operator=(TcpSocket &&other) noexcept;

    Status open(bool nonblocking = true);
    Status connect(const NetAddr &remote);
    Status wait_connect(f64 timeout_sec = 2.0);
    void close();
    bool is_open() const { return impl_ != 0; }
    u16 local_port() const { return port_; }
    NetAddr peer_addr() const { return peer_; }
    Status send(const void *data, std::size_t len, std::size_t &sent);
    Status recv(void *buf, std::size_t cap, std::size_t &received);
    Status wait_readable(f64 timeout_sec = 2.0) const;

private:
    friend class TcpListener;
    std::uintptr_t impl_ = 0;
    u16 port_ = 0;
    NetAddr peer_;
    bool nonblocking_ = true;
};

class TcpListener {
public:
    TcpListener() = default;
    ~TcpListener();
    TcpListener(const TcpListener &) = delete;
    TcpListener &operator=(const TcpListener &) = delete;
    TcpListener(TcpListener &&other) noexcept;
    TcpListener &operator=(TcpListener &&other) noexcept;

    Status open(u16 port = 0, bool nonblocking = true);
    Status accept(TcpSocket &out, NetAddr *client_addr = nullptr);
    void close();
    bool is_open() const { return impl_ != 0; }
    u16 local_port() const { return port_; }

private:
    std::uintptr_t impl_ = 0;
    u16 port_ = 0;
};

enum class PacketKind : u8 { Data = 0, Connect = 1, Accept = 2, Disconnect = 3, Ping = 4, Pong = 5, Fragment = 6 };
enum class Channel : u8 { Unreliable = 0, ReliableOrdered = 1, ReliableUnordered = 2 };

struct Packet {
    PacketKind kind = PacketKind::Data;
    Channel channel = Channel::Unreliable;
    u32 seq = 0;
    u32 ack = 0;
    u32 ack_bits = 0;
    std::vector<u8> payload;
};

bool encode_packet(const Packet &p, std::vector<u8> &out);
bool decode_packet(const u8 *data, std::size_t len, Packet &out);

struct PendingPacket {
    u32 seq = 0;
    f64 sent_time = 0.0;
    u32 retries = 0;
    std::vector<u8> wire;
};

// 每 peer 一个可靠通道，序号连续；有序/无序由交付策略决定
class ReliableChannel {
public:
    explicit ReliableChannel(Channel mode = Channel::ReliableOrdered);

    Channel mode() const { return mode_; }
    u32 next_send_seq() const { return next_send_; }
    u32 ack() const;
    u32 ack_bits() const;

    Status send(const std::vector<u8> &payload, f64 now, u32 &seq_out,
                std::vector<u8> &wire_out, PacketKind kind = PacketKind::Data);
    void on_ack(u32 ack, u32 ack_bits, f64 now, u32 &retransmits, u32 &lost);
    bool on_data(u32 seq, Channel channel, const std::vector<u8> &payload,
                 std::vector<std::vector<u8>> &deliver);
    bool has_retransmit(f64 now, f64 interval, std::vector<u8> &wire_out, f64 &sent_time);

    // 测试/底层传输注入：把已编码的可靠包直接登记进未确认窗口
    Status register_wire(u32 seq, f64 now, const std::vector<u8> &wire);
    void shift_sent_time(f64 delta);

private:
    Channel mode_;
    u32 next_send_ = 0;
    u32 next_recv_ = 0;
    u32 expected_deliver_ = 0;
    u32 highest_recv_ = 0;
    bool has_recv_ = false;
    std::array<PendingPacket, kReliableWindow> pending_;
    std::array<bool, kReliableWindow> pending_valid_{};
    std::array<std::vector<u8>, kReliableWindow> recv_buf_;
    std::array<bool, kReliableWindow> recv_valid_{};
    std::array<u32, kReliableWindow> recv_seq_{};
};

struct PeerStats {
    u32 rtt_ms = 0;
    u32 mtu = 0;
    u32 sent = 0;
    u32 received = 0;
    u32 retransmits = 0;
    u32 lost = 0;
};

struct FragmentAssembler {
    bool active = false;
    u32 frag_id = 0;
    u32 total_len = 0;
    u16 cap = 0;
    u16 count = 0;
    u16 received = 0;
    f64 last_recv = 0.0;
    std::vector<u8> data;
    std::array<u8, kMaxFragments> got{};
};

struct Peer {
    u32 id = 0;
    NetAddr addr;
    bool connected = false;
    f64 last_recv = 0.0;
    f64 rtt = 0.0;
    ReliableChannel reliable{Channel::ReliableOrdered};
    FragmentAssembler assembly;
    PeerStats stats;
};

struct NetEvent {
    enum class Type { Connect, Disconnect, Receive, Timeout, Error };
    Type type = Type::Receive;
    u32 peer_id = 0;
    NetAddr addr;
    std::vector<u8> data;
};

struct NetHooks {
    std::function<bool(u32, const NetAddr &)> validate_connect;
    std::function<void(u32, const NetAddr &)> on_connect;
    std::function<void(u32, const NetAddr &)> on_disconnect;
    std::function<bool(u32, const void *, std::size_t)> on_packet;
    // 出站/入站完整 wire 字节变换：注入加密/认证，默认直通
    std::function<bool(u32, std::vector<u8> &)> seal_packet;
    std::function<bool(u32, std::vector<u8> &)> open_packet;
};

enum class HostMode { Server, Client };

struct NetConfig {
    u32 max_peers = 16;
    f64 retry_interval = 0.25;
    f64 timeout = 5.0;
    f64 ping_interval = 1.0;
    u32 connect_timeout_ms = 3000;
    u32 mtu = static_cast<u32>(kMaxPayload);
};

class NetHost {
public:
    explicit NetHost(HostMode mode, const NetConfig &cfg = {});
    ~NetHost();
    NetHost(const NetHost &) = delete;
    NetHost &operator=(const NetHost &) = delete;

    Status start(u16 port, const NetAddr *remote = nullptr);
    void stop();
    bool is_running() const { return running_; }
    HostMode mode() const { return mode_; }
    u16 local_port() const { return sock_.local_port(); }
    const NetConfig &config() const { return cfg_; }

    Status connect(const NetAddr &remote);
    Status disconnect(u32 peer_id);
    Status send(u32 peer_id, const void *data, std::size_t len, Channel channel = Channel::ReliableOrdered);
    Status probe_mtu(u32 peer_id, u32 size);
    void tick(f64 now, std::vector<NetEvent> &events);

    const Peer *peer(u32 peer_id) const;
    u32 peer_count() const;
    void each_peer(const std::function<void(const Peer &)> &fn) const;

    NetHooks hooks;

private:
    u32 find_peer(const NetAddr &addr) const;
    u32 alloc_peer(const NetAddr &addr, f64 now);
    Status send_raw(const NetAddr &addr, const Packet &p);
    Status send_wire(u32 peer_id, const NetAddr &addr, const std::vector<u8> &wire);
    void handle_packet(const NetAddr &src, const Packet &p, f64 now, std::vector<NetEvent> &events);
    void drop_peer(u32 id, NetEvent::Type type, std::vector<NetEvent> &events);

    HostMode mode_;
    NetConfig cfg_;
    UdpSocket sock_;
    bool running_ = false;
    NetAddr remote_;
    u32 next_peer_id_ = 1;
    u32 next_frag_id_ = 1;
    f64 last_ping_ = 0.0;
    f64 now_ = 0.0;
    f64 connect_start_ = -1.0;
    bool has_now_ = false;
    std::vector<Peer> peers_;
};

// ---------- 快照与增量同步 ----------

struct Snapshot {
    u32 tick = 0;
    u32 base_tick = 0;
    std::vector<u8> mask;
    std::vector<u32> fields;
};

class DeltaEncoder {
public:
    explicit DeltaEncoder(std::size_t field_count);

    Status encode(const Snapshot &full, Snapshot &delta_out);
    Status decode(const Snapshot &delta, const Snapshot &base, Snapshot &full_out) const;
    Status serialize(const Snapshot &snap, std::vector<u8> &out) const;
    Status deserialize(const u8 *data, std::size_t len, Snapshot &out) const;
    const Snapshot &last() const { return last_; }
    void reset();
    std::size_t field_count() const { return field_count_; }

private:
    std::size_t field_count_;
    bool has_base_ = false;
    Snapshot last_;
};

// ---------- 服务端权威与客户端预测和解 ----------

struct InputCommand {
    u32 sequence = 0;
    u32 peer_id = 0;
    u32 tick = 0;
    u32 move_x = 0;
    u32 move_y = 0;
    u32 buttons = 0;
};

struct AuthHooks {
    std::function<bool(u32, const InputCommand &)> validate_input;
    std::function<Snapshot(u32, const std::vector<InputCommand> &, const Snapshot &)> step_simulation;
    std::function<void(const Snapshot &, const Snapshot &)> on_mismatch;
};

class ServerAuthority {
public:
    explicit ServerAuthority(std::size_t field_count = 2);

    AuthHooks hooks;
    Status submit_input(u32 peer_id, const InputCommand &cmd);
    Status step(u32 tick);
    Status restore(const Snapshot &state);
    Snapshot snapshot() const { return state_; }
    u32 rejected_inputs() const { return rejected_; }
    const std::vector<InputCommand> &pending_inputs(u32 peer_id) const;
    std::size_t field_count() const { return field_count_; }

    Status predict(u32 tick, const InputCommand &cmd, Snapshot &predicted_out) const;
    Status reconcile(const Snapshot &authoritative, const std::vector<InputCommand> &unacked_inputs,
                     Snapshot &corrected_out, u32 &mismatches) const;

private:
    Snapshot apply_inputs(const Snapshot &base, const std::vector<InputCommand> &cmds) const;

    std::size_t field_count_;
    u32 rejected_ = 0;
    Snapshot state_;
    std::vector<std::vector<InputCommand>> inputs_;
};

// 内置固定步长运动学模拟原语：字段 4 个 {x, y, vx, vy}，速度以 128 为零点，
// 输入 move_x/move_y 以 128 为中立；纯函数无状态，可直接接入 AuthHooks::step_simulation
struct KinematicParams {
    i32 accel = 40;
    i32 max_speed = 24;
    i32 damping_pct = 85;
    i32 min_pos = 0;
    i32 max_pos = 255;
};

struct KinematicSimulation {
    KinematicParams params;
    Snapshot step(u32 tick, const std::vector<InputCommand> &cmds, const Snapshot &base) const;
};

// ---------- 浏览器接入编解码原语（HTTP/1.1 + WebSocket RFC6455） ----------

struct HttpMessage {
    std::string method;
    std::string target;
    u32 status_code = 0;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<u8> body;

    const std::string *header(const char *name) const;
};

bool parse_http(const std::vector<u8> &raw, HttpMessage &out);
bool encode_http(const HttpMessage &msg, std::vector<u8> &out);

enum class WsOpcode : u8 { Continuation = 0, Text = 1, Binary = 2, Close = 8, Ping = 9, Pong = 10 };

struct WebSocketFrame {
    bool fin = true;
    WsOpcode opcode = WsOpcode::Binary;
    bool masked = false;
    std::array<u8, 4> mask_key{};
    std::vector<u8> payload;
};

constexpr std::size_t kWsMaxPayload = 65536;

bool encode_ws_frame(const WebSocketFrame &f, std::vector<u8> &out);
bool decode_ws_frame(const u8 *data, std::size_t len, WebSocketFrame &out,
                     std::size_t &consumed, bool require_mask = false);
std::string ws_accept_key(const char *client_key);
std::string ws_base64(const void *data, std::size_t len);
bool ws_handshake_request(const char *host, const char *path, const char *key, std::vector<u8> &out);
bool ws_handshake_response(const char *accept, std::vector<u8> &out);
// 服务端从 HTTP Upgrade 请求生成 101 Switching Protocols 响应（校验 Upgrade/Connection/Key/版本）
bool ws_server_handshake(const HttpMessage &request, std::vector<u8> &response_out);

// TCP 上的 WebSocket 端点：管理粘包缓冲、mask 校验、ping/pong 与 close
class WebSocketEndpoint {
public:
    explicit WebSocketEndpoint(TcpSocket sock);
    ~WebSocketEndpoint();
    WebSocketEndpoint(const WebSocketEndpoint &) = delete;
    WebSocketEndpoint &operator=(const WebSocketEndpoint &) = delete;
    WebSocketEndpoint(WebSocketEndpoint &&other) noexcept;
    WebSocketEndpoint &operator=(WebSocketEndpoint &&other) noexcept;

    Status accept_handshake(HttpMessage &request_out, f64 timeout_sec = 2.0);
    Status send_frame(const WebSocketFrame &f);
    Status recv_frame(WebSocketFrame &out, f64 timeout_sec = 2.0);
    bool is_open() const { return sock_.is_open() && !closed_; }
    void close();

private:
    TcpSocket sock_;
    std::vector<u8> rx_buffer_;
    bool closed_ = false;
};

}  // namespace octa::net
