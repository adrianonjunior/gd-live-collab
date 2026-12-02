#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "net.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <utility>

using namespace lc;

namespace {
constexpr size_t kMaxOutBuffer = 128 * 1024 * 1024; // peer far too slow -> drop it instead of exhausting RAM
constexpr SOCKET kInvalid = INVALID_SOCKET;

struct WinsockInit {
    WinsockInit() { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); }
} g_winsock;

void tune(SOCKET s) {
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    BOOL nodelay = TRUE; // no Nagle: every edit goes out immediately
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char const*>(&nodelay), sizeof nodelay);
}

std::string wsaError(char const* what) {
    return std::string(what) + " (error " + std::to_string(WSAGetLastError()) + ")";
}

int64_t steadyMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// test mode: artificial lag (0 = off, the normal path)
std::atomic<int> g_testLag{0}, g_testJitter{0};
}

void Net::setTestConditions(int lagMs, int jitterMs) {
    g_testLag = std::max(0, lagMs);
    g_testJitter = std::max(0, jitterMs);
}

// moves the delayed frames that are due into the send buffers (keeps their order); caller holds the mutex
void Net::releaseDelayed(int64_t now, int64_t& nextDue) {
    for (auto& [id, p] : m_peers) {
        size_t n = 0;
        while (n < p.delayed.size() && p.delayed[n].first <= now) p.out += p.delayed[n++].second;
        p.delayed.erase(p.delayed.begin(), p.delayed.begin() + n);
        if (!p.delayed.empty()) nextDue = std::min(nextDue, p.delayed.front().first);
    }
}

void Net::openWake() {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof addr;
    bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
    getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    m_wake = s;
    m_wakeAddr.assign(reinterpret_cast<char const*>(&addr), sizeof addr);
}

void Net::wake() {
    if (m_wake == kInvalid) return;
    char b = 0;
    sendto(static_cast<SOCKET>(m_wake), &b, 1, 0, reinterpret_cast<sockaddr const*>(m_wakeAddr.data()),
           static_cast<int>(m_wakeAddr.size()));
}

bool Net::startHost(uint16_t port, std::string& err) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kInvalid) { err = wsaError("socket"); return false; }
    BOOL excl = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<char const*>(&excl), sizeof excl);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == SOCKET_ERROR) {
        err = WSAGetLastError() == WSAEADDRINUSE ? "Port " + std::to_string(port) + " is already in use" : wsaError("bind");
        closesocket(s);
        return false;
    }
    if (listen(s, 8) == SOCKET_ERROR) { err = wsaError("listen"); closesocket(s); return false; }
    tune(s);
    m_listen = s;
    openWake();
    m_thread = std::thread(&Net::run, this);
    return true;
}

void Net::startClient(std::string host, uint16_t port) {
    m_isClient = true;
    m_host = std::move(host);
    m_port = port;
    openWake();
    m_thread = std::thread(&Net::run, this);
}

void Net::runClientConnect() {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(m_host.c_str(), std::to_string(m_port).c_str(), &hints, &res) != 0 || !res) {
        push({NetEvent::Closed, kHostPeer, 0, "Invalid address: " + m_host});
        return;
    }
    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    tune(s);
    connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
    freeaddrinfo(res);

    // wait up to 6s in 100ms slices (stop() never gets stuck waiting)
    fd_set w, e;
    int ready = 0;
    for (int i = 0; i < 60 && !m_stop && ready == 0; ++i) {
        FD_ZERO(&w); FD_ZERO(&e); FD_SET(s, &w); FD_SET(s, &e);
        timeval tv{0, 100000};
        ready = select(0, nullptr, &w, &e, &tv);
    }
    int soErr = 0, len = sizeof soErr;
    if (ready <= 0 || FD_ISSET(s, &e) ||
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &len) != 0 || soErr != 0) {
        closesocket(s);
        push({NetEvent::Closed, kHostPeer, 0,
              "Could not connect to " + m_host + ":" + std::to_string(m_port) +
              ".\nCheck the IP (Radmin/Tailscale), the port, and that the host is hosting."});
        return;
    }
    {
        std::lock_guard lock(m_mutex);
        m_peers[kHostPeer] = Peer{static_cast<uintptr_t>(s)};
    }
    push({NetEvent::Connected, kHostPeer});
}

void Net::run() {
    if (m_isClient) {
        runClientConnect();
    }
    std::vector<char> buf(256 * 1024);

    while (!m_stop) {
        if (m_frozen) { // test: a link that died silently
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        fd_set r, w;
        FD_ZERO(&r); FD_ZERO(&w);
        int count = 0;
        int64_t nextDue = INT64_MAX;
        {
            std::lock_guard lock(m_mutex);
            if (m_isClient && m_peers.empty()) return; // client without a connection: done
            releaseDelayed(steadyMs(), nextDue);
            FD_SET(static_cast<SOCKET>(m_wake), &r);
            if (m_listen != kInvalid) { FD_SET(static_cast<SOCKET>(m_listen), &r); ++count; }
            for (auto& [id, p] : m_peers) {
                if (count >= FD_SETSIZE - 1) break;
                FD_SET(static_cast<SOCKET>(p.sock), &r);
                if (!p.out.empty()) FD_SET(static_cast<SOCKET>(p.sock), &w);
                ++count;
            }
        }
        // just a safety cap: data and wake() wake it up immediately (test lag: until the next frame is due)
        int64_t waitMs = nextDue == INT64_MAX ? 100 : std::clamp<int64_t>(nextDue - steadyMs(), 0, 100);
        timeval tv{0, long(waitMs * 1000)};
        if (select(0, &r, &w, nullptr, &tv) == SOCKET_ERROR) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        if (FD_ISSET(static_cast<SOCKET>(m_wake), &r)) {
            char drain[256];
            while (recv(static_cast<SOCKET>(m_wake), drain, sizeof drain, 0) > 0) {}
        }

        if (m_listen != kInvalid && FD_ISSET(static_cast<SOCKET>(m_listen), &r)) {
            SOCKET c = accept(static_cast<SOCKET>(m_listen), nullptr, nullptr);
            if (c != kInvalid) {
                tune(c);
                int id;
                {
                    std::lock_guard lock(m_mutex);
                    id = m_nextPeer++;
                    m_peers[id] = Peer{static_cast<uintptr_t>(c)};
                }
                push({NetEvent::Connected, id});
            }
        }

        std::vector<std::pair<int, std::string>> toDrop;
        std::vector<NetEvent> received;
        {
            std::lock_guard lock(m_mutex);
            for (auto& [id, p] : m_peers) {
                auto s = static_cast<SOCKET>(p.sock);
                if (FD_ISSET(s, &r)) {
                    int n = recv(s, buf.data(), static_cast<int>(buf.size()), 0);
                    if (n == 0) { toDrop.push_back({id, "Connection closed"}); continue; }
                    if (n < 0) {
                        if (int e = WSAGetLastError(); e != WSAEWOULDBLOCK) { toDrop.push_back({id, "Connection lost (error " + std::to_string(e) + ")"}); continue; }
                    } else {
                        p.in.append(buf.data(), n);
                    }
                    // extract complete frames
                    size_t off = 0;
                    bool bad = false;
                    while (p.in.size() - off >= 5) {
                        uint32_t len;
                        memcpy(&len, p.in.data() + off, 4);
                        if (len == 0 || len > kMaxFrame) { bad = true; break; }
                        if (p.in.size() - off - 4 < len) break;
                        received.push_back({NetEvent::Message, id, p.in[off + 4], p.in.substr(off + 5, len - 1)});
                        off += 4 + len;
                    }
                    p.in.erase(0, off);
                    if (bad) { toDrop.push_back({id, "Invalid data"}); continue; }
                }
                if (!p.out.empty() && FD_ISSET(s, &w)) {
                    int n = ::send(s, p.out.data(), static_cast<int>(std::min<size_t>(p.out.size(), 1 << 20)), 0);
                    if (n > 0) p.out.erase(0, n);
                    else if (int e = WSAGetLastError(); e != WSAEWOULDBLOCK) { toDrop.push_back({id, "Connection lost (error " + std::to_string(e) + ")"}); continue; }
                }
                if (p.closing && p.out.empty()) toDrop.push_back({id, "Disconnected"});
            }
        }
        for (auto& ev : received) push(std::move(ev));
        for (auto& [id, why] : toDrop) dropPeer(id, why);
    }
}

void Net::dropPeer(int id, std::string reason) {
    {
        std::lock_guard lock(m_mutex);
        auto it = m_peers.find(id);
        if (it == m_peers.end()) return;
        closesocket(static_cast<SOCKET>(it->second.sock));
        m_peers.erase(it);
    }
    push({NetEvent::Closed, id, 0, std::move(reason)});
}

void Net::push(NetEvent ev) {
    std::lock_guard lock(m_mutex);
    m_events.push_back(std::move(ev));
}

void Net::send(int peer, char type, std::string_view payload) {
    uint32_t len = static_cast<uint32_t>(payload.size() + 1);
    {
        std::lock_guard lock(m_mutex);
        auto it = m_peers.find(peer);
        if (it == m_peers.end() || it->second.closing) return;
        auto& out = it->second.out;
        if (out.size() + len > kMaxOutBuffer) { it->second.closing = true; out.clear(); return; }
        if (int lag = g_testLag; lag > 0 || g_testJitter > 0) {
            static thread_local std::mt19937 rng{std::random_device{}()};
            int jitter = g_testJitter;
            // order is kept: a frame never leaves before the previous one
            m_lastDue = std::max(m_lastDue, steadyMs() + lag + (jitter ? int(rng() % (jitter + 1)) : 0));
            std::string frame(reinterpret_cast<char const*>(&len), 4);
            frame += type;
            frame.append(payload);
            it->second.delayed.push_back({m_lastDue, std::move(frame)});
        } else {
            out.append(reinterpret_cast<char const*>(&len), 4);
            out += type;
            out.append(payload);
        }
    }
    wake();
}

void Net::close(int peer) {
    std::lock_guard lock(m_mutex);
    auto it = m_peers.find(peer);
    if (it == m_peers.end()) return;
    closesocket(static_cast<SOCKET>(it->second.sock));
    m_peers.erase(it);
}

void Net::closeAfterFlush(int peer) {
    {
        std::lock_guard lock(m_mutex);
        if (auto it = m_peers.find(peer); it != m_peers.end()) it->second.closing = true;
    }
    wake();
}

std::vector<NetEvent> Net::poll() {
    std::lock_guard lock(m_mutex);
    return std::exchange(m_events, {});
}

void Net::stop(bool flush) {
    if (flush && m_thread.joinable() && !m_frozen) {
        for (int i = 0; i < 50; ++i) {
            {
                std::lock_guard lock(m_mutex);
                bool pending = false;
                for (auto& [id, p] : m_peers) pending |= !p.out.empty() || !p.delayed.empty();
                if (!pending) break;
            }
            wake();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    m_stop = true;
    wake();
    if (m_thread.joinable()) m_thread.join();
    std::lock_guard lock(m_mutex);
    for (auto& [id, p] : m_peers) closesocket(static_cast<SOCKET>(p.sock));
    m_peers.clear();
    if (m_listen != kInvalid) { closesocket(static_cast<SOCKET>(m_listen)); m_listen = kInvalid; }
    if (m_wake != kInvalid) { closesocket(static_cast<SOCKET>(m_wake)); m_wake = kInvalid; }
}

std::vector<std::string> Net::localIPv4s() {
    std::vector<std::string> out;
    ULONG size = 32 * 1024;
    std::vector<char> buf(size);
    auto* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                             nullptr, list, &size) != NO_ERROR) return out;
    for (auto* a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            char ip[INET_ADDRSTRLEN];
            auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
            inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof ip);
            std::string s = ip;
            if (s.starts_with("127.") || s.starts_with("169.254.")) continue;
            // Radmin (26.x) and Tailscale (100.x) first: those are the IPs friends use
            bool vpn = s.starts_with("26.") || s.starts_with("100.");
            if (vpn) out.insert(out.begin(), s); else out.push_back(s);
        }
    }
    return out;
}
