#include "session.hpp"

#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/LocalLevelManager.hpp>
#include <Geode/ui/Notification.hpp>

#include <chrono>

using namespace geode::prelude;
using namespace lc;

namespace {
constexpr size_t kApplyBudget = 600;     // ops remotas aplicadas por frame
constexpr size_t kRoundRobin = 150;      // objetos conferidos por frame (rede de seguranca)
constexpr size_t kFullScanBudget = 3000; // por frame apos undo/redo
constexpr float kHashInterval = 2.f;
constexpr float kPingInterval = 2.f;
constexpr float kSettingsInterval = 0.5f;

void notify(std::string const& text, NotificationIcon icon = NotificationIcon::Info) {
    Notification::create(text, icon)->show();
}

ccColor3B colorFor(uint32_t id) {
    static ccColor3B const colors[] = {{255, 90, 90}, {90, 200, 255}, {120, 255, 120}, {255, 210, 80}, {220, 120, 255}};
    return colors[id % 5];
}

int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// PlayLayer da cena que esta na tela (nunca um ponteiro guardado que pode ter sido destruido)
PlayLayer* runningPlayLayer() {
    auto scene = CCDirector::get()->getRunningScene();
    return scene ? scene->getChildByType<PlayLayer>(0) : nullptr;
}

// Chaves do header que mudam sozinhas ou sao preferencia de tela (nao sao da fase em si)
bool volatileHeaderKey(std::string_view key) {
    return key == "kS39" || key == "kA47" || key == "kA50";
}

std::string stripVolatile(std::string_view header) {
    auto parts = split(header, ',');
    std::string out;
    for (size_t i = 0; i + 1 < parts.size(); i += 2) {
        if (volatileHeaderKey(parts[i])) continue;
        if (!out.empty()) out += ',';
        out.append(parts[i]).append(",").append(parts[i + 1]);
    }
    return out;
}

std::string_view headerValue(std::string_view header, std::string_view key) {
    auto parts = split(header, ',');
    for (size_t i = 0; i + 1 < parts.size(); i += 2) if (parts[i] == key) return parts[i + 1];
    return {};
}
}

Session& Session::get() {
    static Session* s = [] { auto p = new Session(); p->retain(); return p; }();
    return *s;
}

// ---------------------------------------------------------------- ciclo de vida

void Session::start(Role role) {
    m_role = role;
    m_myState = 'E';
    m_engine = std::make_unique<SyncEngine>([this](uint32_t to, char type, std::string p) { sendEngine(to, type, p); });
    CCDirector::get()->getScheduler()->scheduleUpdateForTarget(this, 0, false);
}

bool Session::host(LevelEditorLayer* editor, uint16_t port, std::string name, std::string password, std::string& err) {
    if (!editor || !editor->m_editorUI) { err = "Abra uma fase no editor para hospedar."; return false; }
    if (active()) { err = "Voce ja esta numa sala."; return false; }
    auto net = std::make_unique<Net>();
    if (!net->startHost(port, err)) return false;

    m_net = std::move(net);
    m_name = sanitizeName(name);
    m_password = std::move(password);
    m_port = port;
    start(Role::Host);
    m_engine->startHost();
    m_players = {{SyncEngine::kHostId, {m_name, 'E', 0}}};
    attach(editor, false);
    return true;
}

void Session::join(std::string address, uint16_t port, std::string name, std::string password) {
    if (active()) return;
    m_name = sanitizeName(name);
    m_password = std::move(password);
    m_port = port;
    m_joinTimer = 0;
    m_net = std::make_unique<Net>();
    m_net->startClient(std::move(address), port);
    start(Role::Client);
}

void Session::leave(std::string const& reason) {
    if (!active()) return;
    log::info("Live Collab: saiu da sala ({})", reason.empty() ? "sem aviso" : reason);
    CCDirector::get()->getScheduler()->unscheduleUpdateForTarget(this);
    if (m_net) m_net->stop();
    m_net.reset();
    detachEditor();
    m_engine.reset();
    m_peerToClient.clear();
    m_clientToPeer.clear();
    m_players.clear();
    m_nextClient = 2;
    m_welcomed = m_levelOpened = false;
    m_playRequested = m_away = false;
    m_awayLevel = nullptr;
    m_roomLevel = nullptr;
    m_reloadUntilReset = 0;
    m_lastSettings.clear();
    m_role = Role::None;
    if (!reason.empty()) notify(reason);
}

void Session::detachEditor() {
    detachVisuals();
    m_byObj.clear();
    m_byId.clear();
    m_prevSel.clear();
    m_dirty.clear();
    m_removedRemote.clear();
    m_clearUndo = false;
    m_editor = nullptr;
}

void Session::detachVisuals() {
    // Ref mantem os nos vivos mesmo se o editor ja foi destruido: remover e sempre seguro
    for (auto& [id, c] : m_cursors) c.label->removeFromParent();
    m_cursors.clear();
    for (auto& [id, g] : m_ghosts) g.node->removeFromParent();
    m_ghosts.clear();
    if (m_status) m_status->removeFromParent();
    m_status = nullptr;
}

void Session::removePlayerVisuals(uint32_t id) {
    if (auto c = m_cursors.find(id); c != m_cursors.end()) { c->second.label->removeFromParent(); m_cursors.erase(c); }
    if (auto g = m_ghosts.find(id); g != m_ghosts.end()) { g->second.node->removeFromParent(); m_ghosts.erase(g); }
}

std::string Session::debugInfo() const {
    int ghostsSeen = 0;
    for (auto& [id, g] : m_ghosts) ghostsSeen += g.age < 0.4f;
    return fmt::format("role={} editor={} away={} objs={} tracked={} canon={} queued={} players={} fantasmas={}",
                       int(m_role), m_editor ? "sim" : "nao", m_away, m_editor ? m_editor->m_objects->count() : 0,
                       m_byId.size(), m_engine ? m_engine->objectCount() : 0, m_engine ? m_engine->queued() : 0,
                       m_players.size(), ghostsSeen);
}

void Session::prepareForPlay() {
    if (!m_editor) return;
    flushLocal(); // o que acabou de ser editado sai antes do editor fechar
    m_playRequested = true;
    m_awayLevel = m_editor->m_level;
    m_returnTries = 0;
}

// ---------------------------------------------------------------- frame

void Session::update(float dt) {
    pollNet();
    if (!active()) return;
    if (m_role == Role::Client && !m_welcomed && (m_joinTimer += dt) > 15.f) {
        leave();
        FLAlertLayer::create("Live Collab", "O host nao respondeu.\nPeca para ele abrir o GD de novo (ou atualizar o mod) e tente outra vez.", "OK")->show();
        return;
    }

    // Saiu do editor (a cena foi destruida e o pai do editor virou null)
    if (m_editor && !m_editor->getParent()) {
        if (m_playRequested) {
            detachEditor();
            m_playRequested = false;
            m_away = true;
            m_awayTimer = 0;
            log::info("Live Collab: jogando a fase salva; a sala continua");
        } else {
            leave(m_role == Role::Host ? "Sala encerrada (voce saiu do editor)" : "Voce saiu da sala");
            return;
        }
    }
    // Editor (novo) apareceu e ja esta na tela: primeira vez do cliente ou volta do Save and Play
    if (!m_editor) {
        auto fresh = m_newEditor.lock();
        bool ready = fresh && fresh->m_editorUI && fresh->getParent() && fresh->isRunning() &&
                     (!m_roomLevel || fresh->m_level == m_roomLevel.data()); // nunca outra fase do jogador
        if (ready && (m_away || m_levelOpened)) {
            attach(fresh, m_away);
            m_away = false;
            m_awayLevel = nullptr;
        }
    }
    if (m_away) {
        auto scene = CCDirector::get()->getRunningScene();
        bool settled = scene && !typeinfo_cast<CCTransitionScene*>(scene);
        if (auto pl = runningPlayLayer()) {
            m_awayTimer = 0;
            m_returnTries = 0;
            sendGhost(pl->m_player1, dt);
        } else if (settled && !scene->getChildByType<LevelEditorLayer>(0) && m_awayLevel && m_returnTries < 3) {
            // Saiu da fase: o GD leva para o menu ou para a tela da fase. Na sala, a volta e para o
            // editor (espera o GD terminar a troca de cena dele, senao ela sobrescreve a nossa).
            if ((m_awayTimer += dt) > 0.3f) {
                m_awayTimer = 0;
                ++m_returnTries;
                log::info("Live Collab: voltando para o editor da sala");
                CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, LevelEditorLayer::scene(m_awayLevel, false)));
            }
        } else if (settled && (m_awayTimer += dt) > 8.f) {
            leave(m_role == Role::Host ? "Sala encerrada (voce saiu da fase)" : "Voce saiu da sala");
            return;
        }
    }
    updateMyState();

    if (m_editor) {
        // playtest: fisica mexe nos objetos -> nao escaneia e segura as edicoes remotas ate parar
        if (m_editor->m_playbackMode != PlaybackMode::Not) m_settle = 3;
        else if (m_settle > 0) --m_settle;

        auto reloading = [&] { return m_reloadUntilReset && m_engine->resets() < m_reloadUntilReset; };
        if (m_settle == 0) {
            if (!reloading() && !m_engine->idle()) {
                // registra antes o que foi criado/apagado aqui: aplicar uma edicao remota num objeto
                // que o GD ja removeu (e ainda nao percebemos) remove duas vezes e derruba o jogo
                std::vector<Op> ops;
                diffPointers(ops);
                m_lastCount = m_editor->m_objects->count();
                m_engine->localOps(std::move(ops));
            }
            m_engine->process(*this, kApplyBudget);
            purgeUndo();
            if (!reloading()) m_reloadUntilReset = 0;
            if (!reloading() && m_engine->idle() && !m_engine->awaitingSnapshot()) scanLocal(dt);
        }
        updateCursors(dt);
        updateGhosts(dt);
        updateStatus(dt);
    }

    if (m_role == Role::Client && m_engine->takeResyncRequest()) {
        log::warn("Live Collab: estado divergiu, pedindo resync ao host");
        m_net->send(Net::kHostPeer, msg::Resync, "");
    }
    if (m_role == Role::Host && !m_clientToPeer.empty()) {
        if ((m_hashTimer += dt) >= kHashInterval) {
            m_hashTimer = 0;
            sendEngine(0, msg::Hash, std::to_string(m_engine->hash()));
        }
        if ((m_pingTimer += dt) >= kPingInterval) {
            m_pingTimer = 0;
            sendEngine(0, msg::Ping, std::to_string(nowMs()));
            broadcastPeers(); // leva os pings da rodada anterior
        }
    }
}

void Session::updateMyState() {
    char state = m_away ? 'J' : (m_editor && m_editor->m_playbackMode != PlaybackMode::Not) ? 'T' : 'E';
    if (state == m_myState || !m_engine || !myId()) return;
    m_myState = state;
    if (auto it = m_players.find(myId()); it != m_players.end()) it->second.state = state;
    if (m_role == Role::Client) m_net->send(Net::kHostPeer, msg::State, std::string(1, state));
    else broadcastPeers();
}

// ---------------------------------------------------------------- rede

void Session::sendEngine(uint32_t to, char type, std::string const& payload) {
    if (!m_net) return;
    if (m_role == Role::Client) { m_net->send(Net::kHostPeer, type, payload); return; }
    if (to != 0) {
        if (auto it = m_clientToPeer.find(to); it != m_clientToPeer.end()) m_net->send(it->second, type, payload);
        return;
    }
    for (auto& [id, peer] : m_clientToPeer) m_net->send(peer, type, payload);
}

void Session::pollNet() {
    if (!m_net) return;
    for (auto& ev : m_net->poll()) {
        if (!active()) return; // leave() durante o loop
        if (m_role == Role::Host) onHostMessage(ev.peer, ev);
        else onClientMessage(ev);
    }
}

void Session::onHostMessage(int peer, NetEvent const& ev) {
    auto known = m_peerToClient.find(peer);
    if (ev.kind == NetEvent::Connected) return; // espera o Hello
    if (ev.kind == NetEvent::Closed) {
        if (known == m_peerToClient.end()) return;
        uint32_t id = known->second;
        notify(m_players[id].name + " saiu");
        m_players.erase(id);
        m_clientToPeer.erase(id);
        m_peerToClient.erase(known);
        removePlayerVisuals(id);
        broadcastPeers();
        return;
    }

    auto reject = [&](std::string why) {
        m_net->send(peer, msg::Reject, why);
        m_net->closeAfterFlush(peer);
    };

    if (known == m_peerToClient.end()) {
        auto parts = split(ev.data, '\n');
        uint32_t proto = 0;
        if (ev.type != msg::Hello || parts.size() != 3 || !parseNum(parts[0], proto)) return reject("Conexao invalida");
        if (proto != kProtoVersion) return reject("Versao do Live Collab diferente da do host. Todos precisam da mesma versao.");
        if (parts[2] != m_password) return reject("Senha incorreta");
        if (m_players.size() >= kMaxPlayers) return reject("Sala cheia (maximo 5 jogadores)");

        uint32_t id = m_nextClient++;
        m_peerToClient[peer] = id;
        m_clientToPeer[id] = peer;
        m_players[id] = {sanitizeName(parts[1]), 'E', -1};
        m_net->send(peer, msg::Welcome, std::to_string(id));
        broadcastPeers();
        sendSnapshot(id);
        log::info("Live Collab: {} entrou (id {}), snapshot com {} objetos", m_players[id].name, id, m_engine->objectCount());
        notify(m_players[id].name + " entrou", NotificationIcon::Success);
        return;
    }

    uint32_t id = known->second;
    switch (ev.type) {
    case msg::Ops: {
        std::vector<Op> ops;
        if (!decodeOps(ev.data, ops)) {
            log::warn("Live Collab: dados invalidos de {}, desconectando", m_players[id].name);
            return reject("Dados invalidos");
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
            if (ev.data[0] == 'J') { if (auto c = m_cursors.find(id); c != m_cursors.end()) c->second.label->setVisible(false); }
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
        for (auto& [other, otherPeer] : m_clientToPeer) if (other != id) m_net->send(otherPeer, msg::Cursor, relay);
        break;
    }
    case msg::Ghost: {
        std::vector<int> v;
        if (!parseInts(ev.data, v, 6)) break;
        setGhost(id, v);
        auto relay = std::to_string(id) + " " + std::string(ev.data);
        for (auto& [other, otherPeer] : m_clientToPeer) if (other != id) m_net->send(otherPeer, msg::Ghost, relay);
        break;
    }
    default: break;
    }
}

void Session::onClientMessage(NetEvent const& ev) {
    switch (ev.kind) {
    case NetEvent::Connected:
        m_net->send(Net::kHostPeer, msg::Hello, std::to_string(kProtoVersion) + "\n" + m_name + "\n" + m_password);
        return;
    case NetEvent::Closed:
        if (!m_welcomed) {
            auto why = ev.data;
            leave();
            FLAlertLayer::create("Live Collab", why, "OK")->show();
        } else {
            leave("Desconectado do host: " + ev.data);
        }
        return;
    case NetEvent::Message: break;
    }

    switch (ev.type) {
    case msg::Reject: {
        auto why = ev.data;
        leave();
        FLAlertLayer::create("Live Collab", why, "OK")->show();
        return;
    }
    case msg::Welcome: {
        uint32_t id;
        if (!parseNum(ev.data, id) || id < 2) return leave("Resposta invalida do host");
        m_welcomed = true;
        m_engine->startClient(id);
        return;
    }
    case msg::Peers: {
        // "id estado ping nome"
        m_players.clear();
        for (auto line : split(ev.data, '\n')) {
            auto f = split(line, ' ');
            uint32_t id;
            int ping;
            if (f.size() < 4 || !parseNum(f[0], id) || f[1].size() != 1 || !parseNum(f[2], ping)) continue;
            auto nameStart = f[0].size() + f[1].size() + f[2].size() + 3;
            m_players[id] = {sanitizeName(line.substr(nameStart)), f[1][0], ping};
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
        for (auto& [id, c] : m_cursors) c.label->setVisible(m_players[id].state != 'J');
        return;
    }
    case msg::Snapshot: {
        std::vector<Op> ops;
        if (!decodeOps(ev.data, ops)) return leave("Snapshot invalido");
        log::info("Live Collab: snapshot recebido com {} itens", ops.size());
        if (!m_levelOpened) openReceivedLevel(ops);
        m_engine->hostSnapshot(std::move(ops));
        return;
    }
    case msg::Ops: {
        auto nl = ev.data.find('\n');
        uint32_t origin;
        std::vector<Op> ops;
        if (nl == std::string::npos || !parseNum(std::string_view(ev.data).substr(0, nl), origin) ||
            !decodeOps(std::string_view(ev.data).substr(nl + 1), ops))
            return leave("Dados invalidos do host");
        m_engine->hostOps(origin, std::move(ops));
        return;
    }
    case msg::Hash: {
        uint64_t h;
        if (parseNum(ev.data, h)) m_engine->hostHash(h);
        return;
    }
    case msg::Ping:
        m_net->send(Net::kHostPeer, msg::Ping, ev.data); // eco: o host mede a ida e volta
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
    default: return;
    }
}

void Session::broadcastPeers() {
    std::string out;
    for (auto& [id, p] : m_players) out += fmt::format("{} {} {} {}\n", id, p.state, p.ping, p.name);
    for (auto& [id, peer] : m_clientToPeer) m_net->send(peer, msg::Peers, out);
}

void Session::sendSnapshot(uint32_t clientId) {
    // tudo sai do canon: funciona ate com o host fora do editor (jogando)
    sendEngine(clientId, msg::Snapshot, m_engine->snapshotOps());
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
    }

    auto hostName = m_players.contains(SyncEngine::kHostId) ? m_players[SyncEngine::kHostId].name : std::string("host");
    auto name = "Collab " + hostName;
    // Reentrar na mesma sala reaproveita a copia dela (o snapshot substitui o conteudo) em vez de
    // criar uma fase nova a cada conexao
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
    // so configuracoes/cores; os objetos chegam pelo snapshot com seus ids de rede
    level->m_levelString = ZipUtils::compressString(header + ";", false, 0, 0);
    CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, LevelEditorLayer::scene(level, false)));
}

// ---------------------------------------------------------------- editor

void Session::attach(LevelEditorLayer* editor, bool reload) {
    m_editor = editor;
    m_roomLevel = editor->m_level;
    m_byObj.clear();
    m_byId.clear();
    m_prevSel.clear();
    m_dirty.clear();
    m_lastSettings = currentSettings();
    if (reload) {
        // Voltou do Save and Play: a fase que o GD recarregou e a versao velha (salva antes de jogar).
        // O motor apaga e refaz tudo a partir do estado atual da sala.
        m_reloadUntilReset = m_engine->resets() + 1;
        if (m_role == Role::Host) m_engine->hostReload();
        else {
            m_engine->clientReload();
            m_net->send(Net::kHostPeer, msg::Resync, "");
        }
        log::info("Live Collab: voltou ao editor, recarregando a fase da sala");
    } else if (m_role == Role::Host) {
        for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
            auto id = m_engine->newId();
            auto str = serialize(obj);
            track(obj, id, str);
            if (validObjectString(str)) m_engine->seed(id, std::move(str));
        }
        if (validSettings(m_lastSettings)) m_engine->seed(kSettingsId, m_lastSettings);
    }
    m_lastCount = editor->m_objects->count();
    log::info("Live Collab: editor conectado a sala ({} objetos)", m_lastCount);

    m_status = CCLabelBMFont::create("", "chatFont.fnt");
    m_status->setAnchorPoint({0.5f, 1.f});
    m_status->setScale(0.5f);
    m_status->setOpacity(200);
    auto win = CCDirector::get()->getWinSize();
    m_status->setPosition({win.width / 2, win.height - 34}); // logo abaixo da barra de posicao
    editor->m_editorUI->addChild(m_status, 100);
    m_statusTimer = 1;
}

std::string Session::serialize(GameObject* obj) {
    std::string s = obj->getSaveString(m_editor.data());
    while (!s.empty() && (s.back() == ';' || s.back() == '\n')) s.pop_back();
    return s;
}

Session::Fingerprint Session::fingerprint(GameObject* o) {
    auto p = o->getPosition();
    return {p.x, p.y, o->getRotationX(), o->getRotationY(), o->getScaleX(), o->getScaleY(), o->isFlipX(), o->isFlipY()};
}

void Session::track(GameObject* obj, uint64_t id, std::string str) {
    m_byObj[obj] = {id, std::move(str), fingerprint(obj)};
    m_byId[id] = obj;
}

void Session::untrack(GameObject* obj) {
    auto it = m_byObj.find(obj);
    if (it == m_byObj.end()) return;
    auto id = it->second.id;
    m_byObj.erase(it);
    m_prevSel.erase(obj);
    m_dirty.erase(obj);
    m_byId.erase(id); // pode liberar o objeto: tem que ser o ultimo
}

bool Session::apply(Op const& op) {
    if (op.kind == 'S') return applySettings(op.data);

    auto it = m_byId.find(op.id);
    GameObject* old = it != m_byId.end() ? it->second.data() : nullptr;

    if (old) {
        if (op.kind != 'R' && m_byObj[old].str == op.data) return true;
        if (old->m_isSelected) m_editor->m_editorUI->deselectObject(old);
        m_removedRemote.emplace_back(old); // segura o objeto ate tirar ele do historico de desfazer
        untrack(old);
        m_editor->removeObject(old, true);
        m_lastCount = m_editor->m_objects->count();
    }
    if (op.kind == 'R') return true;

    auto created = m_editor->createObjectsFromString(op.data + ";", true, true);
    if (!created || created->count() == 0) {
        log::error("Live Collab: o GD nao criou o objeto {}", op.data.substr(0, 80));
        return false;
    }
    auto obj = static_cast<GameObject*>(created->objectAtIndex(0));
    track(obj, op.id, serialize(obj));
    for (unsigned i = 1; i < created->count(); ++i) // string com mais de um objeto: nao deveria acontecer
        m_editor->removeObject(static_cast<GameObject*>(created->objectAtIndex(i)), true);
    m_lastCount = m_editor->m_objects->count();
    return true;
}

void Session::clearAll() {
    m_editor->m_editorUI->deselectAll();
    // copia rasa: CCArray::createWithArray copia cada objeto (e GameObject nao e copiavel -> crash)
    auto all = CCArray::create();
    all->addObjectsFromArray(m_editor->m_objects);
    for (auto obj : CCArrayExt<GameObject*>(all)) {
        untrack(obj);
        m_editor->removeObject(obj, true);
    }
    m_byObj.clear();
    m_byId.clear();
    m_lastCount = m_editor->m_objects->count();
    m_clearUndo = true; // fase recarregada: nenhum desfazer antigo vale mais
}

// Desfazer/refazer de algo que outra pessoa apagou ou substituiu faria o GD remover um objeto
// que ja saiu do editor (crash). Tira do historico so as entradas que apontam para esses objetos.
void Session::purgeUndo() {
    if (m_removedRemote.empty() && !m_clearUndo) return;
    std::unordered_set<GameObject*> gone;
    for (auto& o : m_removedRemote) gone.insert(o.data());

    auto refersToGone = [&](UndoObject* u) {
        if (u->m_objectCopy && gone.contains(u->m_objectCopy->m_object)) return true;
        if (!u->m_objects) return false;
        for (auto o : CCArrayExt<CCObject*>(u->m_objects)) {
            if (auto copy = typeinfo_cast<GameObjectCopy*>(o)) { if (gone.contains(copy->m_object)) return true; }
            else if (gone.contains(static_cast<GameObject*>(o))) return true;
        }
        return false;
    };
    for (auto stack : {m_editor->m_undoObjects, m_editor->m_redoObjects}) {
        if (!stack) continue;
        if (m_clearUndo) { stack->removeAllObjects(); continue; }
        for (int i = int(stack->count()) - 1; i >= 0; --i)
            if (refersToGone(static_cast<UndoObject*>(stack->objectAtIndex(i)))) stack->removeObjectAtIndex(i);
    }
    m_removedRemote.clear();
    m_clearUndo = false;
    m_editor->m_editorUI->updateButtons(); // botoes de desfazer/refazer refletem o historico novo
}

// ---------------------------------------------------------------- configuracoes da fase
//
// Modo, velocidade, mini, dual, plataforma, musica, cores, fundo/chao, guias... tudo que fica no
// header da fase (LevelSettingsObject) + a musica (GJGameLevel). Vai como uma op 'S' na mesma fila.

std::string Session::currentSettings() {
    auto lvl = m_editor->m_level;
    return stripVolatile(m_editor->m_levelSettings->getSaveString()) + "\t" + std::to_string(lvl->m_songID) + "," +
           std::to_string(lvl->m_audioTrack) + "\t" + lvl->m_songIDs + "\t" + lvl->m_sfxIDs;
}

bool Session::applySettings(std::string const& data) {
    auto parts = split(data, '\t');
    if (parts.size() != 4) return false;
    std::string header(parts[0]);
    auto fresh = LevelSettingsObject::objectFromString(header);
    if (!fresh) return false;
    auto cur = m_editor->m_levelSettings;

#define LC_COPY(field) cur->field = fresh->field
    LC_COPY(m_startMode); LC_COPY(m_startSpeed); LC_COPY(m_startMini); LC_COPY(m_startDual);
    LC_COPY(m_mirrorMode); LC_COPY(m_rotateGameplay); LC_COPY(m_twoPlayerMode); LC_COPY(m_platformerMode);
    LC_COPY(m_songOffset); LC_COPY(m_fadeIn); LC_COPY(m_fadeOut);
    LC_COPY(m_backgroundIndex); LC_COPY(m_groundIndex); LC_COPY(m_fontIndex); LC_COPY(m_middleGroundIndex);
    LC_COPY(m_groundLineIndex); LC_COPY(m_startsWithStartPos); LC_COPY(m_isFlipped); LC_COPY(m_reverseGameplay);
    LC_COPY(m_targetOrder); LC_COPY(m_targetChannel); LC_COPY(m_propertykA23); LC_COPY(m_propertykA24);
    LC_COPY(m_noTimePenalty); LC_COPY(m_propertykA44); LC_COPY(m_resetCamera); LC_COPY(m_spawnGroup);
    LC_COPY(m_allowMultiRotation); LC_COPY(m_enablePlayerSqueeze); LC_COPY(m_fixGravityBug);
    LC_COPY(m_fixNegativeScale); LC_COPY(m_fixRobotJump); LC_COPY(m_dynamicLevelHeight); LC_COPY(m_sortGroups);
    LC_COPY(m_fixRadiusCollision); LC_COPY(m_enable22Changes); LC_COPY(m_showEditorTime);
    LC_COPY(m_showEditorTimeCopies); LC_COPY(m_allowStaticRotate); LC_COPY(m_reverseSync);
    LC_COPY(m_decreaseBoostSlide); LC_COPY(m_enableImpulseFix); LC_COPY(m_freeMode); LC_COPY(m_disableStartPos);
    LC_COPY(m_player2SpawnGroup); LC_COPY(m_spawnGroupID); LC_COPY(m_yVelocity); LC_COPY(m_startPosName);
    LC_COPY(m_namedGroups); LC_COPY(m_namedGroupsOrder);
#undef LC_COPY
    if (cur->m_guidelineString != fresh->m_guidelineString) {
        cur->m_guidelineString = fresh->m_guidelineString;
        cur->m_guidelinesUpdated = true;
    }

    // Cores: cada canal do kS38 ("chave_valor_..." separados por '|', chave 6 = canal). Ficam no
    // effectManager das configuracoes da fase (o mesmo que a tela de cores do GD edita e que e salvo);
    // levelSettingsUpdated() repassa para o que aparece no editor.
    if (cur->m_effectManager) {
        for (auto seg : split(headerValue(header, "kS38"), '|')) {
            auto kv = split(seg, '_');
            int channel = 0;
            for (size_t i = 0; i + 1 < kv.size(); i += 2)
                if (kv[i] == "6") parseNum(kv[i + 1], channel);
            if (channel <= 0) continue;
            if (auto action = cur->m_effectManager->getColorAction(channel)) action->setupFromString(std::string(seg));
        }
    }

    auto lvl = m_editor->m_level;
    auto ids = split(parts[1], ',');
    int songID = 0, track = 0;
    if (ids.size() == 2 && parseNum(ids[0], songID) && parseNum(ids[1], track)) {
        lvl->m_songID = songID;
        lvl->m_audioTrack = track;
    }
    lvl->m_songIDs = std::string(parts[2]);
    lvl->m_sfxIDs = std::string(parts[3]);

    m_editor->levelSettingsUpdated(); // o editor refaz fundo, chao, modo inicial etc.
    m_editor->updateLevelColors();
    m_lastSettings = currentSettings(); // serializacao local do que chegou: nao reenvia como edicao minha
    return true;
}

void Session::checkSettings(std::vector<Op>& ops) {
    auto s = currentSettings();
    if (s == m_lastSettings) return;
    m_lastSettings = s;
    if (validSettings(s)) ops.push_back({'S', kSettingsId, std::move(s)});
}

// ---------------------------------------------------------------- deteccao de edicoes locais
//
// Nenhum hook por ferramenta do editor: compara o estado do jogo com o ultimo estado conhecido.
//  - contagem mudou        -> diff de ponteiros (criou/apagou/colou/desfez)
//  - selecao mexeu         -> fingerprint barato (posicao/rotacao/escala) a cada frame
//  - saiu da selecao       -> confere a string (pega edicoes feitas em popups)
//  - round-robin           -> confere alguns objetos por frame: pega qualquer caminho esquecido
//  - configuracoes         -> compara o header da fase 2x por segundo

void Session::scanLocal(float dt) {
    std::vector<Op> ops;
    auto ui = m_editor->m_editorUI;
    unsigned n = m_editor->m_objects->count();
    if (n != m_lastCount || m_fullScan) {
        diffPointers(ops);
        m_lastCount = n;
    }

    std::unordered_set<GameObject*> sel;
    if (ui->m_selectedObject) sel.insert(ui->m_selectedObject);
    for (auto o : CCArrayExt<GameObject*>(ui->m_selectedObjects)) sel.insert(o);
    for (auto o : m_prevSel) if (!sel.contains(o)) m_dirty.insert(o);
    for (auto o : sel) {
        auto it = m_byObj.find(o);
        if (it != m_byObj.end() && fingerprint(o) != it->second.fp) m_dirty.insert(o);
    }
    if ((m_selTimer += dt) >= 0.25f) { // popups de edicao nao mudam fingerprint
        m_selTimer = 0;
        if (sel.size() <= 300) m_dirty.insert(sel.begin(), sel.end());
    }
    m_prevSel = std::move(sel);

    // ocioso: envia na hora; arrastando: no maximo 20x/s (4x/s para selecoes enormes)
    m_flushTimer += dt;
    if (!m_dirty.empty() && m_flushTimer >= (m_dirty.size() > 300 ? 0.25f : 0.05f)) {
        m_flushTimer = 0;
        for (auto o : m_dirty) {
            auto it = m_byObj.find(o);
            if (it != m_byObj.end()) check(o, it->second, ops);
        }
        m_dirty.clear();
    }

    auto objs = m_editor->m_objects;
    if (n > 0) {
        size_t budget = std::min<size_t>(m_fullScan ? kFullScanBudget : kRoundRobin, n);
        for (size_t i = 0; i < budget; ++i) {
            if (++m_rr >= n) { m_rr = 0; m_fullScan = false; }
            auto o = static_cast<GameObject*>(objs->objectAtIndex(m_rr));
            auto it = m_byObj.find(o);
            if (it != m_byObj.end()) check(o, it->second, ops);
        }
    } else {
        m_fullScan = false;
    }

    if ((m_settingsTimer += dt) >= kSettingsInterval) {
        m_settingsTimer = 0;
        checkSettings(ops);
    }

    m_engine->localOps(std::move(ops));
}

// Tudo de uma vez (antes de sair do editor para jogar)
void Session::flushLocal() {
    if (m_reloadUntilReset || !m_engine->idle()) return; // fase sendo refeita: nada local a enviar
    std::vector<Op> ops;
    diffPointers(ops);
    for (auto& [obj, tr] : m_byObj) check(obj, tr, ops);
    checkSettings(ops);
    m_engine->localOps(std::move(ops));
}

void Session::diffPointers(std::vector<Op>& ops) {
    std::unordered_set<GameObject*> current;
    current.reserve(m_editor->m_objects->count());
    for (auto o : CCArrayExt<GameObject*>(m_editor->m_objects)) {
        current.insert(o);
        if (m_byObj.contains(o)) continue;
        auto id = m_engine->newId();
        auto str = serialize(o);
        if (validObjectString(str)) ops.push_back({'A', id, str});
        else log::warn("Live Collab: objeto nao sincronizavel ignorado: {}", str.substr(0, 80));
        track(o, id, std::move(str));
    }
    std::vector<GameObject*> gone;
    for (auto& [o, tr] : m_byObj) if (!current.contains(o)) gone.push_back(o);
    for (auto o : gone) {
        ops.push_back({'R', m_byObj[o].id, {}});
        untrack(o);
    }
}

void Session::check(GameObject* obj, Tracked& tr, std::vector<Op>& ops) {
    tr.fp = fingerprint(obj);
    auto s = serialize(obj);
    if (s == tr.str) return;
    tr.str = s;
    if (validObjectString(s)) ops.push_back({'M', tr.id, std::move(s)});
}

// ---------------------------------------------------------------- presenca

void Session::setCursor(uint32_t id, float x, float y) {
    if (!m_editor || id == myId()) return;
    auto& c = m_cursors[id];
    if (!c.label) {
        auto name = m_players.contains(id) ? m_players[id].name : std::string("?");
        c.label = CCLabelBMFont::create(("> " + name).c_str(), "chatFont.fnt");
        c.label->setColor(colorFor(id));
        c.label->setAnchorPoint({0.f, 0.5f});
        c.label->setPosition({x, y});
        m_editor->m_objectLayer->addChild(c.label, 9999);
    }
    c.label->setVisible(true);
    c.target = CCPoint(x, y);
}

void Session::updateCursors(float dt) {
    auto layer = m_editor->m_objectLayer;
    float zoom = layer->getScale();
    float k = std::min(1.f, dt * 18.f); // suaviza entre pacotes (15/s)
    for (auto& [id, c] : m_cursors) {
        auto p = c.label->getPosition();
        c.label->setPosition(p + (c.target - p) * k);
        c.label->setScale(0.7f / (zoom > 0.01f ? zoom : 1.f));
    }

    if ((m_cursorTimer += dt) < 1.f / 15.f) return;
    m_cursorTimer = 0;
    auto pos = layer->convertToNodeSpace(getMousePos());
    if (pos.getDistance(m_lastSentCursor) < 2.f) return;
    m_lastSentCursor = pos;
    auto text = std::to_string(static_cast<int>(pos.x)) + " " + std::to_string(static_cast<int>(pos.y));
    if (m_role == Role::Client) m_net->send(Net::kHostPeer, msg::Cursor, text);
    else for (auto& [id, peer] : m_clientToPeer) m_net->send(peer, msg::Cursor, "1 " + text);
}

// ---- fantasmas: quem esta jogando (playtest ou Save and Play) aparece para os outros

void Session::setGhost(uint32_t id, std::vector<int> const& v) {
    if (!m_editor || id == myId()) return;
    auto& g = m_ghosts[id];
    if (!g.node) {
        auto gm = GameManager::get();
        g.node = SimplePlayer::create(std::clamp(v[3], 1, 999));
        g.node->setColors(gm->colorForIdx(std::clamp(v[4], 0, 200)), gm->colorForIdx(std::clamp(v[5], 0, 200)));
        g.node->setPosition({float(v[0]), float(v[1])});
        auto name = CCLabelBMFont::create(m_players.contains(id) ? m_players[id].name.c_str() : "?", "chatFont.fnt");
        name->setColor(colorFor(id));
        name->setScale(0.6f);
        name->setPosition({0, 26});
        g.node->addChild(name);
        m_editor->m_objectLayer->addChild(g.node, 9998);
    }
    g.target = CCPoint(float(v[0]), float(v[1]));
    g.rotation = float(v[2]);
    g.age = 0;
}

void Session::updateGhosts(float dt) {
    for (auto& [id, g] : m_ghosts) {
        g.age += dt;
        g.node->setVisible(g.age < 0.4f); // parou de jogar -> some
        auto p = g.node->getPosition();
        // pulo grande (morreu/recomecou): teleporta em vez de deslizar
        g.node->setPosition(p.getDistance(g.target) > 300 ? g.target : p + (g.target - p) * std::min(1.f, dt * 20.f));
        g.node->setRotation(g.rotation);
    }
    if (m_editor->m_playbackMode == PlaybackMode::Playing) sendGhost(m_editor->m_player1, dt);
}

void Session::sendGhost(PlayerObject* player, float dt) {
    if (!player || !m_net) return;
    if ((m_ghostTimer += dt) < 1.f / 20.f) return;
    m_ghostTimer = 0;
    auto gm = GameManager::get();
    auto text = fmt::format("{} {} {} {} {} {}", int(player->getPositionX()), int(player->getPositionY()),
                            int(player->getRotation()), gm->getPlayerFrame(), gm->getPlayerColor(), gm->getPlayerColor2());
    if (m_role == Role::Client) m_net->send(Net::kHostPeer, msg::Ghost, text);
    else for (auto& [cid, peer] : m_clientToPeer) m_net->send(peer, msg::Ghost, "1 " + text);
}

void Session::updateStatus(float dt) {
    if (!m_status || (m_statusTimer += dt) < 0.5f) return;
    m_statusTimer = 0;
    std::string text = fmt::format("Collab: {} online", m_players.size());
    if (m_engine->queued() > 20) {
        text += fmt::format("  |  sincronizando {}", m_engine->queued());
        if (m_editor->m_playbackMode != PlaybackMode::Not) text += " (entra ao parar o teste)";
    }
    m_status->setString(text.c_str());
}
