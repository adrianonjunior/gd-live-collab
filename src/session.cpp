#include "session.hpp"

#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/ui/Notification.hpp>

using namespace geode::prelude;
using namespace lc;

namespace {
constexpr size_t kApplyBudget = 600;     // ops remotas aplicadas por frame
constexpr size_t kRoundRobin = 150;      // objetos conferidos por frame (rede de seguranca)
constexpr size_t kFullScanBudget = 3000; // por frame apos undo/redo
constexpr float kHashInterval = 2.f;

void notify(std::string const& text, NotificationIcon icon = NotificationIcon::Info) {
    Notification::create(text, icon)->show();
}

ccColor3B colorFor(uint32_t id) {
    static ccColor3B const colors[] = {{255, 90, 90}, {90, 200, 255}, {120, 255, 120}, {255, 210, 80}, {220, 120, 255}};
    return colors[id % 5];
}
}

Session& Session::get() {
    static Session* s = [] { auto p = new Session(); p->retain(); return p; }();
    return *s;
}

// ---------------------------------------------------------------- ciclo de vida

void Session::start(Role role) {
    m_role = role;
    m_engine = std::make_unique<SyncEngine>([this](uint32_t to, char type, std::string p) { sendEngine(to, type, p); });
    CCDirector::get()->getScheduler()->scheduleUpdateForTarget(this, 0, false);
}

bool Session::host(uint16_t port, std::string name, std::string password, std::string& err) {
    auto editor = LevelEditorLayer::get();
    if (!editor || !editor->m_editorUI) { err = "Abra uma fase no editor para hospedar."; return false; }
    if (active()) { err = "Voce ja esta numa sala."; return false; }
    auto net = std::make_unique<Net>();
    if (!net->startHost(port, err)) return false;

    m_net = std::move(net);
    m_name = sanitizeName(name);
    m_password = std::move(password);
    m_port = port;
    m_names = {{SyncEngine::kHostId, m_name}};
    start(Role::Host);
    m_engine->startHost();
    attach(editor);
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
    CCDirector::get()->getScheduler()->unscheduleUpdateForTarget(this);
    if (m_net) m_net->stop();
    m_net.reset();
    m_engine.reset();
    detachVisuals();
    m_byObj.clear();
    m_byId.clear();
    m_prevSel.clear();
    m_dirty.clear();
    m_removedRemote.clear();
    m_clearUndo = false;
    m_editor = nullptr;
    m_peerToClient.clear();
    m_clientToPeer.clear();
    m_names.clear();
    m_nextClient = 2;
    m_welcomed = m_levelOpened = false;
    m_role = Role::None;
    if (!reason.empty()) notify(reason);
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

std::string Session::debugInfo() const {
    int ghostsSeen = 0;
    for (auto& [id, g] : m_ghosts) ghostsSeen += g.age < 0.4f;
    return fmt::format("role={} editor={} objs={} tracked={} canon={} queued={} players={} fantasmas={}", int(m_role),
                       m_editor ? "sim" : "nao", m_editor ? m_editor->m_objects->count() : 0, m_byId.size(),
                       m_engine ? m_engine->objectCount() : 0, m_engine ? m_engine->queued() : 0, m_names.size(),
                       ghostsSeen);
}

std::vector<std::string> Session::playerNames() const {
    std::vector<std::string> out;
    for (auto& [id, name] : m_names) out.push_back(id == SyncEngine::kHostId ? name + " (host)" : name);
    return out;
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

    auto current = LevelEditorLayer::get();
    // cena destruida -> o pai do editor vira null; outro editor aberto -> ponteiro diferente
    if (m_editor && (current != m_editor.data() || !m_editor->getParent())) {
        leave(m_role == Role::Host ? "Sala encerrada (voce saiu do editor)" : "Voce saiu da sala");
        return;
    }
    if (!m_editor && m_levelOpened && current && current->m_editorUI) attach(current);
    if (!m_editor) return;

    // playtest: fisica mexe nos objetos -> nao escaneia e segura as edicoes remotas ate parar
    if (m_editor->m_playbackMode != PlaybackMode::Not) m_settle = 3;
    else if (m_settle > 0) --m_settle;

    if (m_settle == 0) {
        if (!m_engine->idle()) {
            // registra antes o que foi criado/apagado aqui: aplicar uma edicao remota num objeto
            // que o GD ja removeu (e ainda nao percebemos) remove duas vezes e derruba o jogo
            std::vector<Op> ops;
            diffPointers(ops);
            m_lastCount = m_editor->m_objects->count();
            m_engine->localOps(std::move(ops));
        }
        m_engine->process(*this, kApplyBudget);
        purgeUndo();
        if (m_engine->idle()) scanLocal(dt);
    }
    if (m_role == Role::Client && m_engine->takeResyncRequest()) {
        log::warn("Live Collab: estado divergiu, pedindo resync ao host");
        m_net->send(Net::kHostPeer, msg::Resync, "");
    }
    if (m_role == Role::Host && (m_hashTimer += dt) >= kHashInterval) {
        m_hashTimer = 0;
        if (!m_clientToPeer.empty()) sendEngine(0, msg::Hash, std::to_string(m_engine->hash()));
    }
    updateCursors(dt);
    updateGhosts(dt);
    updateStatus(dt);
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
        notify(m_names[id] + " saiu");
        m_names.erase(id);
        m_clientToPeer.erase(id);
        m_peerToClient.erase(known);
        if (auto c = m_cursors.find(id); c != m_cursors.end()) { c->second.label->removeFromParent(); m_cursors.erase(c); }
        if (auto g = m_ghosts.find(id); g != m_ghosts.end()) { g->second.node->removeFromParent(); m_ghosts.erase(g); }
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
        if (proto != kProtoVersion) return reject("Versao do Live Collab diferente da do host. Atualize o mod.");
        if (parts[2] != m_password) return reject("Senha incorreta");
        if (m_names.size() >= kMaxPlayers) return reject("Sala cheia (maximo 5 jogadores)");

        uint32_t id = m_nextClient++;
        m_peerToClient[peer] = id;
        m_clientToPeer[id] = peer;
        m_names[id] = sanitizeName(parts[1]);
        m_net->send(peer, msg::Welcome, std::to_string(id));
        broadcastPeers();
        sendSnapshot(id);
        log::info("Live Collab: {} entrou (id {}), snapshot com {} objetos", m_names[id], id, m_engine->objectCount());
        notify(m_names[id] + " entrou", NotificationIcon::Success);
        return;
    }

    uint32_t id = known->second;
    switch (ev.type) {
    case msg::Ops: {
        std::vector<Op> ops;
        if (!decodeOps(ev.data, ops)) {
            log::warn("Live Collab: dados invalidos de {}, desconectando", m_names[id]);
            return reject("Dados invalidos");
        }
        m_engine->clientOps(id, std::move(ops));
        break;
    }
    case msg::Resync:
        sendSnapshot(id);
        break;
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
        m_names.clear();
        for (auto line : split(ev.data, '\n')) {
            auto sp = line.find(' ');
            uint32_t id;
            if (sp == std::string_view::npos || !parseNum(line.substr(0, sp), id)) continue;
            m_names[id] = sanitizeName(line.substr(sp + 1));
        }
        for (auto it = m_cursors.begin(); it != m_cursors.end();) {
            if (m_names.contains(it->first)) { ++it; continue; }
            it->second.label->removeFromParent();
            it = m_cursors.erase(it);
        }
        for (auto it = m_ghosts.begin(); it != m_ghosts.end();) {
            if (m_names.contains(it->first)) { ++it; continue; }
            it->second.node->removeFromParent();
            it = m_ghosts.erase(it);
        }
        return;
    }
    case msg::Snapshot: {
        // header \n song \n songIDs \n sfxIDs \n ops...
        std::string_view data = ev.data;
        std::vector<std::string_view> head;
        for (int i = 0; i < 4; ++i) {
            auto nl = data.find('\n');
            if (nl == std::string_view::npos) return leave("Snapshot invalido");
            head.push_back(data.substr(0, nl));
            data.remove_prefix(nl + 1);
        }
        std::vector<Op> ops;
        if (!validHeader(head[0]) || !decodeOps(data, ops)) return leave("Snapshot invalido");
        log::info("Live Collab: snapshot recebido com {} objetos", ops.size());
        if (!m_levelOpened) openReceivedLevel(std::string(head[0]), {head[1], head[2], head[3]});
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
    for (auto& [id, name] : m_names) out += std::to_string(id) + " " + name + "\n";
    for (auto& [id, peer] : m_clientToPeer) m_net->send(peer, msg::Peers, out);
}

void Session::sendSnapshot(uint32_t clientId) {
    auto level = m_editor->m_level;
    std::string header = m_editor->m_levelSettings->getSaveString();
    if (!validHeader(header)) header.clear(); // nunca deveria acontecer; sem header o cliente usa o padrao
    std::string out = header + "\n" + std::to_string(level->m_songID) + "," + std::to_string(level->m_audioTrack) +
                      "\n" + level->m_songIDs + "\n" + level->m_sfxIDs + "\n" + m_engine->snapshotOps();
    sendEngine(clientId, msg::Snapshot, out);
}

void Session::openReceivedLevel(std::string const& header, std::vector<std::string_view> const& song) {
    m_levelOpened = true;
    auto level = GameLevelManager::get()->createNewLevel();
    auto hostName = m_names.contains(SyncEngine::kHostId) ? m_names[SyncEngine::kHostId] : std::string("host");
    level->m_levelName = "Collab " + hostName;
    auto ids = split(song[0], ',');
    int songID = 0, track = 0;
    if (ids.size() == 2 && parseNum(ids[0], songID) && parseNum(ids[1], track)) {
        level->m_songID = songID;
        level->m_audioTrack = track;
    }
    level->m_songIDs = std::string(song[1]);
    level->m_sfxIDs = std::string(song[2]);
    // so cores/configuracoes; os objetos chegam pelo snapshot com seus ids de rede
    level->m_levelString = ZipUtils::compressString(header + ";", false, 0, 0);
    CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, LevelEditorLayer::scene(level, false)));
}

// ---------------------------------------------------------------- editor

void Session::attach(LevelEditorLayer* editor) {
    m_editor = editor;
    m_byObj.clear();
    m_byId.clear();
    m_prevSel.clear();
    m_dirty.clear();
    if (m_role == Role::Host) {
        for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
            auto id = m_engine->newId();
            auto str = serialize(obj);
            track(obj, id, str);
            if (validObjectString(str)) m_engine->seed(id, std::move(str));
        }
    }
    m_lastCount = editor->m_objects->count();
    log::info("Live Collab: editor conectado a sala ({} objetos)", m_lastCount);

    m_status =CCLabelBMFont::create("", "chatFont.fnt");
    m_status->setAnchorPoint({0.5f, 1.f});
    m_status->setScale(0.6f);
    auto win = CCDirector::get()->getWinSize();
    m_status->setPosition({win.width / 2, win.height - 56});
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
    auto all = CCArray::createWithArray(m_editor->m_objects);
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

// ---------------------------------------------------------------- deteccao de edicoes locais
//
// Nenhum hook por ferramenta do editor: compara o estado do jogo com o ultimo estado conhecido.
//  - contagem mudou        -> diff de ponteiros (criou/apagou/colou/desfez)
//  - selecao mexeu         -> fingerprint barato (posicao/rotacao/escala) a cada frame
//  - saiu da selecao       -> confere a string (pega edicoes feitas em popups)
//  - round-robin           -> confere alguns objetos por frame: pega qualquer caminho esquecido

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
    if (!m_editor || id == m_engine->myId()) return;
    auto& c = m_cursors[id];
    if (!c.label) {
        auto name = m_names.contains(id) ? m_names[id] : std::string("?");
        c.label = CCLabelBMFont::create(("> " + name).c_str(), "chatFont.fnt");
        c.label->setColor(colorFor(id));
        c.label->setAnchorPoint({0.f, 0.5f});
        c.label->setPosition({x, y});
        m_editor->m_objectLayer->addChild(c.label, 9999);
    }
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

// ---- fantasmas: quem esta no playtest aparece para os outros (cada um joga na sua copia da fase)

void Session::setGhost(uint32_t id, std::vector<int> const& v) {
    if (!m_editor || id == m_engine->myId()) return;
    auto& g = m_ghosts[id];
    if (!g.node) {
        auto gm = GameManager::get();
        g.node = SimplePlayer::create(std::clamp(v[3], 1, 999));
        g.node->setColors(gm->colorForIdx(std::clamp(v[4], 0, 200)), gm->colorForIdx(std::clamp(v[5], 0, 200)));
        g.node->setPosition({float(v[0]), float(v[1])});
        auto name = CCLabelBMFont::create(m_names.contains(id) ? m_names[id].c_str() : "?", "chatFont.fnt");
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

    if (m_editor->m_playbackMode != PlaybackMode::Playing || !m_editor->m_player1) return;
    if ((m_ghostTimer += dt) < 1.f / 20.f) return;
    m_ghostTimer = 0;
    auto gm = GameManager::get();
    auto pl = m_editor->m_player1;
    auto text = fmt::format("{} {} {} {} {} {}", int(pl->getPositionX()), int(pl->getPositionY()), int(pl->getRotation()),
                            gm->getPlayerFrame(), gm->getPlayerColor(), gm->getPlayerColor2());
    if (m_role == Role::Client) m_net->send(Net::kHostPeer, msg::Ghost, text);
    else for (auto& [cid, peer] : m_clientToPeer) m_net->send(peer, msg::Ghost, "1 " + text);
}

void Session::updateStatus(float dt) {
    if (!m_status || (m_statusTimer += dt) < 0.5f) return;
    m_statusTimer = 0;
    std::string text = m_role == Role::Host ? "Live Collab: hospedando na porta " + std::to_string(m_port)
                                            : "Live Collab: conectado";
    text += " | " + std::to_string(m_names.size()) + " jogador(es)";
    if (m_engine->queued() > 0) text += " | sincronizando " + std::to_string(m_engine->queued());
    if (m_editor->m_playbackMode != PlaybackMode::Not && m_engine->queued() > 0) text += " (aplica ao parar o teste)";
    m_status->setString(text.c_str());
}
