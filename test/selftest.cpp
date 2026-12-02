// Self-test without the game: protocol, network (loopback) and convergence with random bots.
// Build and run with: test\run-tests.ps1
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

#define CHECK(x) do { if (!(x)) { std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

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
    CHECK(!decodeOps("A 1 2,3\n", bad));      // object without key 1
    CHECK(!decodeOps("X 1 1,1\n", bad));      // invalid type
    CHECK(!decodeOps("R zz\n", bad));         // invalid id
    CHECK(!decodeOps("A 0 1,1,2,3\n", bad));  // id zero
    CHECK(sanitizeName("") == "Player" && sanitizeName("abc\ndef") == "abcdef");
    std::vector<Op> st;
    CHECK(decodeOps("S 1 kA2,1,kA4,2\t123,0\t1,2\t\n", st) && st[0].kind == 'S' && st[0].data == "kA2,1,kA4,2\t123,0\t1,2\t");
    CHECK(!decodeOps("S 2 kA2,1\t1,0\t\t\n", st));     // wrong id
    CHECK(!decodeOps("S 1 kA2,1\t1,0\n", st));        // missing fields
    CHECK(!decodeOps("S 1 kA2;1\t1,0\t\t\n", st));    // ';' would break the level
    CHECK(validObjectString("1,914,2,10,31,ol\xc3\xa1")); // UTF-8 text
    // snapshot chunks: only at line ends, nothing lost, at least one chunk
    std::string many;
    for (int i = 0; i < 500; ++i) appendOp(many, {'A', uint64_t(i + 1), "1,1,2," + std::to_string(i)});
    for (size_t max : {1, 7, 100, 4096, 1 << 20}) {
        std::string joined;
        for (auto c : splitChunks(many, max)) { CHECK(!c.empty() && c.back() == '\n'); joined += c; }
        CHECK(joined == many);
    }
    CHECK(splitChunks("", 10).size() == 1);
    std::vector<uint64_t> ids;
    CHECK(parseIds("1a 2b ff", ids, 10) && ids.size() == 3 && ids[2] == 0xff && encodeIds(ids) == "1a 2b ff");
    CHECK(!parseIds("1a zz", ids, 10) && !parseIds("1 2 3", ids, 2) && !parseIds("0", ids, 5) && parseIds("", ids, 5));
    CHECK(sanitizeChat("  hi\n there \x01 ") == "hi there" && sanitizeChat(std::string(500, 'a')).size() == kMaxChat);
    // a giant paste never becomes a message bigger than the limit
    {
        std::vector<std::string> sent;
        SyncEngine big([&](uint32_t, char, std::string p) { sent.push_back(std::move(p)); });
        big.startClient(2);
        std::vector<Op> paste;
        for (int i = 0; i < 200000; ++i) paste.push_back({'A', big.newId(), "1,1,2," + std::to_string(i) + ",3,15,57,1.2.3.4.5.6.7.8.9.10"});
        big.localOps(paste);
        size_t total = 0;
        std::vector<Op> back;
        for (auto& m : sent) { CHECK(m.size() <= kSnapshotChunk + kMaxObjectString); CHECK(decodeOps(m, back)); total += 1; }
        CHECK(sent.size() > 1 && back.size() == paste.size() && back.back().id == paste.back().id);
    }
    std::vector<int> ints;
    CHECK(parseInts("10 -20 90 1 3 4", ints, 6) && ints[1] == -20);
    CHECK(!parseInts("10 20 x", ints, 3) && !parseInts("1 2", ints, 3) && !parseInts("", ints, 0));
    std::puts("ok protocol");
}

static void testNet() {
    Net host, client;
    std::string err;
    CHECK(host.startHost(47777, err));
    Net dup;
    CHECK(!dup.startHost(47777, err)); // port in use becomes a readable error
    client.startClient("127.0.0.1", 47777);

    auto waitFor = [](Net& n, NetEvent::Kind k) {
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (std::chrono::steady_clock::now() < end) {
            for (auto& ev : n.poll()) if (ev.kind == k) return ev;
            std::this_thread::yield(); // no sleep: measures real network latency, not the test's
        }
        std::puts("FAILED: network timeout");
        std::exit(1);
    };
    CHECK(waitFor(client, NetEvent::Connected).peer == Net::kHostPeer);
    int peer = waitFor(host, NetEvent::Connected).peer;

    std::string big(3 * 1024 * 1024, 'x'); // a big frame spans several recv/send calls
    client.send(Net::kHostPeer, msg::Ops, big);
    auto ev = waitFor(host, NetEvent::Message);
    CHECK(ev.type == msg::Ops && ev.data == big);

    auto t0 = std::chrono::steady_clock::now();
    host.send(peer, msg::Cursor, "1 2");
    auto ev2 = waitFor(client, NetEvent::Message);
    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ev2.data == "1 2");
    std::printf("ok network (local latency %.1f ms)\n", ms);

    host.stop();
    CHECK(waitFor(client, NetEvent::Closed).peer == Net::kHostPeer);

    Net nobody;
    nobody.startClient("127.0.0.1", 47778);
    CHECK(waitFor(nobody, NetEvent::Closed).data.find("Could not connect") != std::string::npos);
    std::puts("ok disconnect");
}

// ---- convergence: 1 host + 4 clients editing at the same time over a laggy network ----

struct FakeWorld : World {
    std::map<uint64_t, std::string> objs;
    bool failNext = false;
    bool apply(Op const& op) override {
        if (failNext) { failNext = false; return false; }
        if (op.kind == 'R') objs.erase(op.id); else objs[op.id] = op.data;
        return true;
    }
    void beginRebuild() override { objs.clear(); }
    size_t count() const override { return objs.size() - objs.contains(kSettingsId); } // settings do not count
};

struct Link { std::deque<std::pair<char, std::string>> q; }; // TCP: FIFO per direction

struct Node {
    FakeWorld world;
    std::unique_ptr<SyncEngine> eng;
    Link toHost, fromHost; // used by clients
    int away = 0;          // >0: out of the editor (Save and Play) for N steps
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
    } else if (type == msg::Snapshot || type == msg::SnapshotMore) {
        std::vector<Op> ops;
        CHECK(decodeOps(std::string_view(data).substr(1), ops));
        c.eng->hostSnapshot(std::move(ops), type == msg::Snapshot, data[0] == '1');
    }
}

// The snapshot travels in chunks of random size, like the real one (minus compression)
static void pushSnapshot(Node& c, SyncEngine& host, std::mt19937& rng) {
    auto all = host.snapshotOps();
    auto chunks = splitChunks(all, 1 + rng() % 400);
    for (size_t i = 0; i < chunks.size(); ++i)
        c.fromHost.q.push_back({i == 0 ? msg::Snapshot : msg::SnapshotMore, (i + 1 == chunks.size() ? "1" : "0") + std::string(chunks[i])});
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
    // simulated locks / view-only: the host refuses some edits, which changes over time
    int epoch = 0;
    host.eng->setAllow([&](uint32_t client, Op const& op) { return (op.id + client + epoch) % 7 != 0; });
    for (int i = 0; i < 20; ++i) { // host's initial level
        auto id = host.eng->newId();
        host.world.objs[id] = "1,1,2," + std::to_string(i);
        host.eng->seed(id, host.world.objs[id]);
    }
    for (int i = 0; i < kClients; ++i) {
        auto& c = clients[i];
        c.eng = std::make_unique<SyncEngine>([&c](uint32_t, char type, std::string p) { c.toHost.q.push_back({type, p}); });
        c.eng->startClient(i + 2);
        pushSnapshot(c, *host.eng, rng);
    }

    auto randomEdit = [&](Node& n) {
        if (n.away) return; // playing: no edits
        std::vector<Op> ops;
        int k = rng() % 4;
        if (k == 3) { // changed mode/speed/music/color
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
        // a local edit touches the world directly (in the game it already happened; no apply)
        for (auto& op : ops) { if (op.kind == 'R') n.world.objs.erase(op.id); else n.world.objs[op.id] = op.data; }
        n.eng->localOps(ops);
    };

    auto pump = [&](bool random) {
        for (int i = 0; i < kClients; ++i) {
            auto& c = clients[i];
            // deliver a random amount in each direction (simulates a different ping per player)
            size_t up = random ? rng() % 3 : c.toHost.q.size();
            while (up-- && !c.toHost.q.empty()) {
                auto [type, p] = c.toHost.q.front(); c.toHost.q.pop_front();
                if (type == msg::Ops) {
                    std::vector<Op> ops; CHECK(decodeOps(p, ops));
                    host.eng->clientOps(i + 2, std::move(ops));
                } else if (type == msg::Resync) {
                    pushSnapshot(c, *host.eng, rng);
                }
            }
            size_t down = random ? rng() % 3 : c.fromHost.q.size();
            while (down-- && !c.fromHost.q.empty()) {
                auto [type, p] = c.fromHost.q.front(); c.fromHost.q.pop_front();
                deliverToClient(c, type, p);
            }
            if (c.away) continue; // the network keeps arriving, but nothing is applied until they return
            c.eng->process(c.world, random ? 1 + rng() % 4 : 1u << 30);
            if (c.eng->takeResyncRequest()) c.toHost.q.push_back({msg::Resync, ""});
        }
        // host also with a partial queue: it edits locally with client ops still queued
        if (!host.away) host.eng->process(host.world, random ? rng() % 3 : 1u << 30);
    };

    // Save and Play: leaves the editor; on return the reloaded (old) level is rebuilt by the room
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
        if (step % 100 == 0) ++epoch;
        if (step % 50 == 0) for (auto& c : clients) c.fromHost.q.push_back({msg::Hash, std::to_string(host.eng->hash())});
        if (step == 1500) clients[0].world.failNext = true; // simulates the game failing to apply -> resync
        if (step == 2500) clients[1].world.objs.clear();     // corrupted state -> hash catches it
        pump(true);
    }
    // stop editing, everyone returns to the editor and drains everything (final hash catches leftover corruption)
    if (host.away) comeBack(host, true);
    for (auto& c : clients) if (c.away) comeBack(c, false);
    for (int r = 0; r < 50; ++r) {
        for (auto& c : clients) c.fromHost.q.push_back({msg::Hash, std::to_string(host.eng->hash())});
        pump(false);
    }

    for (int i = 0; i < kClients; ++i) {
        if (clients[i].world.objs != host.world.objs) {
            std::printf("FAILED seed %u: client %d diverged (%zu vs %zu objects; canon host=%zu client=%zu; hash %s)\n", seed, i,
                        clients[i].world.objs.size(), host.world.objs.size(), host.eng->objectCount(),
                        clients[i].eng->objectCount(), clients[i].eng->hash() == host.eng->hash() ? "equal" : "different");
            for (auto& [id, d] : clients[i].world.objs)
                if (!host.world.objs.contains(id)) std::printf("  only on client: %llx (creator %u)\n", (unsigned long long)id, creatorOf(id));
            for (auto& [id, d] : host.world.objs)
                if (!clients[i].world.objs.contains(id)) std::printf("  only on host: %llx\n", (unsigned long long)id);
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
    uint32_t games = argc > 1 ? uint32_t(std::atoi(argv[1])) : 200; // e.g. selftest.exe 2000
    for (uint32_t seed = 1; seed <= games; ++seed) testConvergence(seed);
    std::printf("ok convergence: %u games, 5 players, 4000 edits each (with settings and Save and Play)\n", games);
    std::puts("ALL TESTS PASSED");
}
