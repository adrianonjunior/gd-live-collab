// Interface: botao "Collab" no editor (hospedar / ver sala) e na tela Criar (entrar numa sala).
#include <Geode/Geode.hpp>
#include <Geode/modify/AppDelegate.hpp>
#include <Geode/modify/CreatorLayer.hpp>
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

    bool init() {
        if (!Popup::init(320, 250)) return false;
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
        if (!Session::get().host(port, m_nameIn->getString(), m_passIn->getString(), err)) {
            FLAlertLayer::create("Live Collab", err, "OK")->show();
            return;
        }
        auto ips = lc::Net::localIPv4s();
        Notification::create("Sala aberta: " + (ips.empty() ? "?" : ips[0]) + ":" + std::to_string(port),
                             NotificationIcon::Success)->show();
        onClose(nullptr);
    }

public:
    static HostPopup* create() {
        auto ret = new HostPopup();
        if (ret->init()) { ret->autorelease(); return ret; }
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
        addNote("A fase do host abre como uma fase nova sua.", 62);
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

class RoomPopup : public FormPopup {
    bool init() {
        if (!Popup::init(320, 220)) return false;
        auto& s = Session::get();
        bool host = s.role() == Session::Role::Host;
        setTitle(host ? "Live Collab - Sua sala" : "Live Collab - Sala");

        std::string text = "Jogadores:\n";
        for (auto& n : s.playerNames()) text += n + "\n";
        if (host) {
            text += "\nPasse para os amigos:\n";
            auto ips = lc::Net::localIPv4s();
            for (size_t i = 0; i < ips.size() && i < 3; ++i) text += ips[i] + ":" + std::to_string(s.port()) + "\n";
        }
        auto lbl = CCLabelBMFont::create(text.c_str(), "chatFont.fnt");
        lbl->setScale(0.7f);
        lbl->setAlignment(kCCTextAlignmentCenter);
        m_mainLayer->addChildAtPosition(lbl, Anchor::Center, {0, 10});

        addAction(host ? "Encerrar sala" : "Sair da sala", [this, host] {
            Session::get().leave(host ? "Sala encerrada" : "Voce saiu da sala");
            onClose(nullptr);
        });
        return true;
    }

public:
    static RoomPopup* create() {
        auto ret = new RoomPopup();
        if (ret->init()) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
};

CCMenu* collabButton(CCObject* target, SEL_MenuHandler handler, CCPoint pos) {
    auto spr = ButtonSprite::create("Collab", "bigFont.fnt", "GJ_button_04.png", 0.8f);
    spr->setScale(0.6f);
    auto btn = CCMenuItemSpriteExtra::create(spr, target, handler);
    auto menu = CCMenu::create();
    menu->addChild(btn);
    menu->setPosition(pos);
    menu->setID("live-collab-menu"_spr);
    return menu;
}

} // namespace

class $modify(CollabEditorUI, EditorUI) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorUI::init(editor)) return false;
        auto win = CCDirector::get()->getWinSize();
        addChild(collabButton(this, menu_selector(CollabEditorUI::onCollab), {win.width / 2, win.height - 44}), 100); // abaixo da barra de posicao do topo
        return true;
    }

    void onCollab(CCObject*) {
        if (Session::get().active()) RoomPopup::create()->show();
        else HostPopup::create()->show();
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

// Sem foco o GD pausa o jogo inteiro (e a sala junto: o host para de responder e todos travam).
// Numa sala, continua rodando em segundo plano.
class $modify(CollabAppDelegate, AppDelegate) {
    void applicationDidEnterBackground() {
        if (!Session::get().active()) AppDelegate::applicationDidEnterBackground();
    }
};

class $modify(CollabCreatorLayer, CreatorLayer) {
    bool init() {
        if (!CreatorLayer::init()) return false;
        auto win = CCDirector::get()->getWinSize();
        addChild(collabButton(this, menu_selector(CollabCreatorLayer::onCollab), {win.width - 45, win.height - 22}), 100);
        return true;
    }

    void onCollab(CCObject*) {
        if (Session::get().active()) RoomPopup::create()->show();
        else JoinPopup::create()->show();
    }
};
