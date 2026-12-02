// TCP networking (Winsock) on its own thread. No GD/Geode: testable on its own.
// The main thread only queues sends and reads events with poll() -> the game never blocks on I/O.
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace lc {

struct NetEvent {
    enum Kind { Connected, Message, Closed } kind;
    int peer;
    char type = 0;     // Message
    std::string data;  // Message: payload | Closed: reason
};

class Net {
public:
    static constexpr int kHostPeer = 1; // on the client, the host is always peer 1

    ~Net() { stop(); }

    // Opens the port right away (errors go straight back to the UI).
    bool startHost(uint16_t port, std::string& err);
    // Connects in the background; yields Connected or Closed(reason).
    void startClient(std::string host, uint16_t port);

    void send(int peer, char type, std::string_view payload);
    void closeAfterFlush(int peer);
    void close(int peer); // right now, without flushing (dead connection); no Closed event
    std::vector<NetEvent> poll();
    // flush: give what is queued (a goodbye, for instance) up to 500 ms to go out first
    void stop(bool flush = false);

    static std::vector<std::string> localIPv4s();

    // Test mode only: a bad network on purpose. Every frame this side sends waits lag + random(0..jitter) ms.
    static void setTestConditions(int lagMs, int jitterMs);
    // Stops reading and writing while keeping the connection open, like a link that died silently.
    void setTestFrozen(bool frozen) { m_frozen = frozen; wake(); }

private:
    struct Peer {
        uintptr_t sock;
        std::string in, out;
        bool closing = false;
        std::vector<std::pair<int64_t, std::string>> delayed; // test lag: (send at ms, frame)
    };
    void releaseDelayed(int64_t now, int64_t& nextDue);

    void run();
    void runClientConnect();
    void openWake();
    void wake();
    void dropPeer(int id, std::string reason);
    void push(NetEvent ev);

    std::mutex m_mutex;
    std::map<int, Peer> m_peers;
    std::vector<NetEvent> m_events;
    uintptr_t m_listen = ~uintptr_t(0);
    // local UDP socket: send() writes 1 byte to wake select() immediately
    // (a short select timeout on Windows sleeps ~15ms, which would be visible lag)
    uintptr_t m_wake = ~uintptr_t(0);
    std::string m_wakeAddr;
    int m_nextPeer = 2;
    std::string m_host;
    uint16_t m_port = 0;
    bool m_isClient = false;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_frozen{false};
    int64_t m_lastDue = 0;
    std::thread m_thread;
};

} // namespace lc
