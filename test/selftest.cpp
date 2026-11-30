// Autoteste sem o jogo: protocolo, rede (loopback) e convergencia com bots aleatorios.
// Compila com: test\run-tests.ps1
#include "../src/net.hpp"
#include "../src/protocol.hpp"
#include "../src/sync.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <map>
#include <random>
#include <thread>

using namespace lc;

#define CHECK(x) do { if (!(x)) { std::printf("FALHOU %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

static void testProtocol() {
    CHECK(validObjectString("1,1,2,15,3,45"));
    CHECK(validObjectString("1,914,2,10,3,20,31,aGVsbG8="));
    CHECK(!validObjectString("2,15,1,1"));
    CHECK(!validObjectString("1,0,2,15"));
    CHECK(!validObjectString("1,1,2,15;1,1"));
    CHECK(!validObjectString("1,1,2\n"));
    CHECK(!validObjectString(""));

    std::vector<Op> ops{{'A', 0x100000001, "1,1,2,15,3,45"}, {'M', 0x200000003, "1,8,2,1,3,2"}, {'R', 7, ""}};
    std::vector<Op> back;
    CHECK(decodeOps(encodeOps(ops), back));
    CHECK(back.size() == 3 && back[0].id == 0x100000001 && back[1].data == "1,8,2,1,3,2" && back[2].kind == 'R');

    std::vector<Op> bad;
    CHECK(!decodeOps("A 1 2,3\n", bad));      // objeto sem chave 1
    CHECK(!decodeOps("X 1 1,1\n", bad));      // tipo invalido
    CHECK(!decodeOps("R zz\n", bad));         // id invalido
    CHECK(!decodeOps("A 0 1,1,2,3\n", bad));  // id zero
    CHECK(sanitizeName("") == "Jogador" && sanitizeName("abc\ndef") == "abcdef");
    std::vector<Op> st;
    CHECK(decodeOps("S 1 kA2,1,kA4,2\t123,0\t1,2\t\n", st) && st[0].kind == 'S' && st[0].data == "kA2,1,kA4,2\t123,0\t1,2\t");
    CHECK(!decodeOps("S 2 kA2,1\t1,0\t\t\n", st));     // id errado
    CHECK(!decodeOps("S 1 kA2,1\t1,0\n", st));        // faltam campos
    CHECK(!decodeOps("S 1 kA2;1\t1,0\t\t\n", st));    // ';' quebraria a fase
    CHECK(validObjectString("1,914,2,10,31,ol\xc3\xa1")); // texto UTF-8
    std::vector<int> ints;
    CHECK(parseInts("10 -20 90 1 3 4", ints, 6) && ints[1] == -20);
    CHECK(!parseInts("10 20 x", ints, 3) && !parseInts("1 2", ints, 3) && !parseInts("", ints, 0));
    std::puts("ok protocolo");
}

static void testNet() {
    Net host, client;
    std::string err;
    CHECK(host.startHost(47777, err));
    Net dup;
    CHECK(!dup.startHost(47777, err)); // porta em uso vira erro legivel
    client.startClient("127.0.0.1", 47777);

    auto waitFor = [](Net& n, NetEvent::Kind k) {
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (std::chrono::steady_clock::now() < end) {
            for (auto& ev : n.poll()) if (ev.kind == k) return ev;
            std::this_thread::yield(); // sem sleep: mede a latencia real da rede, nao a do teste
        }
        std::puts("FALHOU: timeout de rede");
        std::exit(1);
    };
    CHECK(waitFor(client, NetEvent::Connected).peer == Net::kHostPeer);
    int peer = waitFor(host, NetEvent::Connected).peer;

    std::string big(3 * 1024 * 1024, 'x'); // frame grande atravessa varios recv/send
    client.send(Net::kHostPeer, msg::Ops, big);
    auto ev = waitFor(host, NetEvent::Message);
    CHECK(ev.type == msg::Ops && ev.data == big);

    auto t0 = std::chrono::steady_clock::now();
    host.send(peer, msg::Cursor, "1 2");
    auto ev2 = waitFor(client, NetEvent::Message);
    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ev2.data == "1 2");
    std::printf("ok rede (latencia local %.1f ms)\n", ms);

    host.stop();
    CHECK(waitFor(client, NetEvent::Closed).peer == Net::kHostPeer);

    Net nobody;
    nobody.startClient("127.0.0.1", 47778);
    CHECK(waitFor(nobody, NetEvent::Closed).data.find("Nao foi possivel") != std::string::npos);
    std::puts("ok desconexao");
}

// ---- convergencia: 1 host + 4 clientes editando ao mesmo tempo com rede atrasada ----

struct FakeWorld : World {
    std::map<uint64_t, std::string> objs;
    bool failNext = false;
    bool apply(Op const& op) override {
        if (failNext) { failNext = false; return false; }
        if (op.kind == 'R') objs.erase(op.id); else objs[op.id] = op.data;
        return true;
    }
    void clearAll() override { objs.clear(); }
    size_t count() const override { return objs.size() - objs.contains(kSettingsId); } // configuracoes nao contam
};

struct Link { std::deque<std::pair<char, std::string>> q; }; // TCP: FIFO por direcao

struct Node {
    FakeWorld world;
    std::unique_ptr<SyncEngine> eng;
    Link toHost, fromHost; // usado pelos clientes
    int away = 0;          // >0: saiu do editor (Save and Play) por N passos
};

static void deliverToClient(Node& c, char type, std::string const& data) {
    if (type == msg::Ops) {
        auto nl = data.find('\n');
        uint32_t origin = std::stoul(data.substr(0, nl));
        std::vector<Op> ops;
        CHECK(decodeOps(std::string_view(data).substr(nl + 1), ops));
        c.eng->hostOps(origin, std::move(ops));
    } else if (type == msg::Hash) {
        c.eng->hostHash(std::stoull(data));
    } else if (type == msg::Snapshot) {
        std::vector<Op> ops;
        CHECK(decodeOps(data, ops));
        c.eng->hostSnapshot(std::move(ops));
    }
}

static void testConvergence(uint32_t seed) {
    std::mt19937 rng(seed);
    constexpr int kClients = 4;
    Node host;
    std::vector<Node> clients(kClients);

    host.eng = std::make_unique<SyncEngine>([&](uint32_t to, char type, std::string p) {
        for (int i = 0; i < kClients; ++i)
            if (to == 0 || to == uint32_t(i + 2)) clients[i].fromHost.q.push_back({type, p});
    });
    host.eng->startHost();
    for (int i = 0; i < 20; ++i) { // fase inicial do host
        auto id = host.eng->newId();
        host.world.objs[id] = "1,1,2," + std::to_string(i);
        host.eng->seed(id, host.world.objs[id]);
    }
    for (int i = 0; i < kClients; ++i) {
        auto& c = clients[i];
        c.eng = std::make_unique<SyncEngine>([&c](uint32_t, char type, std::string p) { c.toHost.q.push_back({type, p}); });
        c.eng->startClient(i + 2);
        c.fromHost.q.push_back({msg::Snapshot, host.eng->snapshotOps()});
    }

    auto randomEdit = [&](Node& n) {
        if (n.away) return; // jogando: nao edita
        std::vector<Op> ops;
        int k = rng() % 4;
        if (k == 3) { // mudou modo/velocidade/musica/cor
            ops.push_back({'S', kSettingsId, "kA2," + std::to_string(rng() % 7) + "\t" + std::to_string(rng() % 99) + ",0\t\t"});
        } else if (k == 0 || n.world.count() == 0) {
            auto id = n.eng->newId();
            ops.push_back({'A', id, "1," + std::to_string(1 + rng() % 900) + ",2," + std::to_string(rng() % 1000)});
        } else {
            auto it = n.world.objs.begin();
            do { it = n.world.objs.begin(); std::advance(it, rng() % n.world.objs.size()); } while (it->first == kSettingsId);
            if (k == 1) ops.push_back({'M', it->first, "1,1,2," + std::to_string(rng() % 100000)});
            else ops.push_back({'R', it->first, ""});
        }
        // edicao local mexe direto no mundo (no jogo ela ja aconteceu; nao passa por apply)
        for (auto& op : ops) { if (op.kind == 'R') n.world.objs.erase(op.id); else n.world.objs[op.id] = op.data; }
        n.eng->localOps(ops);
    };

    auto pump = [&](bool random) {
        for (int i = 0; i < kClients; ++i) {
            auto& c = clients[i];
            // entrega uma quantidade aleatoria em cada direcao (simula ping diferente por jogador)
            size_t up = random ? rng() % 3 : c.toHost.q.size();
            while (up-- && !c.toHost.q.empty()) {
                auto [type, p] = c.toHost.q.front(); c.toHost.q.pop_front();
                if (type == msg::Ops) {
                    std::vector<Op> ops; CHECK(decodeOps(p, ops));
                    host.eng->clientOps(i + 2, std::move(ops));
                } else if (type == msg::Resync) {
                    c.fromHost.q.push_back({msg::Snapshot, host.eng->snapshotOps()});
                }
            }
            size_t down = random ? rng() % 3 : c.fromHost.q.size();
            while (down-- && !c.fromHost.q.empty()) {
                auto [type, p] = c.fromHost.q.front(); c.fromHost.q.pop_front();
                deliverToClient(c, type, p);
            }
            if (c.away) continue; // a rede continua chegando, mas ninguem aplica ate voltar
            c.eng->process(c.world, random ? 1 + rng() % 4 : 1u << 30);
            if (c.eng->takeResyncRequest()) c.toHost.q.push_back({msg::Resync, ""});
        }
        // host tambem com fila parcial: ele edita localmente com ops de clientes ainda na fila
        if (!host.away) host.eng->process(host.world, random ? rng() % 3 : 1u << 30);
    };

    // Save and Play: sai do editor; ao voltar a fase recarregada (velha) e refeita pela sala
    auto comeBack = [&](Node& n, bool isHost) {
        n.away = 0;
        if (isHost) n.eng->hostReload();
        else { n.eng->clientReload(); n.toHost.q.push_back({msg::Resync, ""}); }
    };
    auto tickAway = [&] {
        if (host.away && --host.away == 0) comeBack(host, true);
        for (auto& c : clients) if (c.away && --c.away == 0) comeBack(c, false);
        if (rng() % 300 == 0) { int who = rng() % (kClients + 1); (who == kClients ? host : clients[who]).away = 20 + rng() % 60; }
    };

    for (int step = 0; step < 4000; ++step) {
        tickAway();
        int who = rng() % (kClients + 1);
        if (who == kClients) randomEdit(host); else randomEdit(clients[who]);
        if (step % 50 == 0) for (auto& c : clients) c.fromHost.q.push_back({msg::Hash, std::to_string(host.eng->hash())});
        if (step == 1500) clients[0].world.failNext = true; // simula o jogo falhando ao aplicar -> resync
        if (step == 2500) clients[1].world.objs.clear();     // estado corrompido -> hash detecta
        pump(true);
    }
    // para de editar, todo mundo volta ao editor e drena tudo (hash final pega corrupcao restante)
    if (host.away) comeBack(host, true);
    for (auto& c : clients) if (c.away) comeBack(c, false);
    for (int r = 0; r < 50; ++r) {
        for (auto& c : clients) c.fromHost.q.push_back({msg::Hash, std::to_string(host.eng->hash())});
        pump(false);
    }

    for (int i = 0; i < kClients; ++i) {
        if (clients[i].world.objs != host.world.objs) {
            std::printf("FALHOU seed %u: cliente %d divergiu (%zu vs %zu objetos; canon host=%zu cliente=%zu; hash %s)\n", seed, i,
                        clients[i].world.objs.size(), host.world.objs.size(), host.eng->objectCount(),
                        clients[i].eng->objectCount(), clients[i].eng->hash() == host.eng->hash() ? "igual" : "diferente");
            for (auto& [id, d] : clients[i].world.objs)
                if (!host.world.objs.contains(id)) std::printf("  so no cliente: %llx (criador %u)\n", (unsigned long long)id, creatorOf(id));
            for (auto& [id, d] : host.world.objs)
                if (!clients[i].world.objs.contains(id)) std::printf("  so no host: %llx\n", (unsigned long long)id);
            std::exit(1);
        }
        CHECK(clients[i].eng->hash() == host.eng->hash());
    }
    CHECK(host.eng->objectCount() == host.world.count());
    CHECK(host.eng->settings() && host.world.objs.contains(kSettingsId) && *host.eng->settings() == host.world.objs[kSettingsId]);
}

int main(int argc, char** argv) {
    testProtocol();
    testNet();
    uint32_t games = argc > 1 ? uint32_t(std::atoi(argv[1])) : 200; // ex.: selftest.exe 2000
    for (uint32_t seed = 1; seed <= games; ++seed) testConvergence(seed);
    std::printf("ok convergencia: %u partidas, 5 jogadores, 4000 edicoes cada (com configuracoes e Save and Play)\n", games);
    std::puts("TODOS OS TESTES PASSARAM");
}
