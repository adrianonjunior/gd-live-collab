// Session: connects the GD editor (World) to the sync engine and the network.
//   session.cpp           lifecycle, network, reconnect, chat, history, permissions, host lock table
//   session_editor.cpp    the editor as a World: apply/rebuild, local edit detection, level settings
//   session_presence.cpp  cursors, ghosts, lock outlines, status line and chat feed in the editor
#pragma once
#include <Geode/Geode.hpp>

#include "net.hpp"
#include "sync.hpp"

#include <deque>
#include <memory>
#include <unordered_set>

namespace lc {

class Session : public cocos2d::CCObject, public World {
public:
    enum class Role { None, Host, Client };

    struct Player {
        std::string name;
        char state = 'E'; // E editing, T testing (editor playtest), J playing (Save and Play)
        int ping = -1;    // ms to the host (-1 = not measured yet; host = 0)
        int slot = 0;     // 0..4: which "next free" IDs this player gets (groups, items...)
        bool viewOnly = false;
    };
    struct ChatLine {
        uint32_t from;
        std::string name, text;
        int64_t time;
    };
    struct Event {
        uint32_t who;
        std::string name, verb; // verb with a {} for the count, or plain text
        int count;
        int64_t time;
    };

    static Session& get();

    bool active() const { return m_role != Role::None; }
    Role role() const { return m_role; }
    uint32_t myId() const { return m_engine ? m_engine->myId() : 0; }
    bool attached() const { return m_editor != nullptr; }

    // Host: needs an open editor.
    bool host(LevelEditorLayer* editor, uint16_t port, std::string name, std::string password, std::string& err);
    // Client: called outside the editor; opens (or reuses) the "Collab <host>" level when the snapshot arrives.
    void join(std::string address, uint16_t port, std::string name, std::string password);
    void leave(std::string const& reason = "");

    // Hooks
    void onEditorExit(); // the attached editor is leaving the stage (still alive right now)
    void onObjectRemoved(LevelEditorLayer* editor, GameObject* obj); // LevelEditorLayer::removeObject
    void prepareForPlay(); // "Save and Play": the room stays open while the player plays the saved version
    bool awayPlaying() const { return m_away; }
    void requestFullScan() { m_fullScan = true; }

    // "Next free" IDs: with friends in the room, each player only gets IDs of its own slot
    bool slotsActive() const { return active() && m_players.size() > 1; }
    int mySlot() const;

    std::map<uint32_t, Player> const& players() const { return m_players; }
    uint16_t port() const { return m_port; }
    bool reconnecting() const { return m_reconnecting; }
    bool viewOnly() const;

    // Chat / history
    void sendChat(std::string const& text);
    std::deque<ChatLine> const& chat() const { return m_chat; }
    int unreadChat() const { return m_unread; }
    void markChatRead() { m_unread = 0; }
    std::deque<Event> const& history() const { return m_history; }

    // Players tab actions
    bool jumpTo(uint32_t id); // moves the editor camera to that player's cursor (or ghost)
    void kick(uint32_t id);
    void setViewOnly(uint32_t id, bool viewOnly);

    std::string debugInfo() const;
    void testNetFault(bool freeze); // test mode: the connection dies (freeze = silently, else closed)
    std::string debugSettings() { return m_editor ? currentSettings() : ""; } // test: compared between players

    // World
    bool apply(Op const& op) override;
    bool applyBatch(std::vector<Op> const& ops) override;
    void beginRebuild() override;
    bool endRebuild() override;
    size_t count() const override { return m_byId.size(); }

    void update(float dt) override;

private:
    struct Fingerprint {
        float x = 0, y = 0, rx = 0, ry = 0, sx = 0, sy = 0;
        bool fx = false, fy = false;
        bool operator==(Fingerprint const&) const = default;
    };
    struct Tracked {
        uint64_t id;
        std::string str;
        Fingerprint fp;
    };
    struct Cursor {
        geode::Ref<cocos2d::CCLabelBMFont> label;
        cocos2d::CCPoint target;
    };
    struct Ghost {
        geode::Ref<SimplePlayer> node;
        cocos2d::CCPoint target;
        float rotation = 0, age = 99;
    };
    struct Client { // host: one connected player
        int peer;
        uint64_t token;
        int64_t lastSeen;
        float chatBudget = 5;
    };
    struct Departed { // host: who left recently, so a reconnect gets the same id back
        uint32_t id;
        Player player;
        int64_t until;
    };
    struct Saved { // client: my unconfirmed edits, re-applied after a reconnect
        uint64_t id;
        bool deleted;
        std::string str;
        bool mine; // created by me (may be re-created if the host lost it)
    };

    void start(Role role);
    void pollNet();
    void onHostMessage(int peer, NetEvent const& ev);
    void onHello(int peer, std::string_view data);
    void dropClient(uint32_t id, std::string const& why, bool remember);
    void onClientMessage(NetEvent const& ev);
    void sendEngine(uint32_t to, char type, std::string const& payload);
    void sendSnapshot(uint32_t clientId);
    void onSnapshotChunk(char type, std::string_view payload);
    void broadcastPeers();
    void openReceivedLevel(std::vector<Op> const& snapshot);
    void updateMyState();
    void updateNetwork(float dt);
    void startReconnect(std::string const& why);
    void rebaseAfterReconnect();

    // locks
    void setSelection(uint32_t who, std::vector<uint64_t> ids); // host
    void releaseLocks(uint32_t who);
    void sendMySelection(bool force);
    uint32_t lockOwner(uint64_t id) const;

    // chat / history
    void addChat(uint32_t from, std::string text);
    void addEvent(uint32_t who, std::string verb, int count = 1);
    void recordOps(uint32_t origin, std::string_view encoded);
    std::string nameOf(uint32_t id) const;

    // editor (session_editor.cpp)
    void attach(LevelEditorLayer* editor, bool reload);
    void detachEditor();
    void flushLocal();
    void scanLocal(float dt);
    void diffPointers(std::vector<Op>& ops, bool full = false);
    void check(GameObject* obj, Tracked& tr, std::vector<Op>& ops);
    void checkSettings(std::vector<Op>& ops);
    void track(GameObject* obj, uint64_t id, std::string str);
    void untrack(GameObject* obj);
    void removeFromEditor(GameObject* obj);
    bool createRun(std::vector<Op const*> const& run);
    void purgeUndo();
    std::vector<uint64_t> selectedIds();
    GameObject* entranceOf(GameObject* exit); // teleport exit -> its entrance (the one that is synced)
    std::string serialize(GameObject* obj);
    std::string currentSettings();
    bool applySettings(std::string const& data);
    static Fingerprint fingerprint(GameObject* obj);

    // presence (session_presence.cpp)
    void detachVisuals();
    void removePlayerVisuals(uint32_t id);
    void updateCursors(float dt);
    void setCursor(uint32_t id, float x, float y);
    void updateGhosts(float dt);
    void sendGhost(PlayerObject* player, float dt);
    void setGhost(uint32_t id, std::vector<int> const& v); // x y rot icon color1 color2
    void updateLocks(float dt);
    void updateStatus(float dt);
    void showChatLine(ChatLine const& line);

    Role m_role = Role::None;
    std::unique_ptr<Net> m_net;
    std::unique_ptr<SyncEngine> m_engine;
    std::string m_name, m_password, m_address;
    uint16_t m_port = 0;
    std::map<uint32_t, Player> m_players; // everyone, including me and the host
    char m_myState = 'E';

    // host
    std::map<int, uint32_t> m_peerToClient; // network peer -> player id (only after the Hello)
    std::map<uint32_t, Client> m_clients;
    std::map<uint64_t, Departed> m_departed; // by token
    uint32_t m_nextClient = 2;
    float m_hashTimer = 0, m_pingTimer = 0;
    std::unordered_map<uint64_t, uint32_t> m_lockOwner;

    // client
    bool m_welcomed = false;
    bool m_levelOpened = false;
    float m_joinTimer = 0;
    uint64_t m_token = 0;
    int64_t m_lastHostMessage = 0;
    bool m_reconnecting = false;
    int64_t m_reconnectStart = 0, m_reconnectNext = 0;
    std::vector<Saved> m_rebase;
    bool m_rebasePending = false;
    bool m_snapshotOpen = false; // receiving the chunks of a snapshot
    std::vector<Op> m_joinOps;   // first snapshot, gathered whole: GD loads the level natively from it

    // locks: what each other player is holding (and mine, as last sent)
    std::map<uint32_t, std::vector<uint64_t>> m_locks;
    std::vector<uint64_t> m_sentSelection;
    int64_t m_lastSelSend = 0;
    int64_t m_lastDeniedNotice = 0;

    // chat / history
    std::deque<ChatLine> m_chat;
    int m_unread = 0;
    std::deque<Event> m_history;
    std::string m_historySettings;

    // editor
    // Never retained: GD alone decides when an editor dies (its destructor clears GameManager's
    // current-layer pointers, so destroying an old editor late breaks the one on screen).
    // A watcher child tells us when it leaves the stage, while it is still alive.
    LevelEditorLayer* m_editor = nullptr;
    geode::Ref<cocos2d::CCNode> m_watch;
    // Objects we removed from this editor stay alive until GD destroys the editor: GD keeps raw pointers
    // to some of them (linked objects) and reads them when it creates the next one.
    geode::Ref<cocos2d::CCNode> m_keeper;
    bool m_editorLeft = false;
    bool m_playRequested = false; // clicked "Save and Play": leaving the editor does not close the room
    bool m_away = false;          // playing the level outside the editor
    float m_awayTimer = 0;
    int m_returnTries = 0;
    geode::Ref<GJGameLevel> m_awayLevel; // level being played (to return to its editor)
    geode::Ref<GJGameLevel> m_roomLevel; // the room level: only an editor of it gets attached
    uint64_t m_reloadUntilReset = 0;     // >0: level reloaded; do not scan until the engine rebuilds the world

    std::unordered_map<GameObject*, Tracked> m_byObj;
    std::unordered_map<uint64_t, geode::Ref<GameObject>> m_byId; // Ref: the address is not reused
    std::unordered_set<GameObject*> m_prevSel, m_dirty;
    // objects remote edits removed from the editor this frame (Ref: address valid until undo is purged)
    std::vector<geode::Ref<GameObject>> m_removedRemote;
    // objects GD removed this frame: alive until the frame ends (GD may still be using them)
    std::vector<geode::Ref<GameObject>> m_keepAlive;
    std::vector<uint64_t> m_localRemoved; // ids the player deleted (removeObject hook), sent as R
    bool m_applying = false;              // we are calling GD ourselves (remote edits)
    // rebuild: objects already in the editor, by content, waiting to be reused by the snapshot
    std::unordered_map<std::string, std::vector<geode::Ref<GameObject>>> m_pool;
    std::unordered_set<GameObject*> m_poolGone;
    bool m_rebuilding = false;
    size_t m_rbClaimed = 0, m_rbCreated = 0; // rebuild stats (log)
    std::vector<Op> m_deferred;                    // rebuild: what to create once the leftovers are gone
    std::unordered_map<uint64_t, size_t> m_deferredAt;
    unsigned m_autoCount = 0; // teleport exits in the editor (never tracked, see isAuto)
    std::unordered_map<GameObject*, GameObject*> m_exitOwner; // teleport exit -> entrance (cache)
    bool m_clearUndo = false;
    unsigned m_rr = 0;
    bool m_fullScan = false;
    float m_flushTimer = 1, m_selTimer = 0, m_settingsTimer = 0, m_diffTimer = 0;
    int m_settle = 0;
    std::string m_lastSettings;

    // presence
    std::map<uint32_t, Cursor> m_cursors;
    std::map<uint32_t, Ghost> m_ghosts;
    float m_ghostTimer = 0;
    cocos2d::CCPoint m_lastSentCursor{-1e9f, -1e9f};
    float m_cursorTimer = 0;
    geode::Ref<cocos2d::CCLabelBMFont> m_status;
    float m_statusTimer = 0;
    geode::Ref<cocos2d::CCDrawNode> m_lockDraw;
    float m_lockTimer = 0;
    geode::Ref<cocos2d::CCNode> m_feed; // last chat lines over the editor
};

} // namespace lc
