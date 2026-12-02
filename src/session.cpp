// Session lifecycle and network: hosting/joining, messages, reconnect, chat, history, permissions, locks.
#include "session.hpp"
#include "util.hpp"

#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/GJGameLoadingLayer.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/LocalLevelManager.hpp>

#include <random>
#include <set>

using namespace geode::prelude;
using namespace lc;

namespace {
constexpr float kHashInterval = 2.f;
constexpr float kPingInterval = 2.f;
constexpr int64_t kTimeoutMs = 20000;    // no message for this long = connection lost
constexpr int64_t kReconnectForMs = 60000;
constexpr int64_t kRejoinWindowMs = 5 * 60 * 1000;
constexpr int64_t kFrameBudgetMs = 10;   // time per frame for applying remote edits

uint64_t randomToken() {
    std::random_device rd;
    uint64_t t = (uint64_t(rd()) << 32) ^ rd();
    return t ? t : 1;
}

// Which level settings changed, in words (for the history)
std::string settingsChange(std::string_view before, std::string_view after) {
    static std::pair<char const*, char const*> const names[] = {
        {"kA2", "game mode"}, {"kA4", "speed"}, {"kA3", "mini"}, {"kA8", "dual"}, {"kA22", "platformer mode"},
        {"kA6", "background"}, {"kA7", "ground"}, {"kA25", "middleground"}, {"kA17", "ground line"}, {"kA18", "font"},
        {"kS38", "colors"}, {"kA13", "song offset"}, {"kA15", "fade in"}, {"kA16", "fade out"}, {"kA28", "mirror mode"},
        {"kA10", "2-player mode"}, {"kA11", "flip gravity"}, {"kA14", "guidelines"},
    };
    auto b = split(before, '\t'), a = split(after, '\t');
    std::vector<std::string> changed;
    if (b.size() == 4 && a.size() == 4 && (b[1] != a[1] || b[2] != a[2])) changed.push_back("the song");
    if (!b.empty() && !a.empty()) {
        for (auto& [key, name] : names)
            if (headerValue(b[0], key) != headerValue(a[0], key) && changed.size() < 3) changed.push_back(name);
    }
    if (changed.empty()) return "changed the level settings";
    std::string out = "changed the ";
    for (size_t i = 0; i < changed.size(); ++i) {
        auto& c = changed[i];
        out += i == 0 ? (c.starts_with("the ") ? c.substr(4) : c) : (i + 1 == changed.size() ? " and " : ", ") + c;
    }
    return out;
}
}

Session& Session::get() {
    static Session* s = [] { auto p = new Session(); p->retain(); return p; }();
    return *s;
}

// ---------------------------------------------------------------- lifecycle

void Session::start(Role role) {
    m_role = role;
    m_myState = 'E';
    m_engine = std::make_unique<SyncEngine>([this](uint32_t to, char type, std::string p) { sendEngine(to, type, p); });
    CCDirector::get()->getScheduler()->scheduleUpdateForTarget(this, 0, false);
}

bool Session::host(LevelEditorLayer* editor, uint16_t port, std::string name, std::string password, std::string& err) {
    if (!editor || !editor->m_editorUI) { err = "Open a level in the editor to host."; return false; }
    if (active()) { err = "You are already in a room."; return false; }
    auto net = std::make_unique<Net>();
    if (!net->startHost(port, err)) return false;

    m_net = std::move(net);
    m_name = sanitizeName(name);
    m_password = std::move(password);
    m_port = port;
    start(Role::Host);
    m_engine->startHost();
    // locked objects and view-only players: the host refuses those edits (and corrects the sender)
    m_engine->setAllow([this](uint32_t client, Op const& op) {
        auto p = m_players.find(client);
        if (p == m_players.end() || p->second.viewOnly) return false;
        if (op.kind == 'M' || op.kind == 'R') {
            auto owner = m_lockOwner.find(op.id);
            if (owner != m_lockOwner.end() && owner->second != client) return false;
        }
        return true;
    });
    m_players = {{SyncEngine::kHostId, {m_name, 'E', 0, 0, false}}};
    attach(editor, false);
    addEvent(SyncEngine::kHostId, "opened the room");
    return true;
}

void Session::join(std::string address, uint16_t port, std::string name, std::string password) {
    if (active()) return;
    m_name = sanitizeName(name);
    m_password = std::move(password);
    m_address = std::move(address);
    m_port = port;
    m_joinTimer = 0;
    m_token = 0;
    m_net = std::make_unique<Net>();
    m_net->startClient(m_address, port);
    start(Role::Client);
}

void Session::leave(std::string const& reason) {
    if (!active()) return;
    log::info("Live Collab: left the room ({})", reason.empty() ? "silent" : reason);
    CCDirector::get()->getScheduler()->unscheduleUpdateForTarget(this);
    if (m_net) {
        // the host says goodbye, so nobody tries to reconnect to a room that is gone
        if (m_role == Role::Host) for (auto& [id, c] : m_clients) m_net->send(c.peer, msg::Reject, "The host closed the room.");
        m_net->stop(m_role == Role::Host);
    }
    m_net.reset();
    detachEditor();
    m_engine.reset();
    m_peerToClient.clear();
    m_clients.clear();
    m_departed.clear();
    m_lockOwner.clear();
    m_locks.clear();
    m_sentSelection.clear();
    m_players.clear();
    m_chat.clear();
    m_unread = 0;
    m_history.clear();
    m_historySettings.clear();
    m_nextClient = 2;
    m_welcomed = m_levelOpened = m_snapshotOpen = false;
    m_reconnecting = m_rebasePending = false;
    m_rebase.clear();
    m_joinOps.clear();
    m_playRequested = m_away = m_editorLeft = false;
    m_awayLevel = nullptr;
    m_roomLevel = nullptr;
    m_reloadUntilReset = 0;
    m_lastSettings.clear();
    m_role = Role::None;
    if (!reason.empty()) notify(reason);
}

void Session::onEditorExit() {
    if (!m_editor) return;
    // the editor is still alive here: take our nodes and references out now (only our own nodes,
    // never the editor's direct children, which cocos is iterating right now)
    detachEditor();
    m_editorLeft = true;
}

std::string Session::debugInfo() const {
    int ghostsSeen = 0;
    for (auto& [id, g] : m_ghosts) ghostsSeen += g.age < 0.4f;
    size_t locks = 0;
    for (auto& [id, ids] : m_locks) locks += ids.size();
    return fmt::format("role={} editor={} away={} objs={} tracked={} canon={} queued={} players={} ghosts={} locks={} chat={} reconnecting={}",
                       int(m_role), m_editor ? "yes" : "no", m_away, m_editor ? m_editor->m_objects->count() : 0,
                       m_byId.size(), m_engine ? m_engine->objectCount() : 0, m_engine ? m_engine->queued() : 0,
                       m_players.size(), ghostsSeen, locks, m_chat.size(), m_reconnecting);
}

void Session::testNetFault(bool freeze) {
    if (!m_net) return;
    if (freeze) m_net->setTestFrozen(true);
    else if (m_role == Role::Client) startReconnect("test: connection killed");
}

int Session::mySlot() const {
    auto it = m_players.find(myId());
    return it == m_players.end() ? 0 : it->second.slot;
}

bool Session::viewOnly() const {
    auto it = m_players.find(myId());
    return it != m_players.end() && it->second.viewOnly;
}

void Session::prepareForPlay() {
    if (!m_editor) return;
    flushLocal(); // whatever was just edited goes out before the editor closes
    // nothing selected while away: others can edit those objects
    m_sentSelection.clear();
    if (m_role == Role::Host) releaseLocks(SyncEngine::kHostId);
    else if (m_net) m_net->send(Net::kHostPeer, msg::Select, "");
    m_playRequested = true;
    m_awayLevel = m_editor->m_level;
    m_returnTries = 0;
}

// ---------------------------------------------------------------- frame

void Session::update(float dt) {
    pollNet();
    if (!active()) return;
    updateNetwork(dt);
    if (!active()) return;
    if (m_role == Role::Client && !m_welcomed && !m_reconnecting && (m_joinTimer += dt) > 15.f) {
        leave();
        FLAlertLayer::create("Live Collab", "The host did not answer.\nAsk them to reopen GD (or update the mod) and try again.", "OK")->show();
        return;
    }

    // Left the editor (EditorWatch already detached us while it was still alive)
    if (std::exchange(m_editorLeft, false)) {
        if (m_playRequested) {
            m_playRequested = false;
            m_away = true;
            m_awayTimer = 0;
            log::info("Live Collab: playing the saved level; the room stays open");
        } else {
            leave(m_role == Role::Host ? "Room closed (you left the editor)" : "You left the room");
            return;
        }
    }
    // A (new) editor showed up and is on screen: first time for a client, or back from Save and Play
    if (!m_editor) {
        auto scene = CCDirector::get()->getRunningScene();
        auto fresh = scene && !typeinfo_cast<CCTransitionScene*>(scene) ? scene->getChildByType<LevelEditorLayer>(0) : nullptr;
        bool ready = fresh && fresh->m_editorUI && fresh->isRunning() &&
                     (!m_roomLevel || fresh->m_level == m_roomLevel.data()); // never another level of the player
        if (ready && (m_away || m_levelOpened)) {
            attach(fresh, m_away);
            m_away = false;
            m_awayLevel = nullptr;
        }
    }
    if (m_away) {
        auto scene = CCDirector::get()->getRunningScene();
        // GD's own loading screen (it takes the player back to the editor, over several frames on big
        // levels) is still a transition: interrupting it leaves the new editor half built
        bool settled = scene && !typeinfo_cast<CCTransitionScene*>(scene) && !scene->getChildByType<GJGameLoadingLayer>(0);
        if (auto pl = runningPlayLayer()) {
            m_awayTimer = 0;
            m_returnTries = 0;
            sendGhost(pl->m_player1, dt);
        } else if (settled && !scene->getChildByType<LevelEditorLayer>(0) && m_awayLevel && m_returnTries < 3) {
            // Left the level: GD goes to the menu or the level screen. In a room we go back to the
            // editor (wait for GD to finish its own scene change, or it overrides ours).
            if ((m_awayTimer += dt) > 0.3f) {
                m_awayTimer = 0;
                ++m_returnTries;
                log::info("Live Collab: returning to the room editor");
                CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, LevelEditorLayer::scene(m_awayLevel, false)));
            }
        } else if (settled && (m_awayTimer += dt) > 8.f) {
            leave(m_role == Role::Host ? "Room closed (you left the level)" : "You left the room");
            return;
        }
    }
    updateMyState();

    if (m_editor) {
        // playtest: physics moves objects -> do not scan, and hold remote edits until it stops
        if (m_editor->m_playbackMode != PlaybackMode::Not) m_settle = 3;
        else if (m_settle > 0) --m_settle;

        // reloading: waiting for the room's snapshot, or rebuilding the level from it (no local scanning meanwhile)
        auto reloading = [&] { return (m_reloadUntilReset && m_engine->resets() < m_reloadUntilReset) || m_rebuilding; };
        if (m_settle == 0) {
            if (!reloading() && !m_engine->idle()) {
                // record local creates/deletes first, so remote edits never meet a stale object
                std::vector<Op> ops;
                diffPointers(ops);
                m_engine->localOps(std::move(ops));
            }
            auto t0 = nowMs();
            do m_engine->process(*this, 2000);
            while (!m_engine->idle() && nowMs() - t0 < kFrameBudgetMs);
            purgeUndo();
            if (!reloading()) m_reloadUntilReset = 0;
            bool settled = !reloading() && m_engine->idle() && !m_engine->awaitingSnapshot();
            if (settled && m_rebasePending) rebaseAfterReconnect();
            if (settled) scanLocal(dt);
        }
        updateCursors(dt);
        updateGhosts(dt);
        updateLocks(dt);
        updateStatus(dt);
    }
    m_keepAlive.clear();

    if (m_role == Role::Client && m_net && m_welcomed && !m_reconnecting && m_engine->takeResyncRequest()) {
        log::warn("Live Collab: state diverged, asking the host for a resync");
        m_net->send(Net::kHostPeer, msg::Resync, "");
    }
}

void Session::updateNetwork(float dt) {
    auto now = nowMs();
    if (m_role == Role::Host) {
        for (auto it = m_departed.begin(); it != m_departed.end();) it = it->second.until < now ? m_departed.erase(it) : std::next(it);
        std::vector<uint32_t> dead;
        for (auto& [id, c] : m_clients) {
            c.chatBudget = std::min(5.f, c.chatBudget + dt / 0.6f);
            if (now - c.lastSeen > kTimeoutMs) dead.push_back(id);
        }
        for (auto id : dead) {
            m_net->close(m_clients[id].peer);
            dropClient(id, "lost connection", true);
        }
        if (m_clients.empty()) return;
        if ((m_hashTimer += dt) >= kHashInterval) {
            m_hashTimer = 0;
            sendEngine(0, msg::Hash, std::to_string(m_engine->hash()));
        }
        if ((m_pingTimer += dt) >= kPingInterval) {
            m_pingTimer = 0;
            sendEngine(0, msg::Ping, std::to_string(now));
            broadcastPeers(); // carries the pings from the previous round
        }
        return;
    }
    if (m_reconnecting) {
        if (now - m_reconnectStart > kReconnectForMs) {
            auto host = nameOf(SyncEngine::kHostId);
            leave("Lost connection to the host. Your copy stays in your levels as \"Collab " + host + "\".");
            return;
        }
        if (!m_net && now >= m_reconnectNext) {
            log::info("Live Collab: reconnecting to {}:{}", m_address, m_port);
            m_net = std::make_unique<Net>();
            m_net->startClient(m_address, m_port);
            m_reconnectNext = now + 3000;
        }
        return;
    }
    // the host pings every 2 s: a long silence means the connection died without closing
    if (m_welcomed && m_lastHostMessage && now - m_lastHostMessage > kTimeoutMs) startReconnect("the host stopped answering");
}

void Session::updateMyState() {
    char state = m_away ? 'J' : (m_editor && m_editor->m_playbackMode != PlaybackMode::Not) ? 'T' : 'E';
    if (state == m_myState || !m_engine || !myId()) return;
    m_myState = state;
    if (auto it = m_players.find(myId()); it != m_players.end()) it->second.state = state;
    if (m_role == Role::Client) { if (m_net) m_net->send(Net::kHostPeer, msg::State, std::string(1, state)); }
    else broadcastPeers();
}

// ---------------------------------------------------------------- network

void Session::sendEngine(uint32_t to, char type, std::string const& payload) {
    // host: every edit the room accepts passes here once (broadcast), which is what the history shows
    if (m_role == Role::Host && type == msg::Ops && to == 0) {
        auto nl = payload.find('\n');
        uint32_t origin;
        if (nl != std::string::npos && parseNum(std::string_view(payload).substr(0, nl), origin))
            recordOps(origin, std::string_view(payload).substr(nl + 1));
    }
    if (!m_net) return;
    if (m_role == Role::Client) {
        if (!m_reconnecting) m_net->send(Net::kHostPeer, type, payload);
        return;
    }
    if (to != 0) {
        if (auto it = m_clients.find(to); it != m_clients.end()) m_net->send(it->second.peer, type, payload);
        return;
    }
    for (auto& [id, c] : m_clients) m_net->send(c.peer, type, payload);
}

void Session::pollNet() {
    if (!m_net) return;
    auto net = m_net.get();
    auto events = net->poll();
    for (auto& ev : events) {
        if (!active() || m_net.get() != net) return; // left, or the connection was replaced during the loop
        if (m_role == Role::Host) onHostMessage(ev.peer, ev);
        else onClientMessage(ev);
    }
}

void Session::onHostMessage(int peer, NetEvent const& ev) {
    auto known = m_peerToClient.find(peer);
    if (ev.kind == NetEvent::Connected) return; // wait for the Hello
    if (ev.kind == NetEvent::Closed) {
        if (known == m_peerToClient.end()) return;
        log::info("Live Collab: connection of {} closed: {}", nameOf(known->second), ev.data);
        dropClient(known->second, "left", true);
        return;
    }
    if (known == m_peerToClient.end()) {
        if (ev.type == msg::Hello) onHello(peer, ev.data);
        else m_net->closeAfterFlush(peer);
        return;
    }

    uint32_t id = known->second;
    auto& client = m_clients[id];
    client.lastSeen = nowMs();
    auto reject = [&](std::string why) {
        m_net->send(peer, msg::Reject, why);
        m_net->closeAfterFlush(peer);
        dropClient(id, "was disconnected (" + why + ")", false);
    };
    switch (ev.type) {
    case msg::Ops: {
        std::vector<Op> ops;
        if (!decodeOps(ev.data, ops)) {
            log::warn("Live Collab: invalid data from {}, disconnecting", m_players[id].name);
            return reject("Invalid data");
        }
        m_engine->clientOps(id, std::move(ops));
        break;
    }
    case msg::Resync:
        sendSnapshot(id);
        break;
    case msg::State:
        if (ev.data.size() == 1 && std::string_view("ETJ").find(ev.data[0]) != std::string_view::npos) {
            m_players[id].state = ev.data[0];
            if (ev.data[0] == 'J') {
                releaseLocks(id); // playing the level: not editing anything
                if (auto c = m_cursors.find(id); c != m_cursors.end()) c->second.label->setVisible(false);
            }
            broadcastPeers();
        }
        break;
    case msg::Ping: {
        int64_t sent;
        if (parseNum(ev.data, sent)) m_players[id].ping = int(std::clamp<int64_t>(nowMs() - sent, 0, 99999));
        break;
    }
    case msg::Cursor: {
        auto p = split(ev.data, ' ');
        int x, y;
        if (p.size() != 2 || !parseNum(p[0], x) || !parseNum(p[1], y)) break;
        setCursor(id, x, y);
        auto relay = std::to_string(id) + " " + std::string(ev.data);
        for (auto& [other, c] : m_clients) if (other != id) m_net->send(c.peer, msg::Cursor, relay);
        break;
    }
    case msg::Ghost: {
        std::vector<int> v;
        if (!parseInts(ev.data, v, 6)) break;
        setGhost(id, v);
        auto relay = std::to_string(id) + " " + std::string(ev.data);
        for (auto& [other, c] : m_clients) if (other != id) m_net->send(c.peer, msg::Ghost, relay);
        break;
    }
    case msg::Chat: {
        auto text = sanitizeChat(ev.data);
        if (text.empty() || client.chatBudget < 1) break; // at most ~5 messages in a burst
        client.chatBudget -= 1;
        addChat(id, text);
        auto relay = std::to_string(id) + " " + text;
        for (auto& [other, c] : m_clients) if (other != id) m_net->send(c.peer, msg::Chat, relay);
        break;
    }
    case msg::Select: {
        std::vector<uint64_t> ids;
        if (parseIds(ev.data, ids, kMaxLocks)) setSelection(id, std::move(ids));
        break;
    }
    default: break;
    }
}

void Session::onHello(int peer, std::string_view data) {
    auto reject = [&](std::string why) {
        m_net->send(peer, msg::Reject, why);
        m_net->closeAfterFlush(peer);
    };
    auto parts = split(data, '\n');
    uint32_t proto = 0;
    if (parts.size() < 3 || !parseNum(parts[0], proto)) return reject("Invalid connection");
    if (proto != kProtoVersion) return reject("Your Live Collab version differs from the host's. Everyone needs the same version.");
    if (parts[2] != m_password) return reject("Wrong password");
    uint64_t token = 0;
    if (parts.size() >= 4 && !parts[3].empty()) parseNum(parts[3], token, 16);

    // A reconnect gets its old id back (same color, slot, objects), even if the old connection is still open
    uint32_t id = 0;
    Player player;
    if (token) {
        for (auto& [cid, c] : m_clients) if (c.token == token) id = cid;
        if (id) {
            m_peerToClient.erase(m_clients[id].peer);
            m_net->close(m_clients[id].peer);
            player = m_players[id];
        } else if (auto d = m_departed.find(token); d != m_departed.end()) {
            if (m_players.size() >= kMaxPlayers) return reject("Room is full (max 5 players)");
            id = d->second.id;
            player = d->second.player;
            m_departed.erase(d);
        }
    }
    bool rejoin = id != 0;
    if (!rejoin) {
        if (m_players.size() >= kMaxPlayers) return reject("Room is full (max 5 players)");
        id = m_nextClient++;
        token = randomToken();
        std::set<int> used;
        for (auto& [pid, p] : m_players) used.insert(p.slot);
        while (used.contains(player.slot)) ++player.slot;
    }
    player.name = sanitizeName(parts[1]);
    player.state = 'E';
    player.ping = -1;
    m_players[id] = player;
    m_peerToClient[peer] = id;
    m_clients[id] = {peer, token, nowMs()};
    m_net->send(peer, msg::Welcome, fmt::format("{} {} {:x}", id, player.slot, token));
    broadcastPeers();
    sendSnapshot(id);
    for (auto& [who, ids] : m_locks) if (who != id && !ids.empty()) m_net->send(peer, msg::Select, std::to_string(who) + " " + encodeIds(ids));
    log::info("Live Collab: {} {} (id {}), snapshot with {} objects", player.name, rejoin ? "reconnected" : "joined", id, m_engine->objectCount());
    notify(player.name + (rejoin ? " reconnected" : " joined"), NotificationIcon::Success);
    addEvent(id, rejoin ? "reconnected" : "joined");
}

void Session::dropClient(uint32_t id, std::string const& why, bool remember) {
    auto c = m_clients.find(id);
    if (c == m_clients.end()) return;
    m_peerToClient.erase(c->second.peer);
    if (remember) m_departed[c->second.token] = {id, m_players[id], nowMs() + kRejoinWindowMs};
    m_clients.erase(c);
    releaseLocks(id);
    auto name = m_players[id].name;
    log::info("Live Collab: {} {}", name, why);
    notify(name + " " + why);
    addEvent(id, why);
    m_players.erase(id);
    removePlayerVisuals(id);
    broadcastPeers();
}

void Session::kick(uint32_t id) {
    if (m_role != Role::Host || !m_clients.contains(id)) return;
    int peer = m_clients[id].peer;
    m_net->send(peer, msg::Reject, "The host removed you from the room.");
    m_net->closeAfterFlush(peer);
    dropClient(id, "was removed by the host", false);
}

void Session::setViewOnly(uint32_t id, bool viewOnly) {
    if (m_role != Role::Host || id == SyncEngine::kHostId) return;
    auto p = m_players.find(id);
    if (p == m_players.end() || p->second.viewOnly == viewOnly) return;
    p->second.viewOnly = viewOnly;
    if (viewOnly) releaseLocks(id);
    addEvent(id, viewOnly ? "is now view-only" : "can edit again");
    broadcastPeers();
}

void Session::onClientMessage(NetEvent const& ev) {
    switch (ev.kind) {
    case NetEvent::Connected:
        m_net->send(Net::kHostPeer, msg::Hello, fmt::format("{}\n{}\n{}\n{}", kProtoVersion, m_name, m_password, m_token ? fmt::format("{:x}", m_token) : ""));
        return;
    case NetEvent::Closed:
        if (m_reconnecting) { m_net.reset(); return; } // try again in a moment
        if (!m_welcomed) {
            auto why = ev.data;
            leave();
            FLAlertLayer::create("Live Collab", why, "OK")->show();
        } else {
            startReconnect(ev.data);
        }
        return;
    case NetEvent::Message: break;
    }
    m_lastHostMessage = nowMs();

    switch (ev.type) {
    case msg::Reject: { // refused, kicked or room closed: never reconnect after this
        auto why = ev.data;
        log::info("Live Collab: the host ended the connection: {}", why);
        leave();
        FLAlertLayer::create("Live Collab", why, "OK")->show();
        return;
    }
    case msg::Welcome: {
        auto f = split(ev.data, ' ');
        uint32_t id;
        int slot;
        uint64_t token;
        if (f.size() != 3 || !parseNum(f[0], id) || id < 2 || !parseNum(f[1], slot) || !parseNum(f[2], token, 16))
            return leave("Invalid reply from host");
        m_token = token;
        if (!m_welcomed) {
            m_welcomed = true;
            m_engine->startClient(id);
            return;
        }
        // reconnected: keep my unconfirmed edits, rebuild from the room, then re-apply them
        bool sameId = id == myId();
        if (m_editor) {
            if (m_engine->idle() && !m_reloadUntilReset) flushLocal();
            m_rebase.clear();
            for (auto pid : m_engine->pendingIds()) {
                if (pid == kSettingsId) { m_rebase.push_back({pid, false, m_lastSettings, true}); continue; }
                auto it = m_byId.find(pid);
                bool mine = creatorOf(pid) == myId();
                if (it == m_byId.end()) m_rebase.push_back({pid, true, {}, mine});
                else m_rebase.push_back({pid, false, m_byObj[it->second.data()].str, mine});
            }
            m_rebasePending = !m_rebase.empty();
            m_reloadUntilReset = m_engine->resets() + 1;
        }
        if (!sameId) m_engine->startClient(id);
        m_engine->clientReload(); // the host sends the snapshot on its own after a Hello
        m_reconnecting = false;
        m_locks.clear();
        log::info("Live Collab: reconnected (id {}, {} unconfirmed edits)", id, m_rebase.size());
        notify("Reconnected to the room", NotificationIcon::Success);
        return;
    }
    case msg::Peers: {
        bool wasViewOnly = viewOnly();
        m_players.clear();
        for (auto line : split(ev.data, '\n')) {
            auto f = split(line, ' ');
            uint32_t id;
            int ping, slot;
            if (f.size() < 6 || !parseNum(f[0], id) || f[1].size() != 1 || !parseNum(f[2], ping) || !parseNum(f[3], slot) || f[4].empty()) continue;
            auto nameStart = f[0].size() + f[1].size() + f[2].size() + f[3].size() + f[4].size() + 5;
            m_players[id] = {sanitizeName(line.substr(nameStart)), f[1][0], ping, slot, f[4] == "v"};
        }
        for (auto it = m_cursors.begin(); it != m_cursors.end();) {
            if (m_players.contains(it->first)) { ++it; continue; }
            it->second.label->removeFromParent();
            it = m_cursors.erase(it);
        }
        for (auto it = m_ghosts.begin(); it != m_ghosts.end();) {
            if (m_players.contains(it->first)) { ++it; continue; }
            it->second.node->removeFromParent();
            it = m_ghosts.erase(it);
        }
        for (auto it = m_locks.begin(); it != m_locks.end();) it = m_players.contains(it->first) ? std::next(it) : m_locks.erase(it);
        for (auto& [id, c] : m_cursors) c.label->setVisible(m_players[id].state != 'J');
        if (viewOnly() != wasViewOnly) {
            notify(viewOnly() ? "The host made you view-only: your edits will not be kept" : "The host let you edit again");
            m_sentSelection.clear();
        }
        return;
    }
    case msg::Snapshot:
    case msg::SnapshotMore:
        onSnapshotChunk(ev.type, ev.data);
        return;
    case msg::Ops: {
        auto nl = ev.data.find('\n');
        uint32_t origin;
        std::vector<Op> ops;
        if (nl == std::string::npos || !parseNum(std::string_view(ev.data).substr(0, nl), origin) ||
            !decodeOps(std::string_view(ev.data).substr(nl + 1), ops))
            return leave("Invalid data from host");
        if (origin != 0) recordOps(origin, std::string_view(ev.data).substr(nl + 1));
        m_engine->hostOps(origin, std::move(ops));
        return;
    }
    case msg::Hash: {
        uint64_t h;
        if (parseNum(ev.data, h)) m_engine->hostHash(h);
        return;
    }
    case msg::Ping:
        m_net->send(Net::kHostPeer, msg::Ping, ev.data); // echo: the host measures the round trip
        return;
    case msg::Cursor: {
        auto p = split(ev.data, ' ');
        uint32_t id;
        int x, y;
        if (p.size() == 3 && parseNum(p[0], id) && parseNum(p[1], x) && parseNum(p[2], y)) setCursor(id, x, y);
        return;
    }
    case msg::Ghost: {
        std::vector<int> v;
        if (parseInts(ev.data, v, 7) && v[0] > 0) setGhost(static_cast<uint32_t>(v[0]), {v.begin() + 1, v.end()});
        return;
    }
    case msg::Chat: {
        auto sp = ev.data.find(' ');
        uint32_t from;
        if (sp == std::string::npos || !parseNum(std::string_view(ev.data).substr(0, sp), from)) return;
        auto text = sanitizeChat(std::string_view(ev.data).substr(sp + 1));
        if (!text.empty()) addChat(from, text);
        return;
    }
    case msg::Select: {
        auto sp = ev.data.find(' ');
        uint32_t who;
        std::vector<uint64_t> ids;
        auto head = std::string_view(ev.data).substr(0, sp);
        auto rest = sp == std::string::npos ? std::string_view() : std::string_view(ev.data).substr(sp + 1);
        if (!parseNum(head, who) || who == myId() || !parseIds(rest, ids, kMaxLocks)) return;
        std::sort(ids.begin(), ids.end());
        if (ids.empty()) m_locks.erase(who);
        else m_locks[who] = std::move(ids);
        return;
    }
    case msg::Denied: {
        std::vector<uint64_t> ids;
        if (!parseIds(ev.data, ids, kMaxLocks) || !m_editor) return;
        for (auto id : ids) {
            auto it = m_byId.find(id);
            if (it != m_byId.end() && it->second->m_isSelected) m_editor->m_editorUI->deselectObject(it->second);
        }
        m_sentSelection.clear();
        if (nowMs() - m_lastDeniedNotice > 3000) {
            m_lastDeniedNotice = nowMs();
            notify("Someone else is editing that object");
        }
        return;
    }
    default: return;
    }
}

void Session::startReconnect(std::string const& why) {
    log::warn("Live Collab: connection lost ({}), reconnecting", why);
    m_reconnecting = true;
    m_reconnectStart = nowMs();
    m_reconnectNext = m_reconnectStart + 1000;
    m_net.reset();
    m_locks.clear();
    notify("Connection lost, reconnecting...", NotificationIcon::Loading);
}

// After a reconnect the level was rebuilt from the room: put back my edits the host never confirmed
void Session::rebaseAfterReconnect() {
    m_rebasePending = false;
    std::vector<Op> ops;
    for (auto& s : m_rebase) {
        if (s.id == kSettingsId) {
            if (s.str != m_lastSettings && applySettings(s.str)) ops.push_back({'S', kSettingsId, m_lastSettings});
            continue;
        }
        auto it = m_byId.find(s.id);
        if (s.deleted) {
            if (it != m_byId.end()) {
                apply({'R', s.id, {}});
                ops.push_back({'R', s.id, {}});
            }
            continue;
        }
        if (it != m_byId.end()) {
            if (m_byObj[it->second.data()].str != s.str) {
                apply({'M', s.id, s.str});
                ops.push_back({'M', s.id, s.str});
            }
            continue;
        }
        if (!s.mine) continue; // someone deleted it meanwhile: delete wins
        uint64_t id = creatorOf(s.id) == myId() ? s.id : m_engine->newId();
        apply({'A', id, s.str});
        ops.push_back({'A', id, s.str});
    }
    log::info("Live Collab: re-applied {} of {} unconfirmed edits after reconnecting", ops.size(), m_rebase.size());
    if (!ops.empty()) notify(fmt::format("Kept {} edit(s) you made while disconnected", ops.size()), NotificationIcon::Success);
    m_rebase.clear();
    m_engine->localOps(std::move(ops));
}

void Session::broadcastPeers() {
    std::string out;
    for (auto& [id, p] : m_players) out += fmt::format("{} {} {} {} {} {}\n", id, p.state, p.ping, p.slot, p.viewOnly ? "v" : "-", p.name);
    for (auto& [id, c] : m_clients) m_net->send(c.peer, msg::Peers, out);
}

// The whole level from the canon (works even with the host away playing), in compressed chunks:
// big levels are tens of MB of text, far more than one message should carry.
void Session::sendSnapshot(uint32_t clientId) {
    auto t0 = nowMs();
    std::vector<uint64_t> order;
    if (m_editor && !m_rebuilding) {
        order.reserve(m_editor->m_objects->count());
        for (auto obj : CCArrayExt<GameObject*>(m_editor->m_objects))
            if (auto it = m_byObj.find(obj); it != m_byObj.end()) order.push_back(it->second.id);
    }
    auto all = m_engine->snapshotOps(m_editor ? &order : nullptr);
    auto chunks = splitChunks(all, kSnapshotChunk);
    size_t sent = 0;
    for (size_t i = 0; i < chunks.size(); ++i) {
        auto payload = (i + 1 == chunks.size() ? "1" : "0") + ZipUtils::compressString(std::string(chunks[i]), false, 1, 0);
        sent += payload.size();
        sendEngine(clientId, i == 0 ? msg::Snapshot : msg::SnapshotMore, payload);
    }
    log::info("Live Collab: snapshot for {}: {} objects, {} KB -> {} KB in {} chunk(s), {} ms", clientId,
              m_engine->objectCount(), all.size() / 1024, sent / 1024, chunks.size(), nowMs() - t0);
}

void Session::onSnapshotChunk(char type, std::string_view payload) {
    bool first = type == msg::Snapshot;
    if (payload.empty()) return leave("Invalid snapshot from host");
    if (!first && !m_snapshotOpen) return; // continuation of a snapshot we did not start
    auto raw = ZipUtils::decompressString(std::string(payload.substr(1)), false, 0);
    std::vector<Op> ops;
    if ((raw.empty() && payload.size() > 1) || !decodeOps(raw, ops)) return leave("Invalid snapshot from host");
    bool last = payload[0] == '1';
    m_snapshotOpen = !last;
    if (!m_levelOpened) {
        // first time: gather the whole level and let GD load it the normal way (fast, and exactly like
        // opening a level); the engine then only recognizes the objects that are already there
        if (first) {
            m_joinOps.clear();
            log::info("Live Collab: receiving the level from the host");
            notify("Receiving the level from the host...", NotificationIcon::Loading);
        }
        std::move(ops.begin(), ops.end(), std::back_inserter(m_joinOps));
        if (last) {
            openReceivedLevel(m_joinOps);
            m_engine->hostSnapshot(std::move(m_joinOps), true, true);
            m_joinOps.clear();
        }
        return;
    }
    m_engine->hostSnapshot(std::move(ops), first, last);
}

void Session::openReceivedLevel(std::vector<Op> const& snapshot) {
    m_levelOpened = true;
    std::string header;
    std::vector<std::string_view> song;
    for (auto& op : snapshot) {
        if (op.kind != 'S') continue;
        auto parts = split(op.data, '\t');
        header = std::string(parts[0]);
        song = {parts[1], parts[2], parts[3]};
        m_historySettings = op.data;
    }

    auto name = "Collab " + nameOf(SyncEngine::kHostId);
    // Rejoining the same room reuses its copy (the snapshot replaces the content) instead of
    // creating a new level on every connection
    GJGameLevel* level = nullptr;
    for (auto lvl : CCArrayExt<GJGameLevel*>(LocalLevelManager::get()->m_localLevels))
        if (lvl->m_levelName == name) { level = lvl; break; }
    if (!level) {
        level = GameLevelManager::get()->createNewLevel();
        level->m_levelName = name;
    }
    if (song.size() == 3) {
        auto ids = split(song[0], ',');
        int songID = 0, track = 0;
        if (ids.size() == 2 && parseNum(ids[0], songID) && parseNum(ids[1], track)) {
            level->m_songID = songID;
            level->m_audioTrack = track;
        }
        level->m_songIDs = std::string(song[1]);
        level->m_sfxIDs = std::string(song[2]);
    }
    m_roomLevel = level;
    std::string full = header + ";";
    size_t bytes = full.size();
    for (auto& op : snapshot) if (op.kind == 'A') bytes += op.data.size() + 1;
    full.reserve(bytes);
    for (auto& op : snapshot) if (op.kind == 'A') full.append(op.data).push_back(';');
    level->m_levelString = ZipUtils::compressString(full, false, 0, 0);
    log::info("Live Collab: level received ({} objects, {} KB)", snapshot.size() - 1, bytes / 1024);
    CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, LevelEditorLayer::scene(level, false)));
}

// ---------------------------------------------------------------- locks
//
// Whatever a player has selected is theirs until they deselect it: the others see a colored outline,
// cannot select it, and the host refuses their edits to it. The host keeps the table.

uint32_t Session::lockOwner(uint64_t id) const {
    if (m_role == Role::Host) {
        auto it = m_lockOwner.find(id);
        return it == m_lockOwner.end() ? 0 : it->second;
    }
    for (auto& [who, ids] : m_locks)
        if (who != myId() && std::binary_search(ids.begin(), ids.end(), id)) return who;
    return 0;
}

void Session::setSelection(uint32_t who, std::vector<uint64_t> ids) {
    for (auto id : m_locks[who]) if (auto it = m_lockOwner.find(id); it != m_lockOwner.end() && it->second == who) m_lockOwner.erase(it);
    std::vector<uint64_t> granted, denied;
    bool canEdit = m_players.contains(who) && !m_players[who].viewOnly;
    for (auto id : ids) {
        if (!canEdit) break;
        auto it = m_lockOwner.find(id);
        if (it != m_lockOwner.end() && it->second != who) denied.push_back(id);
        else {
            m_lockOwner[id] = who;
            granted.push_back(id);
        }
    }
    std::sort(granted.begin(), granted.end());
    auto relay = std::to_string(who) + (granted.empty() ? "" : " " + encodeIds(granted));
    if (granted.empty()) m_locks.erase(who);
    else m_locks[who] = std::move(granted);
    for (auto& [id, c] : m_clients) if (id != who) m_net->send(c.peer, msg::Select, relay);
    if (!denied.empty() && who != SyncEngine::kHostId) {
        if (auto c = m_clients.find(who); c != m_clients.end()) m_net->send(c->second.peer, msg::Denied, encodeIds(denied));
    }
}

void Session::releaseLocks(uint32_t who) {
    if (m_role == Role::Host) setSelection(who, {});
    else m_locks.erase(who);
}

void Session::sendMySelection(bool force) {
    if (!m_editor || viewOnly() || (m_role == Role::Client && (!m_net || m_reconnecting || !m_welcomed))) return;
    auto ids = selectedIds();
    // objects someone else holds: deselect right away (no round trip)
    std::vector<uint64_t> mine;
    uint32_t blocker = 0;
    for (auto id : ids) {
        if (auto owner = lockOwner(id); owner && owner != myId()) {
            blocker = owner;
            if (auto it = m_byId.find(id); it != m_byId.end()) m_editor->m_editorUI->deselectObject(it->second);
            continue;
        }
        mine.push_back(id);
    }
    if (blocker && nowMs() - m_lastDeniedNotice > 3000) {
        m_lastDeniedNotice = nowMs();
        notify(nameOf(blocker) + " is editing that object");
    }
    if (mine == m_sentSelection) return;
    if (!force && nowMs() - m_lastSelSend < 100) return;
    m_lastSelSend = nowMs();
    m_sentSelection = mine;
    if (m_role == Role::Host) setSelection(SyncEngine::kHostId, std::move(mine));
    else m_net->send(Net::kHostPeer, msg::Select, encodeIds(mine));
}

// ---------------------------------------------------------------- chat / history

std::string Session::nameOf(uint32_t id) const {
    auto it = m_players.find(id);
    return it != m_players.end() ? it->second.name : id == SyncEngine::kHostId ? std::string("host") : std::string("someone");
}

void Session::sendChat(std::string const& raw) {
    auto text = sanitizeChat(raw);
    if (text.empty() || !active()) return;
    if (m_role == Role::Host) {
        addChat(SyncEngine::kHostId, text);
        for (auto& [id, c] : m_clients) m_net->send(c.peer, msg::Chat, "1 " + text);
        return;
    }
    if (!m_net || m_reconnecting || !m_welcomed) return notify("Not connected to the room right now");
    m_net->send(Net::kHostPeer, msg::Chat, text);
    addChat(myId(), text);
}

void Session::addChat(uint32_t from, std::string text) {
    ChatLine line{from, nameOf(from), std::move(text), nowMs()};
    if (from != myId()) {
        ++m_unread;
        if (!m_editor) notify(line.name + ": " + line.text);
    }
    if (m_editor) showChatLine(line);
    m_chat.push_back(std::move(line));
    while (m_chat.size() > 100) m_chat.pop_front();
}

void Session::addEvent(uint32_t who, std::string verb, int count) {
    auto now = nowMs();
    // counted actions of the same player in the last ~20 s become one line ("Ana created 40 objects")
    if (verb.find("{}") != std::string::npos) {
        int looked = 0;
        for (auto it = m_history.rbegin(); it != m_history.rend() && looked < 10 && now - it->time < 20000; ++it, ++looked) {
            if (it->who != who || it->verb != verb) continue;
            Event merged = *it;
            merged.count += count;
            merged.time = now;
            m_history.erase(std::next(it).base());
            m_history.push_back(std::move(merged));
            return;
        }
    }
    m_history.push_back({who, nameOf(who), std::move(verb), count, now});
    while (m_history.size() > 200) m_history.pop_front();
}

void Session::recordOps(uint32_t origin, std::string_view encoded) {
    int added = 0, removed = 0, edited = 0;
    for (auto line : split(encoded, '\n')) {
        if (line.size() < 3) continue;
        switch (line[0]) {
        case 'A': ++added; break;
        case 'R': ++removed; break;
        case 'M': ++edited; break;
        case 'S': {
            auto sp = line.find(' ', 2);
            if (sp == std::string_view::npos) break;
            auto data = line.substr(sp + 1);
            if (!m_historySettings.empty() && data != m_historySettings) addEvent(origin, settingsChange(m_historySettings, data));
            m_historySettings = std::string(data);
            break;
        }
        }
    }
    if (added) addEvent(origin, "created {} objects", added);
    if (removed) addEvent(origin, "deleted {} objects", removed);
    if (edited) addEvent(origin, "edited {} objects", edited);
}
