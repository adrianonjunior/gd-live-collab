// Session: connects the GD editor (World) to the sync engine and the network.
#pragma once
#include <Geode/Geode.hpp>

#include "net.hpp"
#include "sync.hpp"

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
    };

    static Session& get();

    bool active() const { return m_role != Role::None; }
    Role role() const { return m_role; }
    uint32_t myId() const { return m_engine ? m_engine->myId() : 0; }

    // Host: needs an open editor.
    bool host(LevelEditorLayer* editor, uint16_t port, std::string name, std::string password, std::string& err);
    // Client: called outside the editor; opens (or reuses) the "Collab <host>" level when the snapshot arrives.
    void join(std::string address, uint16_t port, std::string name, std::string password);
    void leave(std::string const& reason = "");

    // Hooks
    void onEditorExit(); // the attached editor is leaving the stage (still alive right now)
    void prepareForPlay(); // "Save and Play": the room stays open while the player plays the saved version
    bool awayPlaying() const { return m_away; }

    std::map<uint32_t, Player> const& players() const { return m_players; }
    uint16_t port() const { return m_port; }
    void requestFullScan() { m_fullScan = true; }
    std::string debugInfo() const;
    std::string debugSettings() { return m_editor ? currentSettings() : ""; } // test: compared between players

    // World
    bool apply(Op const& op) override;
    void clearAll() override;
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

    void start(Role role);
    void pollNet();
    void onHostMessage(int peer, NetEvent const& ev);
    void onClientMessage(NetEvent const& ev);
    void sendEngine(uint32_t to, char type, std::string const& payload);
    void sendSnapshot(uint32_t clientId);
    void broadcastPeers();
    void removePlayerVisuals(uint32_t id);
    void openReceivedLevel(std::vector<Op> const& snapshot);
    void updateMyState();

    void attach(LevelEditorLayer* editor, bool reload);
    void detachEditor();
    void detachVisuals();
    void flushLocal();
    void scanLocal(float dt);
    void diffPointers(std::vector<Op>& ops);
    void check(GameObject* obj, Tracked& tr, std::vector<Op>& ops);
    void checkSettings(std::vector<Op>& ops);
    void track(GameObject* obj, uint64_t id, std::string str);
    void untrack(GameObject* obj);
    void purgeUndo();
    std::string serialize(GameObject* obj);
    std::string currentSettings();
    bool applySettings(std::string const& data);
    static Fingerprint fingerprint(GameObject* obj);

    void updateCursors(float dt);
    void setCursor(uint32_t id, float x, float y);
    void updateGhosts(float dt);
    void sendGhost(PlayerObject* player, float dt);
    void setGhost(uint32_t id, std::vector<int> const& v); // x y rot icon color1 color2
    void updateStatus(float dt);

    Role m_role = Role::None;
    std::unique_ptr<Net> m_net;
    std::unique_ptr<SyncEngine> m_engine;
    std::string m_name, m_password;
    uint16_t m_port = 0;
    std::map<uint32_t, Player> m_players; // everyone, including me and the host
    char m_myState = 'E';

    // host
    std::map<int, uint32_t> m_peerToClient; // network peer -> player id (only after the Hello)
    std::map<uint32_t, int> m_clientToPeer;
    uint32_t m_nextClient = 2;
    float m_hashTimer = 0, m_pingTimer = 0;

    // client
    bool m_welcomed = false;
    bool m_levelOpened = false;
    float m_joinTimer = 0;

    // editor
    // Never retained: GD alone decides when an editor dies (its destructor clears GameManager's
    // current-layer pointers, so destroying an old editor late breaks the one on screen).
    // A watcher child tells us when it leaves the stage, while it is still alive.
    LevelEditorLayer* m_editor = nullptr;
    geode::Ref<cocos2d::CCNode> m_watch;
    bool m_editorLeft = false;
    bool m_playRequested = false; // clicked "Save and Play": leaving the editor does not close the room
    bool m_away = false;          // playing the level outside the editor
    float m_awayTimer = 0;
    int m_returnTries = 0;
    geode::Ref<GJGameLevel> m_awayLevel; // level being played (to return to its editor)
    geode::Ref<GJGameLevel> m_roomLevel; // the room level: only an editor of it gets attached
    uint64_t m_reloadUntilReset = 0; // >0: level reloaded; do not scan until the engine rebuilds the world

    std::unordered_map<GameObject*, Tracked> m_byObj;
    std::unordered_map<uint64_t, geode::Ref<GameObject>> m_byId; // Ref: the address is not reused
    std::unordered_set<GameObject*> m_prevSel, m_dirty;
    // objects remote edits removed from the editor this frame (Ref: address valid until undo is purged)
    std::vector<geode::Ref<GameObject>> m_removedRemote;
    bool m_clearUndo = false;
    unsigned m_lastCount = 0;
    unsigned m_rr = 0;
    bool m_fullScan = false;
    float m_flushTimer = 1, m_selTimer = 0, m_settingsTimer = 0;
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
};

} // namespace lc
