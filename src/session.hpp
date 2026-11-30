// Sessao: liga o editor do GD (World) ao motor de sync e a rede.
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
        char state = 'E'; // E editando, T testando (playtest no editor), J jogando (Save and Play)
        int ping = -1;    // ms ate o host (-1 = ainda nao medido; host = 0)
    };

    static Session& get();

    bool active() const { return m_role != Role::None; }
    Role role() const { return m_role; }
    uint32_t myId() const { return m_engine ? m_engine->myId() : 0; }

    // Host: precisa de um editor aberto.
    bool host(LevelEditorLayer* editor, uint16_t port, std::string name, std::string password, std::string& err);
    // Cliente: chamado fora do editor; abre (ou reaproveita) a fase "Collab <host>" ao receber o snapshot.
    void join(std::string address, uint16_t port, std::string name, std::string password);
    void leave(std::string const& reason = "");

    // Hooks
    void onEditorCreated(LevelEditorLayer* editor) { m_newEditor = editor; }
    void prepareForPlay(); // "Save and Play": a sala continua enquanto o jogador joga a versao salva
    bool awayPlaying() const { return m_away; }

    std::map<uint32_t, Player> const& players() const { return m_players; }
    uint16_t port() const { return m_port; }
    void requestFullScan() { m_fullScan = true; }
    std::string debugInfo() const;
    std::string debugSettings() { return m_editor ? currentSettings() : ""; } // teste: compara entre jogadores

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
    void setGhost(uint32_t id, std::vector<int> const& v); // x y rot icone cor1 cor2
    void updateStatus(float dt);

    Role m_role = Role::None;
    std::unique_ptr<Net> m_net;
    std::unique_ptr<SyncEngine> m_engine;
    std::string m_name, m_password;
    uint16_t m_port = 0;
    std::map<uint32_t, Player> m_players; // todos, inclusive eu e o host
    char m_myState = 'E';

    // host
    std::map<int, uint32_t> m_peerToClient; // peer de rede -> id do jogador (so apos o Hello)
    std::map<uint32_t, int> m_clientToPeer;
    uint32_t m_nextClient = 2;
    float m_hashTimer = 0, m_pingTimer = 0;

    // cliente
    bool m_welcomed = false;
    bool m_levelOpened = false;
    float m_joinTimer = 0;

    // editor
    // Ref: o editor continua valido ate o desanexarmos, mesmo que o GD ja tenha trocado de cena
    geode::Ref<LevelEditorLayer> m_editor;
    geode::WeakRef<LevelEditorLayer> m_newEditor; // ultimo editor criado (hook do EditorUI::init)
    bool m_playRequested = false; // clicou "Save and Play": sair do editor nao encerra a sala
    bool m_away = false;          // jogando a fase fora do editor
    float m_awayTimer = 0;
    int m_returnTries = 0;
    geode::Ref<GJGameLevel> m_awayLevel; // fase que esta sendo jogada (para voltar ao editor dela)
    geode::Ref<GJGameLevel> m_roomLevel; // a fase da sala: so um editor dela e anexado
    uint64_t m_reloadUntilReset = 0; // >0: fase recarregada; nao escaneia ate o motor refazer o mundo

    std::unordered_map<GameObject*, Tracked> m_byObj;
    std::unordered_map<uint64_t, geode::Ref<GameObject>> m_byId; // Ref: endereco nao e reaproveitado
    std::unordered_set<GameObject*> m_prevSel, m_dirty;
    // objetos que edicoes remotas tiraram do editor neste frame (Ref: endereco valido ate limpar o undo)
    std::vector<geode::Ref<GameObject>> m_removedRemote;
    bool m_clearUndo = false;
    unsigned m_lastCount = 0;
    unsigned m_rr = 0;
    bool m_fullScan = false;
    float m_flushTimer = 1, m_selTimer = 0, m_settingsTimer = 0;
    int m_settle = 0;
    std::string m_lastSettings;

    // presenca
    std::map<uint32_t, Cursor> m_cursors;
    std::map<uint32_t, Ghost> m_ghosts;
    float m_ghostTimer = 0;
    cocos2d::CCPoint m_lastSentCursor{-1e9f, -1e9f};
    float m_cursorTimer = 0;
    geode::Ref<cocos2d::CCLabelBMFont> m_status;
    float m_statusTimer = 0;
};

} // namespace lc
