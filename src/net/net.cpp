#include "net/net.h"

#include <algorithm>
#include <cstring>
#include <limits>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace octa::net {

const char *status_name(Status s)
{
    switch (s) {
        case Status::Ok: return "ok";
        case Status::InvalidArgument: return "invalid_argument";
        case Status::WouldBlock: return "would_block";
        case Status::Closed: return "closed";
        case Status::TooLarge: return "too_large";
        case Status::BadPacket: return "bad_packet";
        case Status::Timeout: return "timeout";
        case Status::SocketError: return "socket_error";
        case Status::Unsupported: return "unsupported";
    }
    return "unknown";
}

std::string NetAddr::str() const
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u:%u",
                  static_cast<unsigned>(ip[0]), static_cast<unsigned>(ip[1]),
                  static_cast<unsigned>(ip[2]), static_cast<unsigned>(ip[3]),
                  static_cast<unsigned>(port));
    return buf;
}

NetAddr NetAddr::loopback(u16 port)
{
    NetAddr a;
    a.ip = {127, 0, 0, 1};
    a.port = port;
    return a;
}

bool NetAddr::parse(const char *text, NetAddr &out)
{
    if (!text || !*text) return false;
    const char *colon = std::strrchr(text, ':');
    if (!colon || colon == text) return false;
    unsigned parts[4] = {};
    const char *p = text;
    for (int i = 0; i < 4; ++i) {
        if (p >= colon || *p < '0' || *p > '9') return false;
        unsigned v = 0;
        int digits = 0;
        while (p < colon && *p >= '0' && *p <= '9') {
            v = v * 10 + static_cast<unsigned>(*p - '0');
            if (v > 255) return false;
            ++p;
            ++digits;
            if (digits > 3) return false;
        }
        parts[i] = v;
        if (i < 3) {
            if (p >= colon || *p != '.') return false;
            ++p;
        }
    }
    if (p != colon) return false;
    const char *q = colon + 1;
    if (!*q) return false;
    unsigned port = 0;
    int digits = 0;
    while (*q) {
        if (*q < '0' || *q > '9') return false;
        port = port * 10 + static_cast<unsigned>(*q - '0');
        if (port > 65535u) return false;
        ++q;
        ++digits;
        if (digits > 5) return false;
    }
    if (digits == 0) return false;
    out.ip = {static_cast<u8>(parts[0]), static_cast<u8>(parts[1]),
              static_cast<u8>(parts[2]), static_cast<u8>(parts[3])};
    out.port = static_cast<u16>(port);
    return true;
}

// ---------- UdpSocket（平台实现） ----------

namespace {

#ifdef _WIN32
sockaddr_in to_sockaddr(const NetAddr &a)
{
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(a.port);
    u32 raw = (static_cast<u32>(a.ip[0]) << 24) | (static_cast<u32>(a.ip[1]) << 16) |
              (static_cast<u32>(a.ip[2]) << 8) | static_cast<u32>(a.ip[3]);
    sa.sin_addr.s_addr = htonl(raw);
    return sa;
}

NetAddr from_sockaddr(const sockaddr_in &sa)
{
    u32 raw = ntohl(sa.sin_addr.s_addr);
    NetAddr a;
    a.ip = {static_cast<u8>((raw >> 24) & 0xFF), static_cast<u8>((raw >> 16) & 0xFF),
            static_cast<u8>((raw >> 8) & 0xFF), static_cast<u8>(raw & 0xFF)};
    a.port = ntohs(sa.sin_port);
    return a;
}
#endif

void put_u16(std::vector<u8> &b, u16 v)
{
    b.push_back(static_cast<u8>(v & 0xFF));
    b.push_back(static_cast<u8>((v >> 8) & 0xFF));
}

void put_u32(std::vector<u8> &b, u32 v)
{
    b.push_back(static_cast<u8>(v & 0xFF));
    b.push_back(static_cast<u8>((v >> 8) & 0xFF));
    b.push_back(static_cast<u8>((v >> 16) & 0xFF));
    b.push_back(static_cast<u8>((v >> 24) & 0xFF));
}

u16 get_u16(const u8 *p)
{
    return static_cast<u16>(static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8));
}

u32 get_u32(const u8 *p)
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

bool assemble_fragment(FragmentAssembler &a, std::vector<u8> &msg, f64 now, f64 timeout)
{
    if (msg.size() < kFragmentHeaderSize) return false;
    u32 fid = get_u32(msg.data());
    u32 total = get_u32(msg.data() + 4);
    u16 idx = get_u16(msg.data() + 8);
    u16 count = get_u16(msg.data() + 10);
    u16 cap = get_u16(msg.data() + 12);
    if (count == 0 || count > kMaxFragments || idx >= count) return false;
    if (cap < 64 || cap > kMaxFragmentPayload) return false;
    if (total == 0 || total > kMaxMessageSize) return false;
    std::size_t expected = std::min(static_cast<std::size_t>(cap),
                                    static_cast<std::size_t>(total) - static_cast<std::size_t>(idx) * cap);
    if (msg.size() - kFragmentHeaderSize != expected) return false;
    if (!a.active || a.frag_id != fid || now - a.last_recv > timeout) {
        a.active = true;
        a.frag_id = fid;
        a.total_len = total;
        a.cap = cap;
        a.count = count;
        a.received = 0;
        a.last_recv = now;
        a.data.assign(static_cast<std::size_t>(count) * cap, 0);
        a.got.fill(0);
    }
    if (a.total_len != total || a.count != count || a.cap != cap) return false;
    a.last_recv = now;
    if (a.got[idx]) return false;
    a.got[idx] = 1;
    ++a.received;
    std::memcpy(a.data.data() + static_cast<std::size_t>(idx) * cap,
                msg.data() + kFragmentHeaderSize, expected);
    if (a.received < a.count) return false;
    msg.clear();
    msg.reserve(total);
    for (u16 i = 0; i < count; ++i) {
        std::size_t off = static_cast<std::size_t>(i) * cap;
        std::size_t chunk = std::min(static_cast<std::size_t>(cap), static_cast<std::size_t>(total) - off);
        msg.insert(msg.end(), a.data.begin() + off, a.data.begin() + off + chunk);
    }
    a.active = false;
    a.data.clear();
    return true;
}

bool valid_kind(u8 v)
{
    return v <= static_cast<u8>(PacketKind::Fragment);
}

bool valid_channel(u8 v)
{
    return v <= static_cast<u8>(Channel::ReliableUnordered);
}

}  // namespace

UdpSocket::~UdpSocket()
{
    close();
}

UdpSocket::UdpSocket(UdpSocket &&other) noexcept
    : impl_(other.impl_), port_(other.port_)
{
    other.impl_ = 0;
    other.port_ = 0;
}

UdpSocket &UdpSocket::operator=(UdpSocket &&other) noexcept
{
    if (this != &other) {
        close();
        impl_ = other.impl_;
        port_ = other.port_;
        other.impl_ = 0;
        other.port_ = 0;
    }
    return *this;
}

Status UdpSocket::open(u16 port, bool nonblocking)
{
    close();
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return Status::SocketError;
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        WSACleanup();
        return Status::SocketError;
    }
    if (nonblocking) {
        u_long mode = 1;
        if (ioctlsocket(s, FIONBIO, &mode) != 0) {
            closesocket(s);
            WSACleanup();
            return Status::SocketError;
        }
    }
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons(port);
    if (::bind(s, reinterpret_cast<const sockaddr *>(&sa), sizeof(sa)) != 0) {
        closesocket(s);
        WSACleanup();
        return Status::SocketError;
    }
    sockaddr_in bound{};
    int bound_len = sizeof(bound);
    if (getsockname(s, reinterpret_cast<sockaddr *>(&bound), &bound_len) == 0) {
        port_ = ntohs(bound.sin_port);
    }
    impl_ = static_cast<std::uintptr_t>(s);
    return Status::Ok;
#else
    (void)port;
    (void)nonblocking;
    return Status::Unsupported;
#endif
}

void UdpSocket::close()
{
    if (impl_ == 0) return;
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(impl_));
    WSACleanup();
#endif
    impl_ = 0;
    port_ = 0;
}

Status UdpSocket::send_to(const NetAddr &dst, const void *data, std::size_t len)
{
    if (impl_ == 0) return Status::Closed;
    if (!data || len == 0 || len > kMaxPacketSize) return Status::InvalidArgument;
#ifdef _WIN32
    sockaddr_in sa = to_sockaddr(dst);
    int n = ::sendto(static_cast<SOCKET>(impl_), static_cast<const char *>(data),
                     static_cast<int>(len), 0, reinterpret_cast<const sockaddr *>(&sa), sizeof(sa));
    if (n < 0) {
        int err = WSAGetLastError();
        return err == WSAEWOULDBLOCK ? Status::WouldBlock : Status::SocketError;
    }
    return static_cast<std::size_t>(n) == len ? Status::Ok : Status::SocketError;
#else
    (void)dst; (void)data; (void)len;
    return Status::Unsupported;
#endif
}

Status UdpSocket::recv_from(void *buf, std::size_t cap, NetAddr &src, std::size_t &received)
{
    received = 0;
    if (impl_ == 0) return Status::Closed;
    if (!buf || cap == 0) return Status::InvalidArgument;
#ifdef _WIN32
    sockaddr_in sa{};
    int sa_len = sizeof(sa);
    int n = ::recvfrom(static_cast<SOCKET>(impl_), static_cast<char *>(buf),
                       static_cast<int>(cap), 0, reinterpret_cast<sockaddr *>(&sa), &sa_len);
    if (n < 0) {
        int err = WSAGetLastError();
        return err == WSAEWOULDBLOCK ? Status::WouldBlock : Status::SocketError;
    }
    src = from_sockaddr(sa);
    received = static_cast<std::size_t>(n);
    return Status::Ok;
#else
    (void)buf; (void)cap; (void)src;
    return Status::Unsupported;
#endif
}

// ---------- TcpSocket / TcpListener（Win32/Winsock2 实现） ----------

TcpSocket::~TcpSocket()
{
    close();
}

TcpSocket::TcpSocket(TcpSocket &&other) noexcept
    : impl_(other.impl_), port_(other.port_), peer_(other.peer_), nonblocking_(other.nonblocking_)
{
    other.impl_ = 0;
    other.port_ = 0;
}

TcpSocket &TcpSocket::operator=(TcpSocket &&other) noexcept
{
    if (this != &other) {
        close();
        impl_ = other.impl_;
        port_ = other.port_;
        peer_ = other.peer_;
        nonblocking_ = other.nonblocking_;
        other.impl_ = 0;
        other.port_ = 0;
    }
    return *this;
}

Status TcpSocket::open(bool nonblocking)
{
    close();
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return Status::SocketError;
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        WSACleanup();
        return Status::SocketError;
    }
    if (nonblocking) {
        u_long mode = 1;
        if (ioctlsocket(s, FIONBIO, &mode) != 0) {
            closesocket(s);
            WSACleanup();
            return Status::SocketError;
        }
    }
    impl_ = static_cast<std::uintptr_t>(s);
    nonblocking_ = nonblocking;
    return Status::Ok;
#else
    (void)nonblocking;
    return Status::Unsupported;
#endif
}

Status TcpSocket::connect(const NetAddr &remote)
{
    if (impl_ == 0) return Status::Closed;
#ifdef _WIN32
    sockaddr_in sa = to_sockaddr(remote);
    if (::connect(static_cast<SOCKET>(impl_), reinterpret_cast<const sockaddr *>(&sa), sizeof(sa)) != 0) {
        int err = WSAGetLastError();
        if (nonblocking_ && err == WSAEWOULDBLOCK) return Status::WouldBlock;
        return Status::SocketError;
    }
    peer_ = remote;
    sockaddr_in bound{};
    int len = sizeof(bound);
    if (getsockname(static_cast<SOCKET>(impl_), reinterpret_cast<sockaddr *>(&bound), &len) == 0)
        port_ = ntohs(bound.sin_port);
    return Status::Ok;
#else
    (void)remote;
    return Status::Unsupported;
#endif
}

Status TcpSocket::wait_connect(f64 timeout_sec)
{
    if (impl_ == 0) return Status::Closed;
#ifdef _WIN32
    SOCKET s = static_cast<SOCKET>(impl_);
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(s, &wfds);
    timeval tv{static_cast<long>(timeout_sec),
               static_cast<long>((timeout_sec - static_cast<f64>(static_cast<long>(timeout_sec))) * 1e6)};
    if (::select(0, nullptr, &wfds, nullptr, &tv) <= 0) return Status::Timeout;
    int err = 0;
    int len = sizeof(err);
    if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&err), &len) != 0 || err != 0)
        return Status::SocketError;
    sockaddr_in bound{}, peer_sa{};
    int blen = sizeof(bound), plen = sizeof(peer_sa);
    if (getsockname(s, reinterpret_cast<sockaddr *>(&bound), &blen) == 0)
        port_ = ntohs(bound.sin_port);
    if (getpeername(s, reinterpret_cast<sockaddr *>(&peer_sa), &plen) == 0)
        peer_ = from_sockaddr(peer_sa);
    return Status::Ok;
#else
    (void)timeout_sec;
    return Status::Unsupported;
#endif
}

Status TcpSocket::send(const void *data, std::size_t len, std::size_t &sent)
{
    sent = 0;
    if (impl_ == 0) return Status::Closed;
    if (!data || len == 0) return Status::InvalidArgument;
#ifdef _WIN32
    int n = ::send(static_cast<SOCKET>(impl_), static_cast<const char *>(data),
                   static_cast<int>(len), 0);
    if (n < 0) {
        int err = WSAGetLastError();
        return err == WSAEWOULDBLOCK ? Status::WouldBlock : Status::SocketError;
    }
    sent = static_cast<std::size_t>(n);
    return n == 0 ? Status::Closed : Status::Ok;
#else
    (void)data; (void)len;
    return Status::Unsupported;
#endif
}

Status TcpSocket::recv(void *buf, std::size_t cap, std::size_t &received)
{
    received = 0;
    if (impl_ == 0) return Status::Closed;
    if (!buf || cap == 0) return Status::InvalidArgument;
#ifdef _WIN32
    int n = ::recv(static_cast<SOCKET>(impl_), static_cast<char *>(buf),
                   static_cast<int>(cap), 0);
    if (n < 0) {
        int err = WSAGetLastError();
        return err == WSAEWOULDBLOCK ? Status::WouldBlock : Status::SocketError;
    }
    received = static_cast<std::size_t>(n);
    return n == 0 ? Status::Closed : Status::Ok;
#else
    (void)buf; (void)cap;
    return Status::Unsupported;
#endif
}

Status TcpSocket::wait_readable(f64 timeout_sec) const
{
    if (impl_ == 0) return Status::Closed;
#ifdef _WIN32
    SOCKET s = static_cast<SOCKET>(impl_);
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(s, &rfds);
    timeval tv{static_cast<long>(timeout_sec),
               static_cast<long>((timeout_sec - static_cast<f64>(static_cast<long>(timeout_sec))) * 1e6)};
    int r = ::select(0, &rfds, nullptr, nullptr, &tv);
    return r > 0 ? Status::Ok : (r == 0 ? Status::Timeout : Status::SocketError);
#else
    (void)timeout_sec;
    return Status::Unsupported;
#endif
}

void TcpSocket::close()
{
    if (impl_ == 0) return;
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(impl_));
    WSACleanup();
#endif
    impl_ = 0;
    port_ = 0;
    peer_ = NetAddr{};
}

TcpListener::~TcpListener()
{
    close();
}

TcpListener::TcpListener(TcpListener &&other) noexcept
    : impl_(other.impl_), port_(other.port_)
{
    other.impl_ = 0;
    other.port_ = 0;
}

TcpListener &TcpListener::operator=(TcpListener &&other) noexcept
{
    if (this != &other) {
        close();
        impl_ = other.impl_;
        port_ = other.port_;
        other.impl_ = 0;
        other.port_ = 0;
    }
    return *this;
}

Status TcpListener::open(u16 port, bool nonblocking)
{
    close();
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return Status::SocketError;
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        WSACleanup();
        return Status::SocketError;
    }
    if (nonblocking) {
        u_long mode = 1;
        if (ioctlsocket(s, FIONBIO, &mode) != 0) {
            closesocket(s);
            WSACleanup();
            return Status::SocketError;
        }
    }
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons(port);
    if (::bind(s, reinterpret_cast<const sockaddr *>(&sa), sizeof(sa)) != 0 ||
        ::listen(s, SOMAXCONN) != 0) {
        closesocket(s);
        WSACleanup();
        return Status::SocketError;
    }
    sockaddr_in bound{};
    int blen = sizeof(bound);
    if (getsockname(s, reinterpret_cast<sockaddr *>(&bound), &blen) == 0)
        port_ = ntohs(bound.sin_port);
    impl_ = static_cast<std::uintptr_t>(s);
    return Status::Ok;
#else
    (void)port; (void)nonblocking;
    return Status::Unsupported;
#endif
}

Status TcpListener::accept(TcpSocket &out, NetAddr *client_addr)
{
    if (impl_ == 0) return Status::Closed;
#ifdef _WIN32
    sockaddr_in sa{};
    int sa_len = sizeof(sa);
    SOCKET s = ::accept(static_cast<SOCKET>(impl_), reinterpret_cast<sockaddr *>(&sa), &sa_len);
    if (s == INVALID_SOCKET) {
        int err = WSAGetLastError();
        return err == WSAEWOULDBLOCK ? Status::WouldBlock : Status::SocketError;
    }
    out.close();
    out.impl_ = static_cast<std::uintptr_t>(s);
    out.nonblocking_ = true;
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
    out.peer_ = from_sockaddr(sa);
    out.port_ = ntohs(sa.sin_port);
    if (client_addr) *client_addr = out.peer_;
    return Status::Ok;
#else
    (void)out; (void)client_addr;
    return Status::Unsupported;
#endif
}

void TcpListener::close()
{
    if (impl_ == 0) return;
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(impl_));
    WSACleanup();
#endif
    impl_ = 0;
    port_ = 0;
}

// ---------- 数据包线格式 ----------

bool encode_packet(const Packet &p, std::vector<u8> &out)
{
    if (p.payload.size() > kMaxPayload) return false;
    out.clear();
    out.reserve(kHeaderSize + p.payload.size());
    put_u32(out, kProtocolMagic);
    out.push_back(kProtocolVersion);
    out.push_back(static_cast<u8>(p.kind));
    out.push_back(static_cast<u8>(p.channel));
    put_u32(out, p.seq);
    put_u32(out, p.ack);
    put_u32(out, p.ack_bits);
    out.insert(out.end(), p.payload.begin(), p.payload.end());
    return true;
}

bool decode_packet(const u8 *data, std::size_t len, Packet &out)
{
    if (!data || len < kHeaderSize || len - kHeaderSize > kMaxPayload) return false;
    if (get_u32(data) != kProtocolMagic) return false;
    if (data[4] != kProtocolVersion) return false;
    if (!valid_kind(data[5]) || !valid_channel(data[6])) return false;
    out.kind = static_cast<PacketKind>(data[5]);
    out.channel = static_cast<Channel>(data[6]);
    out.seq = get_u32(data + 7);
    out.ack = get_u32(data + 11);
    out.ack_bits = get_u32(data + 15);
    out.payload.assign(data + kHeaderSize, data + len);
    return true;
}

// ---------- ReliableChannel ----------

ReliableChannel::ReliableChannel(Channel mode) : mode_(mode)
{
    pending_valid_.fill(false);
    recv_valid_.fill(false);
    recv_seq_.fill(0);
}

u32 ReliableChannel::ack() const
{
    return has_recv_ ? highest_recv_ : 0;
}

u32 ReliableChannel::ack_bits() const
{
    if (!has_recv_) return 0;
    u32 bits = 0;
    for (u32 i = 0; i < kAckBits; ++i) {
        if (highest_recv_ < i) break;
        u32 s = highest_recv_ - i;
        bool got = s < next_recv_;
        if (!got) {
            u32 slot = s % kReliableWindow;
            got = recv_valid_[slot] && recv_seq_[slot] == s;
        }
        if (got) bits |= (1u << i);
    }
    return bits;
}

Status ReliableChannel::register_wire(u32 seq, f64 now, const std::vector<u8> &wire)
{
    u32 slot = seq % kReliableWindow;
    if (pending_valid_[slot] && pending_[slot].seq != seq) return Status::TooLarge;
    PendingPacket &p = pending_[slot];
    p.seq = seq;
    p.sent_time = now;
    p.retries = 0;
    p.wire = wire;
    pending_valid_[slot] = true;
    return Status::Ok;
}

void ReliableChannel::shift_sent_time(f64 delta)
{
    for (u32 slot = 0; slot < kReliableWindow; ++slot) {
        if (pending_valid_[slot]) pending_[slot].sent_time += delta;
    }
}

Status ReliableChannel::send(const std::vector<u8> &payload, f64 now,
                             u32 &seq_out, std::vector<u8> &wire_out, PacketKind kind)
{
    if (payload.size() > kMaxPayload) return Status::TooLarge;
    u32 seq = next_send_;
    u32 slot = seq % kReliableWindow;
    if (pending_valid_[slot]) return Status::TooLarge;

    Packet p;
    p.kind = kind;
    p.channel = mode_;
    p.seq = seq;
    p.ack = ack();
    p.ack_bits = ack_bits();
    p.payload = payload;
    if (!encode_packet(p, wire_out)) return Status::TooLarge;

    Status st = register_wire(seq, now, wire_out);
    if (st != Status::Ok) return st;
    seq_out = seq;
    ++next_send_;
    return Status::Ok;
}

void ReliableChannel::on_ack(u32 ack, u32 ack_bits, f64 now, u32 &retransmits, u32 &lost)
{
    (void)now;
    (void)retransmits;
    for (u32 slot = 0; slot < kReliableWindow; ++slot) {
        if (!pending_valid_[slot]) continue;
        PendingPacket &p = pending_[slot];
        bool confirmed = false;
        if (p.seq == ack) {
            confirmed = true;
        } else if (p.seq < ack) {
            u32 dist = ack - p.seq;
            if (dist > kAckBits) {
                confirmed = true;
                ++lost;
            } else if ((ack_bits & (1u << dist)) != 0) {
                confirmed = true;
            }
        }
        if (confirmed) {
            p.wire.clear();
            p.sent_time = 0.0;
            p.retries = 0;
            pending_valid_[slot] = false;
        }
    }
}

bool ReliableChannel::on_data(u32 seq, Channel channel, const std::vector<u8> &payload,
                              std::vector<std::vector<u8>> &deliver)
{
    if (seq >= next_recv_ + kAckBits || seq < next_recv_) return false;
    u32 slot = seq % kReliableWindow;
    if (recv_valid_[slot] && recv_seq_[slot] == seq) return false;

    recv_valid_[slot] = true;
    recv_seq_[slot] = seq;
    recv_buf_[slot] = payload;
    if (!has_recv_ || seq > highest_recv_) {
        highest_recv_ = seq;
        has_recv_ = true;
    }
    while (next_recv_ <= highest_recv_) {
        u32 s = next_recv_ % kReliableWindow;
        if (!recv_valid_[s] || recv_seq_[s] != next_recv_) break;
        ++next_recv_;
    }

    deliver.clear();
    if (channel == Channel::ReliableUnordered) {
        deliver.push_back(payload);
        return true;
    }
    while (expected_deliver_ < next_recv_) {
        u32 s = expected_deliver_ % kReliableWindow;
        if (!recv_valid_[s] || recv_seq_[s] != expected_deliver_) break;
        deliver.push_back(recv_buf_[s]);
        recv_buf_[s].clear();
        recv_valid_[s] = false;
        ++expected_deliver_;
    }
    return true;
}

bool ReliableChannel::has_retransmit(f64 now, f64 interval,
                                     std::vector<u8> &wire_out, f64 &sent_time)
{
    for (u32 slot = 0; slot < kReliableWindow; ++slot) {
        if (!pending_valid_[slot]) continue;
        PendingPacket &p = pending_[slot];
        if (p.retries >= 8) continue;
        if (now - p.sent_time < interval) continue;
        p.sent_time = now;
        ++p.retries;
        wire_out = p.wire;
        sent_time = now;
        return true;
    }
    return false;
}

// ---------- NetHost ----------

NetHost::NetHost(HostMode mode, const NetConfig &cfg)
    : mode_(mode), cfg_(cfg)
{
    cfg_.max_peers = std::min(std::max(cfg_.max_peers, 1u), kMaxPeers);
    cfg_.mtu = std::min(std::max(cfg_.mtu, static_cast<u32>(kFragmentHeaderSize + 64)),
                        static_cast<u32>(kMaxPayload));
}

NetHost::~NetHost()
{
    stop();
}

Status NetHost::start(u16 port, const NetAddr *remote)
{
    stop();
    Status st = sock_.open(port, true);
    if (st != Status::Ok) return st;
    if (mode_ == HostMode::Client) {
        if (!remote) {
            sock_.close();
            return Status::InvalidArgument;
        }
        remote_ = *remote;
    }
    running_ = true;
    next_peer_id_ = 1;
    last_ping_ = 0.0;
    connect_start_ = -1.0;
    has_now_ = false;
    peers_.clear();
    return Status::Ok;
}

void NetHost::stop()
{
    running_ = false;
    sock_.close();
    peers_.clear();
    connect_start_ = -1.0;
    has_now_ = false;
}

Status NetHost::connect(const NetAddr &remote)
{
    if (!running_ || mode_ != HostMode::Client) return Status::InvalidArgument;
    remote_ = remote;
    peers_.clear();
    if (alloc_peer(remote, 0.0) == 0) return Status::TooLarge;
    connect_start_ = -1.0;
    Packet p;
    p.kind = PacketKind::Connect;
    return send_raw(remote, p);
}

Status NetHost::disconnect(u32 peer_id)
{
    for (const auto &peer : peers_) {
        if (peer.id == peer_id) {
            Packet p;
            p.kind = PacketKind::Disconnect;
            send_raw(peer.addr, p);
            break;
        }
    }
    return Status::Ok;
}

u32 NetHost::find_peer(const NetAddr &addr) const
{
    for (const auto &p : peers_) {
        if (p.addr == addr) return p.id;
    }
    return 0;
}

u32 NetHost::alloc_peer(const NetAddr &addr, f64 now)
{
    for (auto &p : peers_) {
        if (p.addr == addr) return p.id;
    }
    if (peers_.size() >= cfg_.max_peers) return 0;
    Peer peer;
    peer.id = next_peer_id_++;
    peer.addr = addr;
    peer.connected = (mode_ == HostMode::Server);
    peer.last_recv = now;
    peer.reliable = ReliableChannel(Channel::ReliableOrdered);
    peers_.push_back(std::move(peer));
    return peers_.back().id;
}

Status NetHost::send_wire(u32 peer_id, const NetAddr &addr, const std::vector<u8> &wire)
{
    std::vector<u8> out = wire;
    if (hooks.seal_packet && !hooks.seal_packet(peer_id, out)) return Status::BadPacket;
    return sock_.send_to(addr, out.data(), out.size());
}

Status NetHost::send_raw(const NetAddr &addr, const Packet &p)
{
    std::vector<u8> wire;
    if (!encode_packet(p, wire)) return Status::TooLarge;
    return send_wire(find_peer(addr), addr, wire);
}

Status NetHost::send(u32 peer_id, const void *data, std::size_t len, Channel channel)
{
    if (!running_) return Status::Closed;
    if (!data || len == 0) return Status::InvalidArgument;
    if (len > kMaxMessageSize) return Status::TooLarge;
    Peer *target = nullptr;
    for (auto &p : peers_) {
        if (p.id == peer_id) { target = &p; break; }
    }
    if (!target || !target->connected) return Status::Closed;
    const std::vector<u8> payload(static_cast<const u8 *>(data),
                                  static_cast<const u8 *>(data) + len);
    if (channel == Channel::Unreliable) {
        if (len > cfg_.mtu) return Status::InvalidArgument;
        Packet p;
        p.kind = PacketKind::Data;
        p.channel = Channel::Unreliable;
        p.ack = target->reliable.ack();
        p.ack_bits = target->reliable.ack_bits();
        p.payload = payload;
        Status st = send_raw(target->addr, p);
        if (st == Status::Ok) ++target->stats.sent;
        return st;
    }
    if (len > cfg_.mtu) {
        const std::size_t cap = cfg_.mtu - kFragmentHeaderSize;
        const u16 count = static_cast<u16>((len + cap - 1) / cap);
        if (count > kMaxFragments) return Status::TooLarge;
        u32 fid = next_frag_id_++;
        for (u16 i = 0; i < count; ++i) {
            std::size_t off = static_cast<std::size_t>(i) * cap;
            std::size_t chunk = std::min(cap, len - off);
            std::vector<u8> frag;
            frag.reserve(kFragmentHeaderSize + chunk);
            put_u32(frag, fid);
            put_u32(frag, static_cast<u32>(len));
            put_u16(frag, i);
            put_u16(frag, count);
            put_u16(frag, static_cast<u16>(cap));
            frag.insert(frag.end(), payload.begin() + off, payload.begin() + off + chunk);
            u32 seq = 0;
            std::vector<u8> wire;
            Status st = target->reliable.send(frag, now_, seq, wire, PacketKind::Fragment);
            if (st != Status::Ok) return st;
            st = send_wire(target->id, target->addr, wire);
            if (st != Status::Ok) return st;
            ++target->stats.sent;
        }
        return Status::Ok;
    }
    u32 seq = 0;
    std::vector<u8> wire;
    Status st = target->reliable.send(payload, now_, seq, wire);
    if (st != Status::Ok) return st;
    st = send_wire(target->id, target->addr, wire);
    if (st == Status::Ok) ++target->stats.sent;
    return st;
}

Status NetHost::probe_mtu(u32 peer_id, u32 size)
{
    if (!running_) return Status::Closed;
    if (size < 64 || size > kMaxPayload) return Status::InvalidArgument;
    Peer *target = nullptr;
    for (auto &p : peers_) {
        if (p.id == peer_id) { target = &p; break; }
    }
    if (!target || !target->connected) return Status::Closed;
    Packet ping;
    ping.kind = PacketKind::Ping;
    ping.payload.resize(size, 0);
    std::memcpy(ping.payload.data(), &now_, sizeof(f64));
    for (int i = 0; i < 4; ++i)
        ping.payload[sizeof(f64) + static_cast<std::size_t>(i)] =
            static_cast<u8>((size >> (8 * i)) & 0xFFu);
    std::vector<u8> wire;
    if (!encode_packet(ping, wire)) return Status::TooLarge;
    Status st = send_wire(target->id, target->addr, wire);
    if (st == Status::Ok) ++target->stats.sent;
    return st;
}

void NetHost::drop_peer(u32 id, NetEvent::Type type, std::vector<NetEvent> &events)
{
    for (auto it = peers_.begin(); it != peers_.end(); ++it) {
        if (it->id != id) continue;
        NetEvent ev;
        ev.type = type;
        ev.peer_id = id;
        ev.addr = it->addr;
        events.push_back(ev);
        if (hooks.on_disconnect) hooks.on_disconnect(id, it->addr);
        peers_.erase(it);
        return;
    }
}

void NetHost::handle_packet(const NetAddr &src, const Packet &p,
                            f64 now, std::vector<NetEvent> &events)
{
    if (p.kind == PacketKind::Connect) {
        if (mode_ != HostMode::Server) return;
        if (hooks.validate_connect && !hooks.validate_connect(0, src)) return;
        u32 id = alloc_peer(src, now);
        if (id == 0) return;
        Packet accept;
        accept.kind = PacketKind::Accept;
        send_raw(src, accept);
        for (auto &peer : peers_) {
            if (peer.id != id) continue;
            peer.connected = true;
            peer.last_recv = now;
            events.push_back({NetEvent::Type::Connect, id, src, {}});
            if (hooks.on_connect) hooks.on_connect(id, src);
            return;
        }
        return;
    }

    u32 id = find_peer(src);
    if (id == 0) {
        if (mode_ == HostMode::Client && p.kind == PacketKind::Accept && src == remote_) {
            id = alloc_peer(src, now);
            if (id == 0) return;
        } else {
            return;
        }
    }
    Peer *peer = nullptr;
    for (auto &candidate : peers_) {
        if (candidate.id == id) { peer = &candidate; break; }
    }
    if (!peer) return;
    peer->last_recv = now;

    if (p.kind == PacketKind::Accept) {
        if (!peer->connected) {
            peer->connected = true;
            events.push_back({NetEvent::Type::Connect, id, src, {}});
            if (hooks.on_connect) hooks.on_connect(id, src);
        }
        return;
    }
    if (p.kind == PacketKind::Disconnect) {
        Packet bye;
        bye.kind = PacketKind::Disconnect;
        send_raw(src, bye);
        drop_peer(id, NetEvent::Type::Disconnect, events);
        return;
    }
    if (p.kind == PacketKind::Ping) {
        Packet pong;
        pong.kind = PacketKind::Pong;
        pong.payload = p.payload;
        send_raw(src, pong);
        return;
    }
    if (p.kind == PacketKind::Pong) {
        if (p.payload.size() >= sizeof(f64)) {
            f64 sent = 0.0;
            std::memcpy(&sent, p.payload.data(), sizeof(f64));
            if (sent > 0.0 && now >= sent) {
                peer->rtt = std::min(now - sent, 60.0);
                peer->stats.rtt_ms = static_cast<u32>(peer->rtt * 1000.0);
            }
        }
        if (p.payload.size() >= sizeof(f64) + 4) {
            u32 probe = get_u32(p.payload.data() + sizeof(f64));
            if (probe >= 64 && probe == p.payload.size())
                peer->stats.mtu = std::max(peer->stats.mtu, probe);
        }
        return;
    }
    if (p.kind != PacketKind::Data && p.kind != PacketKind::Fragment) return;
    if (!peer->connected) return;

    std::vector<std::vector<u8>> deliver;
    if (p.channel == Channel::Unreliable) {
        if (p.kind == PacketKind::Fragment || p.payload.empty()) return;
        deliver.push_back(p.payload);
    } else {
        peer->reliable.on_ack(p.ack, p.ack_bits, now, peer->stats.retransmits, peer->stats.lost);
        peer->reliable.on_data(p.seq, p.channel, p.payload, deliver);
        Packet ack_only;
        ack_only.kind = PacketKind::Data;
        ack_only.channel = Channel::Unreliable;
        ack_only.ack = peer->reliable.ack();
        ack_only.ack_bits = peer->reliable.ack_bits();
        send_raw(src, ack_only);
    }
    for (auto &msg : deliver) {
        ++peer->stats.received;
        if (p.kind == PacketKind::Fragment) {
            if (!assemble_fragment(peer->assembly, msg, now, cfg_.timeout)) continue;
        }
        if (hooks.on_packet && !hooks.on_packet(id, msg.data(), msg.size())) return;
        events.push_back({NetEvent::Type::Receive, id, src, std::move(msg)});
    }
}

void NetHost::tick(f64 now, std::vector<NetEvent> &events)
{
    if (!running_) return;
    if (!has_now_) {
        has_now_ = true;
        now_ = now;
        for (auto &peer : peers_) peer.reliable.shift_sent_time(now);
    } else {
        now_ = now;
    }

    alignas(4) u8 buf[kMaxPacketSize];
    for (;;) {
        NetAddr src;
        std::size_t got = 0;
        Status st = sock_.recv_from(buf, sizeof(buf), src, got);
        if (st == Status::WouldBlock) break;
        if (st != Status::Ok) break;
        std::vector<u8> wire(buf, buf + got);
        u32 pid = find_peer(src);
        if (hooks.open_packet && !hooks.open_packet(pid, wire)) continue;
        Packet p;
        if (decode_packet(wire.data(), wire.size(), p)) handle_packet(src, p, now, events);
    }

    std::vector<u32> timed_out;
    for (auto &peer : peers_) {
        if (peer.connected) {
            std::vector<u8> wire;
            f64 sent = 0.0;
            while (peer.reliable.has_retransmit(now, cfg_.retry_interval, wire, sent)) {
                if (send_wire(peer.id, peer.addr, wire) == Status::Ok) {
                    ++peer.stats.sent;
                    ++peer.stats.retransmits;
                }
            }
        }
        if (peer.assembly.active && now - peer.assembly.last_recv > cfg_.timeout) {
            peer.assembly.active = false;
            peer.assembly.data.clear();
        }
        if (peer.last_recv > 0.0 && now - peer.last_recv > cfg_.timeout && peer.connected) {
            timed_out.push_back(peer.id);
        }
    }
    for (u32 id : timed_out) drop_peer(id, NetEvent::Type::Timeout, events);

    if (cfg_.ping_interval > 0.0 && now - last_ping_ >= cfg_.ping_interval) {
        last_ping_ = now;
        for (auto &peer : peers_) {
            if (!peer.connected) continue;
            Packet ping;
            ping.kind = PacketKind::Ping;
            u8 ts[sizeof(f64)];
            std::memcpy(ts, &now, sizeof(f64));
            ping.payload.assign(ts, ts + sizeof(f64));
            std::vector<u8> wire;
            if (encode_packet(ping, wire) && send_wire(peer.id, peer.addr, wire) == Status::Ok) {
                ++peer.stats.sent;
            }
        }
    }

    if (mode_ == HostMode::Client) {
        bool any_connected = false;
        for (const auto &peer : peers_) if (peer.connected) any_connected = true;
        if (!any_connected) {
            if (connect_start_ < 0.0) connect_start_ = now;
            if (now - connect_start_ > static_cast<f64>(cfg_.connect_timeout_ms) / 1000.0) {
                events.push_back({NetEvent::Type::Timeout, 0, remote_, {}});
                connect_start_ = now;
                Packet p;
                p.kind = PacketKind::Connect;
                send_raw(remote_, p);
            }
        } else {
            connect_start_ = -1.0;
        }
    }
}

const Peer *NetHost::peer(u32 peer_id) const
{
    for (const auto &p : peers_) if (p.id == peer_id) return &p;
    return nullptr;
}

u32 NetHost::peer_count() const
{
    return static_cast<u32>(peers_.size());
}

void NetHost::each_peer(const std::function<void(const Peer &)> &fn) const
{
    if (!fn) return;
    for (const auto &p : peers_) fn(p);
}

}  // namespace octa::net
