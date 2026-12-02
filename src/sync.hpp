// Sync engine. Plain C++: GD only comes in through the World interface.
//
// Rules (they guarantee everyone ends with the same level):
//  - The host defines ONE global order. Everything it accepts goes to everyone, sender included.
//  - "canon" = the level state under that order. Everyone updates the canon in the same order,
//    so the canon hash must match; if it does not, the client asks for a snapshot (resync).
//  - Local edits show up immediately (optimistic). While an edit of mine has not come back from
//    the host (pending), I ignore others' edits on that object: mine was ordered later and wins.
//  - Delete always wins. M/R for objects the host does not have are dropped.
//  - The host may refuse an edit (object locked by someone else, view-only player). The sender then
//    gets a correction (origin 0) with the host's value, which undoes its optimistic edit.
#pragma once
#include "protocol.hpp"

#include <deque>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace lc {

struct World {
    virtual ~World() = default;
    // A/M create or replace, R removes. false = the game could not apply it.
    virtual bool apply(Op const& op) = 0;
    // Many ops in order; the game may group the creations. Same result as apply() one by one.
    virtual bool applyBatch(std::vector<Op> const& ops) {
        bool ok = true;
        for (auto& op : ops) ok &= apply(op);
        return ok;
    }
    // The world is about to be rebuilt from scratch. Objects already in it may be reused by
    // identical A/M ops; whatever was not reused is removed at endRebuild().
    virtual void beginRebuild() = 0;
    virtual bool endRebuild() { return true; }
    virtual size_t count() const = 0;
};

class SyncEngine {
public:
    static constexpr uint32_t kHostId = 1;
    // to = client id, or 0 for everyone (host) / for the host (client)
    using SendFn = std::function<void(uint32_t to, char type, std::string payload)>;
    // Host: may this client apply this op? (object locks, view-only players)
    using AllowFn = std::function<bool(uint32_t client, Op const& op)>;

    explicit SyncEngine(SendFn send) : m_send(std::move(send)) {}

    void startHost() { m_host = true; m_myId = kHostId; }
    void startClient(uint32_t myId) { m_host = false; m_myId = myId; }
    void setAllow(AllowFn allow) { m_allow = std::move(allow); }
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
            sendOps(0, "", ops);
        }
    }

    // Host: ops received from a client.
    void clientOps(uint32_t clientId, std::vector<Op> ops) {
        std::vector<Op> accepted, corrections;
        for (auto& op : ops) {
            auto canon = m_canon.find(op.id);
            bool exists = canon != m_canon.end();
            bool ok = op.kind == 'S' ? true : op.kind == 'A' ? (!exists && creatorOf(op.id) == clientId) : exists;
            if (ok && m_allow && !m_allow(clientId, op)) ok = false;
            if (!ok) {
                // tell only the sender what the object really is, so it undoes its edit and clears its pending
                if (exists) corrections.push_back({op.id == kSettingsId ? 'S' : 'M', op.id, canon->second});
                else if (op.kind != 'S') corrections.push_back({'R', op.id, {}});
                continue;
            }
            updateCanon(op);
            m_queue.push_back({Item::Apply, clientId, op});
            accepted.push_back(std::move(op));
        }
        if (!accepted.empty()) broadcastOps(clientId, accepted);
        if (!corrections.empty()) sendOps(clientId, "0\n", corrections);
    }

    // Client: messages from the host, in arrival order.
    void hostOps(uint32_t origin, std::vector<Op> ops) {
        for (auto& op : ops) m_queue.push_back({Item::Apply, origin, std::move(op)});
    }
    // A snapshot may come in several chunks: the first one resets, the last one ends the rebuild.
    void hostSnapshot(std::vector<Op> ops, bool first = true, bool last = true) {
        if (first) {
            m_queue.push_back({Item::Reset});
            m_resyncRequested = false;
        }
        for (auto& op : ops) m_queue.push_back({Item::Apply, 0, std::move(op)});
        if (last) m_queue.push_back({Item::End});
    }
    void hostHash(uint64_t h) { m_queue.push_back({Item::Hash, 0, {}, h}); }

    // Host: the whole level, settings first (the receiver opens the level from them). `order`: the
    // objects in the host editor's order, so the receiver loads them exactly like the host did (GD numbers
    // some objects by load order); anything not in it follows.
    std::string snapshotOps(std::vector<uint64_t> const* order = nullptr) const {
        std::string out;
        out.reserve(m_canonBytes + m_canon.size() * 20);
        if (auto s = settings()) appendOp(out, {'S', kSettingsId, *s});
        std::unordered_set<uint64_t> done;
        if (order) {
            done.reserve(order->size());
            for (auto id : *order) {
                auto it = m_canon.find(id);
                if (id == kSettingsId || it == m_canon.end() || !done.insert(id).second) continue;
                appendOp(out, {'A', id, it->second});
            }
        }
        for (auto& [id, data] : m_canon) if (id != kSettingsId && !done.contains(id)) appendOp(out, {'A', id, data});
        return out;
    }
    uint64_t hash() const { return m_hash; }
    size_t objectCount() const { return m_canon.size() - m_canon.contains(kSettingsId); }
    std::string const* settings() const {
        auto it = m_canon.find(kSettingsId);
        return it == m_canon.end() ? nullptr : &it->second;
    }
    std::string const* canon(uint64_t id) const {
        auto it = m_canon.find(id);
        return it == m_canon.end() ? nullptr : &it->second;
    }

    // Host back in the editor (Save and Play): rebuild the whole world from the canon.
    // The object list is built only when the Reset is processed, so whatever the host creates meanwhile comes back too.
    void hostReload() {
        m_queue.clear();
        m_queue.push_back({Item::Reset});
    }
    // Client back in the editor (or reconnected): drop the queue and wait for the snapshot.
    void clientReload() {
        m_queue.clear();
        m_awaitSnapshot = true;
        m_resyncRequested = true;
    }

    // Applies the queue to the World, at most `budget` items per call (keeps the frame smooth).
    void process(World& world, size_t budget) {
        std::vector<Op> batch;
        auto flush = [&] {
            if (batch.empty()) return;
            if (!world.applyBatch(batch)) requestResync();
            batch.clear();
        };
        while (budget-- && !m_queue.empty()) {
            auto item = std::move(m_queue.front());
            m_queue.pop_front();
            if (m_awaitSnapshot && item.kind != Item::Reset) continue;
            switch (item.kind) {
            case Item::Reset:
                flush();
                world.beginRebuild();
                m_awaitSnapshot = false;
                ++m_resets;
                if (m_host) { // host: the canon is the truth, only the world is rebuilt from it
                    std::vector<Item> rebuild;
                    rebuild.reserve(m_canon.size() + 1);
                    for (auto& [id, data] : m_canon) rebuild.push_back({Item::Apply, 0, {id == kSettingsId ? 'S' : 'M', id, {}}});
                    rebuild.push_back({Item::End});
                    m_queue.insert(m_queue.begin(), std::make_move_iterator(rebuild.begin()), std::make_move_iterator(rebuild.end()));
                    break;
                }
                m_canon.clear();
                m_canonBytes = 0;
                m_pending.clear();
                m_hash = 0;
                break;
            case Item::End:
                flush();
                if (!world.endRebuild()) requestResync();
                break;
            case Item::Hash:
                flush();
                // canon diverged, or the game lost/gained objects outside the protocol
                if (item.hash != m_hash || (m_pending.empty() && world.count() != objectCount()))
                    requestResync();
                break;
            case Item::Apply:
                if (m_host) {
                    // the host applies the CURRENT canon value, not the op's: if it edited or deleted
                    // the object itself after the op was queued, the canon already reflects that
                    auto it = m_canon.find(item.op.id);
                    if (it == m_canon.end()) batch.push_back({'R', item.op.id, {}});
                    else batch.push_back({item.op.id == kSettingsId ? 'S' : 'M', item.op.id, it->second});
                    break;
                }
                updateCanon(item.op);
                if (shouldApply(item)) batch.push_back(std::move(item.op));
                break;
            }
        }
        flush();
    }

    bool idle() const { return m_queue.empty(); }
    // how many times the world was rebuilt (snapshot/reload): the session waits for this to go up
    uint64_t resets() const { return m_resets; }
    bool awaitingSnapshot() const { return m_awaitSnapshot; }
    size_t queued() const { return m_queue.size(); }
    // Client: objects with an edit of mine the host has not confirmed yet
    std::vector<uint64_t> pendingIds() const {
        std::vector<uint64_t> out;
        for (auto& [id, n] : m_pending) out.push_back(id);
        return out;
    }

    // Client: true once when it needs to ask the host for a snapshot.
    bool takeResyncRequest() { return std::exchange(m_resyncWanted, false); }

private:
    struct Item {
        enum Kind { Apply, Reset, End, Hash } kind;
        uint32_t origin = 0;
        Op op;
        uint64_t hash = 0;
    };

    bool shouldApply(Item const& item) {
        auto it = m_pending.find(item.op.id);
        bool mine = item.origin == m_myId;
        // a delete from someone else, or a correction from the host (origin 0): always wins
        if ((item.op.kind == 'R' && !mine) || item.origin == 0) {
            if (it != m_pending.end()) m_pending.erase(it);
            return true;
        }
        if (it == m_pending.end()) return true; // no pending local version: apply (including my own echo after a resync)
        if (mine && --it->second == 0) m_pending.erase(it);
        return false;
    }

    void requestResync() {
        if (m_host || m_resyncRequested) return;
        m_resyncRequested = true;
        m_resyncWanted = true;
    }

    void broadcastOps(uint32_t origin, std::vector<Op> const& ops) {
        sendOps(0, std::to_string(origin) + "\n", ops);
    }

    // A huge paste can be far bigger than one message may be: send it in pieces (same order)
    void sendOps(uint32_t to, std::string const& prefix, std::vector<Op> const& ops) {
        auto all = encodeOps(ops);
        for (auto chunk : splitChunks(all, kSnapshotChunk)) m_send(to, msg::Ops, prefix + std::string(chunk));
    }

    void updateCanon(Op const& op) {
        if (op.kind == 'R') eraseCanon(op.id);
        else setCanon(op.id, op.data);
    }
    void setCanon(uint64_t id, std::string data) {
        eraseCanon(id);
        m_hash += objectHash(id, data);
        m_canonBytes += data.size();
        m_canon.emplace(id, std::move(data));
    }
    void eraseCanon(uint64_t id) {
        if (auto it = m_canon.find(id); it != m_canon.end()) {
            m_hash -= objectHash(id, it->second);
            m_canonBytes -= it->second.size();
            m_canon.erase(it);
        }
    }

    SendFn m_send;
    AllowFn m_allow;
    bool m_host = false;
    uint32_t m_myId = 0;
    uint32_t m_counter = 0;
    std::unordered_map<uint64_t, std::string> m_canon;
    size_t m_canonBytes = 0;
    std::unordered_map<uint64_t, int> m_pending;
    std::deque<Item> m_queue;
    uint64_t m_hash = 0;
    bool m_resyncRequested = false;
    bool m_resyncWanted = false;
    bool m_awaitSnapshot = false;
    uint64_t m_resets = 0;
};

} // namespace lc
