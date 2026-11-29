// Rede TCP (Winsock) numa thread propria. Sem GD/Geode: testavel sozinho.
// A thread principal so enfileira envios e le eventos com poll() -> o jogo nunca trava em I/O.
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
    std::string data;  // Message: payload | Closed: motivo
};

class Net {
public:
    static constexpr int kHostPeer = 1; // no cliente, o host e sempre o peer 1

    ~Net() { stop(); }

    // Abre a porta na hora (erro volta imediatamente para a UI).
    bool startHost(uint16_t port, std::string& err);
    // Conecta em segundo plano; gera Connected ou Closed(motivo).
    void startClient(std::string host, uint16_t port);

    void send(int peer, char type, std::string_view payload);
    void closeAfterFlush(int peer);
    std::vector<NetEvent> poll();
    void stop();

    static std::vector<std::string> localIPv4s();

private:
    struct Peer {
        uintptr_t sock;
        std::string in, out;
        bool closing = false;
    };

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
    // socket UDP local: send() manda 1 byte para acordar o select na hora
    // (timeout curto de select no Windows dorme ~15ms, o que seria delay visivel)
    uintptr_t m_wake = ~uintptr_t(0);
    std::string m_wakeAddr;
    int m_nextPeer = 2;
    std::string m_host;
    uint16_t m_port = 0;
    bool m_isClient = false;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

} // namespace lc
