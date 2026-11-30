// Interface: botao "Collab" no menu de pausa do editor (hospedar / sala) e na tela Criar (entrar),
// aba de jogadores online e os hooks de ciclo de vida (editor criado, Save and Play, segundo plano).
#include <Geode/Geode.hpp>
#include <Geode/modify/AppDelegate.hpp>
#include <Geode/modify/CreatorLayer.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>

#include "session.hpp"

using namespace geode::prelude;
using lc::Session;

namespace {

std::string savedName() {
    return Mod::get()->getSavedValue<std::string>("name", GameManager::get()->m_playerName);
}

bool parsePort(std::string const& text, uint16_t& out) {
    int p;
    if (!lc::parseNum(std::string_view(text), p) || p < 1024 || p > 65535) return false;
    out = static_cast<uint16_t>(p);
    return true;
}

class FormPopup : public Popup {
protected:
    float m_rowY = -50;

    TextInput* addRow(char const* label, std::string value, char const* placeholder) {
        auto lbl = CCLabelBMFont::create(label, "goldFont.fnt");
        lbl->setScale(0.5f);
        lbl->setAnchorPoint({1.f, 0.5f});
        m_mainLayer->addChildAtPosition(lbl, Anchor::Top, {-55, m_rowY});
        auto input = TextInput::create(170, placeholder);
        input->setString(value);
        input->setScale(0.8f);
        m_mainLayer->addChildAtPosition(input, Anchor::Top, {35, m_rowY});
        m_rowY -= 34;
        return input;
    }

    void addAction(char const* text, Function<void()> cb) {
        auto btn = Button::createWithNode(ButtonSprite::create(text), [cb = std::move(cb)](Button*) mutable { cb(); });
        m_mainLayer->addChildAtPosition(btn, Anchor::Bottom, {0, 28});
    }

    void addNote(std::string const& text, float y) {
        auto note = CCLabelBMFont::create(text.c_str(), "chatFont.fnt");
        note->setScale(0.65f);
        note->setAlignment(kCCTextAlignmentCenter);
        m_mainLayer->addChildAtPosition(note, Anchor::Bottom, {0, y});
    }
};

class HostPopup : public FormPopup {
    TextInput *m_nameIn, *m_portIn, *m_passIn;
    LevelEditorLayer* m_editor;

    bool init(LevelEditorLayer* editor) {
        if (!Popup::init(320, 250)) return false;
        m_editor = editor;
        setTitle("Live Collab - Hospedar");
        m_nameIn = addRow("Nome", savedName(), "Seu nome");
        m_nameIn->setMaxCharCount(20);
        m_portIn = addRow("Porta", Mod::get()->getSavedValue<std::string>("port", "7777"), "7777");
        m_portIn->setCommonFilter(CommonFilter::Uint);
        m_portIn->setMaxCharCount(5);
        m_passIn = addRow("Senha", "", "(opcional)");
        m_passIn->setPasswordMode(true);

        auto ips = lc::Net::localIPv4s();
        std::string note = "Seus IPs (Radmin/Tailscale primeiro):\n";
        for (size_t i = 0; i < ips.size() && i < 3; ++i) note += ips[i] + "  ";
        addNote(note, 70);
        addAction("Hospedar", [this] { onHost(); });
        return true;
    }

    void onHost() {
        uint16_t port;
        if (!parsePort(m_portIn->getString(), port)) {
            FLAlertLayer::create("Live Collab", "Porta invalida (use 1024 a 65535).", "OK")->show();
            return;
        }
        Mod::get()->setSavedValue("name", m_nameIn->getString());
        Mod::get()->setSavedValue("port", m_portIn->getString());
        std::string err;
        if (!Session::get().host(m_editor, port, m_nameIn->getString(), m_passIn->getString(), err)) {
            FLAlertLayer::create("Live Collab", err, "OK")->show();
            return;
        }
        auto ips = lc::Net::localIPv4s();
        Notification::create("Sala aberta: " + (ips.empty() ? "?" : ips[0]) + ":" + std::to_string(port),
                             NotificationIcon::Success)->show();
        onClose(nullptr);
    }

public:
    static HostPopup* create(LevelEditorLayer* editor) {
        auto ret = new HostPopup();
        if (ret->init(editor)) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
};

class JoinPopup : public FormPopup {
    TextInput *m_nameIn, *m_ipIn, *m_portIn, *m_passIn;

    bool init() {
        if (!Popup::init(320, 270)) return false;
        setTitle("Live Collab - Entrar");
        m_nameIn = addRow("Nome", savedName(), "Seu nome");
        m_nameIn->setMaxCharCount(20);
        m_ipIn = addRow("IP do host", Mod::get()->getSavedValue<std::string>("ip", ""), "26.x.x.x ou 100.x.x.x");
        m_ipIn->setFilter("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-");
        m_ipIn->setMaxCharCount(64);
        m_portIn = addRow("Porta", Mod::get()->getSavedValue<std::string>("port", "7777"), "7777");
        m_portIn->setCommonFilter(CommonFilter::Uint);
        m_portIn->setMaxCharCount(5);
        m_passIn = addRow("Senha", "", "(se tiver)");
        m_passIn->setPasswordMode(true);
        addNote("A fase do host abre como \"Collab <host>\" nas suas fases.", 62);
        addAction("Entrar", [this] { onJoin(); });
        return true;
    }

    void onJoin() {
        uint16_t port;
        auto ip = m_ipIn->getString();
        if (ip.empty() || !parsePort(m_portIn->getString(), port)) {
            FLAlertLayer::create("Live Collab", "Preencha o IP e a porta do host.", "OK")->show();
            return;
        }
        if (Session::get().active()) {
            FLAlertLayer::create("Live Collab", "Voce ja esta numa sala.", "OK")->show();
            return;
        }
        Mod::get()->setSavedValue("name", m_nameIn->getString());
        Mod::get()->setSavedValue("ip", ip);
        Mod::get()->setSavedValue("port", m_portIn->getString());
        Session::get().join(ip, port, m_nameIn->getString(), m_passIn->getString());
        Notification::create("Conectando em " + ip + "...", NotificationIcon::Loading)->show();
        onClose(nullptr);
    }

public:
    static JoinPopup* create() {
        auto ret = new JoinPopup();
        if (ret->init()) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
};

// Aba da sala: jogadores online (status e ping, atualiza sozinha), enderecos e sair
class RoomPopup : public FormPopup {
    CCNode* m_list = nullptr;
    bool m_host = false;

    bool init() {
        if (!Popup::init(340, 260)) return false;
        m_host = Session::get().role() == Session::Role::Host;
        setTitle("Sala Collab");

        m_list = CCNode::create();
        m_list->setContentSize({300, 140});
        m_list->setAnchorPoint({0.5f, 1.f});
        m_mainLayer->addChildAtPosition(m_list, Anchor::Top, {0, -40});

        if (m_host) {
            std::string addr = "Passe para os amigos:  ";
            auto ips = lc::Net::localIPv4s();
            for (size_t i = 0; i < ips.size() && i < 2; ++i) addr += ips[i] + ":" + std::to_string(Session::get().port()) + "   ";
            addNote(addr, 62);
        }
        addAction(m_host ? "Encerrar sala" : "Sair da sala", [this] {
            Session::get().leave(m_host ? "Sala encerrada" : "Voce saiu da sala");
            onClose(nullptr);
        });
        refresh(0);
        schedule(schedule_selector(RoomPopup::refresh), 0.5f);
        return true;
    }

    void refresh(float) {
        auto& s = Session::get();
        if (!s.active()) { onClose(nullptr); return; }
        m_list->removeAllChildren();
        auto addText = [&](std::string const& text, char const* font, float scale, float x, float y, ccColor3B color, float anchorX) {
            auto l = CCLabelBMFont::create(text.c_str(), font);
            l->setScale(scale);
            l->setColor(color);
            l->setAnchorPoint({anchorX, 0.5f});
            l->setPosition({x, y});
            m_list->addChild(l);
        };
        float y = 140;
        addText("Jogador", "goldFont.fnt", 0.5f, 10, y, {255, 255, 255}, 0);
        addText("Status", "goldFont.fnt", 0.5f, 190, y, {255, 255, 255}, 0.5f);
        addText("Ping", "goldFont.fnt", 0.5f, 290, y, {255, 255, 255}, 1);
        y -= 24;
        for (auto& [id, p] : s.players()) {
            std::string name = p.name;
            if (id == lc::SyncEngine::kHostId) name += " (host)";
            if (id == s.myId()) name += " (voce)";
            char const* state = p.state == 'T' ? "testando" : p.state == 'J' ? "jogando" : "editando";
            ccColor3B stateColor = p.state == 'E' ? ccColor3B{150, 255, 150} : ccColor3B{255, 210, 90};
            std::string ping = id == lc::SyncEngine::kHostId ? "host" : p.ping < 0 ? "--" : std::to_string(p.ping) + " ms";
            addText(name, "bigFont.fnt", 0.38f, 10, y, {255, 255, 255}, 0);
            addText(state, "bigFont.fnt", 0.38f, 190, y, stateColor, 0.5f);
            addText(ping, "bigFont.fnt", 0.38f, 290, y, {200, 220, 255}, 1);
            y -= 22;
        }
    }

public:
    static RoomPopup* create() {
        auto ret = new RoomPopup();
        if (ret->init()) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
};

// Mesmo visual dos botoes da coluna direita do menu de pausa do editor (Settings, Export, Help...)
CCMenuItemSpriteExtra* pauseStyleButton(CCObject* target, SEL_MenuHandler handler) {
    auto bg = CCScale9Sprite::create("GJ_button_05.png");
    bg->setContentSize({82, 26});
    auto label = CCLabelBMFont::create("Collab", "bigFont.fnt");
    label->limitLabelWidth(50, 0.45f, 0.1f);
    label->setPosition({32.5f, 14});
    bg->addChild(label, 1);
    auto icon = CCSprite::createWithSpriteFrameName("GJ_sFriendsIcon_001.png");
    icon->setScale(std::min(1.f, 16.f / std::max(1.f, icon->getContentSize().height)));
    icon->setPosition({68, 13.5f});
    bg->addChild(icon, 1);
    auto btn = CCMenuItemSpriteExtra::create(bg, target, handler);
    btn->setID("collab-button"_spr);
    return btn;
}

// Coluna direita do menu de pausa: pelo ID (node-ids) ou, sem ele, o menu mais a direita
CCMenu* findSettingsMenu(CCNode* layer) {
    if (auto m = typeinfo_cast<CCMenu*>(layer->getChildByID("settings-menu"))) return m;
    CCMenu* best = nullptr;
    for (auto child : CCArrayExt<CCNode*>(layer->getChildren())) {
        auto m = typeinfo_cast<CCMenu*>(child);
        if (m && m->getChildrenCount() >= 3 && (!best || m->getPositionX() > best->getPositionX())) best = m;
    }
    return best;
}

} // namespace

class $modify(CollabEditorUI, EditorUI) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorUI::init(editor)) return false;
        Session::get().onEditorCreated(editor);
        return true;
    }

    // desfazer/refazer mexem em objetos fora da selecao: confere tudo nos proximos frames
    void undoLastAction(CCObject* sender) {
        EditorUI::undoLastAction(sender);
        Session::get().requestFullScan();
    }
    void redoLastAction(CCObject* sender) {
        EditorUI::redoLastAction(sender);
        Session::get().requestFullScan();
    }
};

class $modify(CollabPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;
        auto btn = pauseStyleButton(this, menu_selector(CollabPauseLayer::onCollab));
        if (auto menu = findSettingsMenu(this)) {
            // logo abaixo do ultimo botao da coluna, com o mesmo espacamento
            float lowest = 1e9f, x = 41;
            for (auto item : CCArrayExt<CCNode*>(menu->getChildren())) {
                if (item->getPositionY() < lowest) { lowest = item->getPositionY(); x = item->getPositionX(); }
            }
            btn->setPosition({x, lowest - 32});
            menu->addChild(btn);
        } else {
            auto own = CCMenu::create();
            auto win = CCDirector::get()->getWinSize();
            own->setPosition({win.width - 50, 76});
            own->addChild(btn);
            addChild(own, 10);
        }
        return true;
    }

    void onCollab(CCObject*) {
        if (Session::get().active()) RoomPopup::create()->show();
        else HostPopup::create(m_editorLayer)->show();
    }

    // Save and Play: a sala continua; o jogador joga a versao salva neste momento
    void onSaveAndPlay(CCObject* sender) {
        Session::get().prepareForPlay();
        EditorPauseLayer::onSaveAndPlay(sender);
    }
};

// Sem foco o GD pausa o jogo inteiro (e a sala junto: o host para de responder e todos travam).
// Numa sala, continua rodando em segundo plano.
class $modify(CollabAppDelegate, AppDelegate) {
    void applicationDidEnterBackground() {
        // (o teste automatico abre dois GDs na mesma tela: nenhum dos dois pode pausar)
        if (Session::get().active() || Loader::get()->getLaunchArgument("livecollab-test")) return;
        AppDelegate::applicationDidEnterBackground();
    }
};

class $modify(CollabCreatorLayer, CreatorLayer) {
    bool init() {
        if (!CreatorLayer::init()) return false;

        // botao redondo no estilo do GD, com o nome embaixo
        auto icon = CCSprite::createWithSpriteFrameName("accountBtn_friends_001.png");
        icon->setScale(36.f / std::max(1.f, icon->getContentSize().height));
        auto label = CCLabelBMFont::create("Collab", "goldFont.fnt");
        label->setScale(0.42f);
        auto node = CCNode::create();
        node->setContentSize({44, 50});
        icon->setPosition({22, 30});
        label->setPosition({22, 6});
        node->addChild(icon);
        node->addChild(label);
        auto btn = CCMenuItemSpriteExtra::create(node, this, menu_selector(CollabCreatorLayer::onCollab));
        btn->setID("collab-button"_spr);

        if (auto menu = typeinfo_cast<CCMenu*>(getChildByID("bottom-left-menu"))) {
            menu->addChild(btn); // node-ids: junto com botoes de outros mods
            menu->updateLayout();
        } else {
            auto own = CCMenu::create();
            own->setPosition({30, 32});
            own->addChild(btn);
            addChild(own, 10);
        }
        return true;
    }

    void onCollab(CCObject*) {
        if (Session::get().active()) RoomPopup::create()->show();
        else JoinPopup::create()->show();
    }
};
