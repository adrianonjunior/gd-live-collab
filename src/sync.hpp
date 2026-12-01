// Sync engine. Plain C++: GD only comes in through the World interface.
//
// Rules (they guarantee everyone ends with the same level):
//  - The host defines ONE global order. Everything it accepts goes to everyone, sender included.
//  - "canon" = the level state under that order. Everyone updates the canon in the same order,
//    so the canon hash must match; if it does not, the client asks for a snapshot (resync).
//  - Local edits show up immediately (optimistic). While an edit of mine has not come back from
//    the host (pending), I ignore others' edits on that object: mine was ordered later and wins.
//  - Delete always wins. M/R for objects the host does not have are dropped.
#pragma once
#include "protocol.hpp"

#include <deque>
#include <functional>
#include <unordered_map>

namespace lc {

struct World {
    virtual ~World() = default;
    // A/M create or replace, R removes. false = the game could not apply it.
    virtual bool apply(Op const& op) = 0;
    virtual void clearAll() = 0;
    virtual size_t count() const = 0;
};

class SyncEngine {
public:
    static constexpr uint32_t kHostId = 1;
    // to = client id, or 0 for everyone (host) / for the host (client)
    using SendFn = std::function<void(uint32_t to, char type, std::string payload)>;

    explicit SyncEngine(SendFn send) : m_send(std::move(send)) {}

    void startHost() { m_host = true; m_myId = kHostId; }
    void startClient(uint32_t myId) { m_host = false; m_myId = myId; }
    bool isHost() const { return m_host; }
    uint32_t myId() const { return m_myId; }
    uint64_t newId() { return (uint64_t(m_myId) << 32) | ++m_counter; }

    // Host: registers objects that already existed in the level.
    void seed(uint64_t id, std::string data) { setCanon(id, std::move(data)); }

    // Edits made here (already applied to the World).
    void localOps(std::vector<Op> ops) {
        if (ops.empty()) return;
        if (m_host) {
            for (auto& op : ops) updateCanon(op);
            broadcastOps(kHostId, ops);
        } else {
            for (auto& op : ops) ++m_pending[op.id];
            m_send(0, msg::Ops, encodeOps(ops));
        }
    }

    // Host: ops received from a client.
    void clientOps(uint32_t clientId, std::vector<Op> ops) {
        std::vector<Op> accepted, dropped;
        for (auto& op : ops) {
            bool exists = m_canon.contains(op.id);
            bool ok = op.kind == 'S' ? true : op.kind == 'A' ? (!exists && creatorOf(op.id) == clientId) : exists;
            if (!ok) {
                // object no longer exists here: tell only the sender, so it removes it and clears its pending
                if (op.kind != 'A') dropped.push_back({'R', op.id, {}});
                continue;
            }
            updateCanon(op);
            m_queue.push_back({Item::Apply, clientId, op});
            accepted.push_back(std::move(op));
        }
        if (!accepted.empty()) broadcastOps(clientId, accepted);
        if (!dropped.empty()) m_send(clientId, msg::Ops, "0\n" + encodeOps(dropped));
    }

    // Client: messages from the host, in arrival order.
    void hostOps(uint32_t origin, std::vector<Op> ops) {
        for (auto& op : ops) m_queue.push_back({Item::Apply, origin, std::move(op)});
    }
    void hostSnapshot(std::vector<Op> ops) {
        m_queue.push_back({Item::Reset});
        for (auto& op : ops) m_queue.push_back({Item::Apply, 0, std::move(op)});
        m_resyncRequested = false;
    }
    void hostHash(uint64_t h) { m_queue.push_back({Item::Hash, 0, {}, h}); }

    // Host
    std::string snapshotOps() const {
        std::string out;
        for (auto& [id, data] : m_canon) appendOp(out, {id == kSettingsId ? 'S' : 'A', id, data});
        return out;
    }
    uint64_t hash() const { return m_hash; }
    size_t objectCount() const { return m_canon.size() - m_canon.contains(kSettingsId); }
    std::string const* settings() const {
        auto it = m_canon.find(kSettingsId);
        return it == m_canon.end() ? nullptr : &it->second;
    }

    // Host back in the editor (Save and Play): rebuild the whole world from the canon.
    // The object list is built only when the Reset is processed, so whatever the host creates meanwhile comes back too.
    void hostReload() {
        m_queue.clear();
        m_queue.push_back({Item::Reset});
    }
    // Client back in the editor: drop the queue and wait for the snapshot the session will request.
    void clientReload() {
        m_queue.clear();
        m_awaitSnapshot = true;
        m_resyncRequested = true;
    }

    // Applies the queue to the World, at most `budget` items per call (keeps the frame smooth).
    void process(World& world, size_t budget) {
        while (budget-- && !m_queue.empty()) {
            auto item = std::move(m_queue.front());
            m_queue.pop_front();
            if (m_awaitSnapshot && item.kind != Item::Reset) continue;
            switch (item.kind) {
            case Item::Reset:
                world.clearAll();
                m_awaitSnapshot = false;
                ++m_resets;
                if (m_host) { // host: the canon is the truth, only the world is rebuilt from it
                    std::vector<Item> rebuild;
                    for (auto& [id, data] : m_canon) rebuild.push_back({Item::Apply, 0, {id == kSettingsId ? 'S' : 'M', id, {}}});
                    m_queue.insert(m_queue.begin(), rebuild.begin(), rebuild.end());
                    break;
                }
                m_canon.clear();
                m_pending.clear();
                m_hash = 0;
                break;
            case Item::Hash:
                // canon diverged, or the game lost/gained objects outside the protocol
                if (item.hash != m_hash || (m_pending.empty() && world.count() != objectCount()))
                    requestResync();
                break;
            case Item::Apply:
                if (m_host) {
                    // the host applies the CURRENT canon value, not the op's: if it edited or deleted
                    // the object itself after the op was queued, the canon already reflects that
                    auto it = m_canon.find(item.op.id);
                    if (it == m_canon.end()) applyTo(world, {'R', item.op.id, {}});
                    else applyTo(world, {item.op.id == kSettingsId ? 'S' : 'M', item.op.id, it->second});
                    break;
                }
                updateCanon(item.op);
                if (shouldApply(item)) applyTo(world, item.op);
                break;
            }
        }
    }

    bool idle() const { return m_queue.empty(); }
    // how many times the world was rebuilt (snapshot/reload): the session waits for this to go up
    uint64_t resets() const { return m_resets; }
    bool awaitingSnapshot() const { return m_awaitSnapshot; }
    size_t queued() const { return m_queue.size(); }

    // Client: true once when it needs to ask the host for a snapshot.
    bool takeResyncRequest() { return std::exchange(m_resyncWanted, false); }

private:
    struct Item {
        enum Kind { Apply, Reset, Hash } kind;
        uint32_t origin = 0;
        Op op;
        uint64_t hash = 0;
    };

    bool shouldApply(Item const& item) {
        auto it = m_pending.find(item.op.id);
        bool mine = item.origin == m_myId;
        if (item.op.kind == 'R' && !mine) {
            if (it != m_pending.end()) m_pending.erase(it);
            return true;
        }
        if (it == m_pending.end()) return true; // no pending local version: apply (including my own echo after a resync)
        if (mine && --it->second == 0) m_pending.erase(it);
        return false;
    }

    void applyTo(World& world, Op const& op) {
        if (!world.apply(op)) requestResync();
    }

    void requestResync() {
        if (m_host || m_resyncRequested) return;
        m_resyncRequested = true;
        m_resyncWanted = true;
    }

    void broadcastOps(uint32_t origin, std::vector<Op> const& ops) {
        m_send(0, msg::Ops, std::to_string(origin) + "\n" + encodeOps(ops));
    }

    void updateCanon(Op const& op) {
        if (op.kind == 'R') eraseCanon(op.id);
        else setCanon(op.id, op.data);
    }
    void setCanon(uint64_t id, std::string data) {
        eraseCanon(id);
        m_hash += objectHash(id, data);
        m_canon.emplace(id, std::move(data));
    }
    void eraseCanon(uint64_t id) {
        if (auto it = m_canon.find(id); it != m_canon.end()) {
            m_hash -= objectHash(id, it->second);
            m_canon.erase(it);
        }
    }

    SendFn m_send;
    bool m_host = false;
    uint32_t m_myId = 0;
    uint32_t m_counter = 0;
    std::unordered_map<uint64_t, std::string> m_canon;
    std::unordered_map<uint64_t, int> m_pending;
    std::deque<Item> m_queue;
    uint64_t m_hash = 0;
    bool m_resyncRequested = false;
    bool m_resyncWanted = false;
    bool m_awaitSnapshot = false;
    uint64_t m_resets = 0;
};

} // namespace lc
