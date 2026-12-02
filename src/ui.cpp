// UI: "Collab" button in the editor pause menu (host / room) and on the Create screen (join),
// the room window (players, chat, history) and the hooks (Save and Play, object removal, next free IDs, background).
#include <Geode/Geode.hpp>
#include <Geode/modify/AppDelegate.hpp>
#include <Geode/modify/CreatorLayer.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>

#include "session.hpp"
#include "util.hpp"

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

std::string ago(int64_t time) {
    auto s = (lc::nowMs() - time) / 1000;
    if (s < 10) return "now";
    if (s < 60) return fmt::format("{}s", s);
    if (s < 3600) return fmt::format("{}m", s / 60);
    return fmt::format("{}h", s / 3600);
}

CCLabelBMFont* label(std::string const& text, char const* font, float scale, ccColor3B color = {255, 255, 255}) {
    auto l = CCLabelBMFont::create(text.c_str(), font);
    l->setScale(scale);
    l->setColor(color);
    return l;
}

Button* smallButton(char const* text, char const* texture, Function<void()> cb) {
    auto spr = ButtonSprite::create(text, 0, false, "bigFont.fnt", texture, 22, 0.45f);
    spr->setScale(0.62f);
    return Button::createWithNode(spr, [cb = std::move(cb)](Button*) mutable { cb(); });
}

class FormPopup : public Popup {
protected:
    float m_rowY = -50;

    TextInput* addRow(char const* text, std::string value, char const* placeholder) {
        auto lbl = label(text, "goldFont.fnt", 0.5f);
        lbl->setAnchorPoint({1.f, 0.5f});
        m_mainLayer->addChildAtPosition(lbl, Anchor::Top, {-55, m_rowY});
        auto input = TextInput::create(170, placeholder);
        input->setString(value);
        input->setScale(0.8f);
        m_mainLayer->addChildAtPosition(input, Anchor::Top, {35, m_rowY});
        m_rowY -= 34;
        return input;
    }

    Button* addAction(char const* text, Function<void()> cb) {
        auto btn = Button::createWithNode(ButtonSprite::create(text), [cb = std::move(cb)](Button*) mutable { cb(); });
        m_mainLayer->addChildAtPosition(btn, Anchor::Bottom, {0, 28});
        return btn;
    }

    CCLabelBMFont* addNote(std::string const& text, float y) {
        auto note = label(text, "chatFont.fnt", 0.65f);
        note->setAlignment(kCCTextAlignmentCenter);
        m_mainLayer->addChildAtPosition(note, Anchor::Bottom, {0, y});
        return note;
    }
};

class HostPopup : public FormPopup {
    TextInput *m_nameIn, *m_portIn, *m_passIn;
    LevelEditorLayer* m_editor;

    bool init(LevelEditorLayer* editor) {
        if (!Popup::init(320, 250)) return false;
        m_editor = editor;
        setTitle("Live Collab - Host");
        m_nameIn = addRow("Name", savedName(), "Your name");
        m_nameIn->setMaxCharCount(20);
        m_portIn = addRow("Port", Mod::get()->getSavedValue<std::string>("port", "7777"), "7777");
        m_portIn->setCommonFilter(CommonFilter::Uint);
        m_portIn->setMaxCharCount(5);
        m_passIn = addRow("Password", "", "(optional)");
        m_passIn->setPasswordMode(true);

        auto ips = lc::Net::localIPv4s();
        std::string note = "Your IPs (Radmin/Tailscale first):\n";
        for (size_t i = 0; i < ips.size() && i < 3; ++i) note += ips[i] + "  ";
        addNote(note, 70);
        addAction("Host", [this] { onHost(); });
        return true;
    }

    void onHost() {
        uint16_t port;
        if (!parsePort(m_portIn->getString(), port)) {
            FLAlertLayer::create("Live Collab", "Invalid port (use 1024 to 65535).", "OK")->show();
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
        Notification::create("Room open: " + (ips.empty() ? "?" : ips[0]) + ":" + std::to_string(port),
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
        setTitle("Live Collab - Join");
        m_nameIn = addRow("Name", savedName(), "Your name");
        m_nameIn->setMaxCharCount(20);
        m_ipIn = addRow("Host IP", Mod::get()->getSavedValue<std::string>("ip", ""), "26.x.x.x or 100.x.x.x");
        m_ipIn->setFilter("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-");
        m_ipIn->setMaxCharCount(64);
        m_portIn = addRow("Port", Mod::get()->getSavedValue<std::string>("port", "7777"), "7777");
        m_portIn->setCommonFilter(CommonFilter::Uint);
        m_portIn->setMaxCharCount(5);
        m_passIn = addRow("Password", "", "(if any)");
        m_passIn->setPasswordMode(true);
        addNote("The host's level opens as \"Collab <host>\" in your levels.", 62);
        addAction("Join", [this] { onJoin(); });
        return true;
    }

    void onJoin() {
        uint16_t port;
        auto ip = m_ipIn->getString();
        if (ip.empty() || !parsePort(m_portIn->getString(), port)) {
            FLAlertLayer::create("Live Collab", "Enter the host's IP and port.", "OK")->show();
            return;
        }
        if (Session::get().active()) {
            FLAlertLayer::create("Live Collab", "You are already in a room.", "OK")->show();
            return;
        }
        Mod::get()->setSavedValue("name", m_nameIn->getString());
        Mod::get()->setSavedValue("ip", ip);
        Mod::get()->setSavedValue("port", m_portIn->getString());
        Session::get().join(ip, port, m_nameIn->getString(), m_passIn->getString());
        Notification::create("Connecting to " + ip + "...", NotificationIcon::Loading)->show();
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

// The room window: Players (status, ping, go to, host controls), Chat and History. Refreshes itself.
class RoomPopup : public FormPopup {
    enum Tab { Players, Chat, History };
    Tab m_tab = Players;
    CCNode* m_list = nullptr;
    CCNode* m_tabs = nullptr;
    CCNode* m_bottom = nullptr;
    TextInput* m_chatIn = nullptr;
    bool m_host = false;
    size_t m_shownChat = size_t(-1), m_shownHistory = size_t(-1);

    bool init() {
        if (!Popup::init(380, 280)) return false;
        m_host = Session::get().role() == Session::Role::Host;
        setTitle("Collab Room");

        m_tabs = CCNode::create();
        m_mainLayer->addChildAtPosition(m_tabs, Anchor::Top, {0, -44});
        m_list = CCNode::create();
        m_list->setContentSize({350, 160});
        m_list->setAnchorPoint({0.5f, 1.f});
        m_mainLayer->addChildAtPosition(m_list, Anchor::Top, {0, -62});
        m_bottom = CCNode::create();
        m_mainLayer->addChildAtPosition(m_bottom, Anchor::Bottom, {0, 0});
        showTab(Players);
        schedule(schedule_selector(RoomPopup::tick), 0.5f);
        return true;
    }

    void showTab(Tab tab) {
        m_tab = tab;
        m_shownChat = m_shownHistory = size_t(-1);
        m_tabs->removeAllChildren();
        char const* names[] = {"Players", "Chat", "History"};
        for (int i = 0; i < 3; ++i) {
            std::string text = names[i];
            if (i == Chat && Session::get().unreadChat() > 0 && tab != Chat) text += fmt::format(" ({})", Session::get().unreadChat());
            auto btn = smallButton(text.c_str(), i == tab ? "GJ_button_02.png" : "GJ_button_04.png", [this, i] { showTab(Tab(i)); });
            btn->setPosition({(i - 1) * 110.f, 0});
            m_tabs->addChild(btn);
        }

        m_bottom->removeAllChildren();
        m_chatIn = nullptr;
        if (tab == Players) {
            if (m_host) {
                std::string addr = "Share with friends:  ";
                auto ips = lc::Net::localIPv4s();
                for (size_t i = 0; i < ips.size() && i < 2; ++i) addr += ips[i] + ":" + std::to_string(Session::get().port()) + "   ";
                auto note = label(addr, "chatFont.fnt", 0.6f);
                note->setPosition({0, 56});
                m_bottom->addChild(note);
            }
            auto leave = Button::createWithNode(ButtonSprite::create(m_host ? "Close room" : "Leave room"), [this](Button*) {
                Session::get().leave(m_host ? "Room closed" : "You left the room");
                onClose(nullptr);
            });
            leave->setPosition({0, 26});
            m_bottom->addChild(leave);
        } else if (tab == Chat) {
            m_chatIn = TextInput::create(260, "Say something...");
            m_chatIn->setMaxCharCount(int(lc::kMaxChat));
            m_chatIn->setScale(0.85f);
            m_chatIn->setPosition({-40, 26});
            m_bottom->addChild(m_chatIn);
            auto send = smallButton("Send", "GJ_button_01.png", [this] { sendChat(); });
            send->setScale(1.3f);
            send->setPosition({140, 26});
            m_bottom->addChild(send);
        }
        refresh();
    }

    void sendChat() {
        if (!m_chatIn) return;
        auto text = m_chatIn->getString();
        if (lc::sanitizeChat(text).empty()) return;
        Session::get().sendChat(text);
        m_chatIn->setString("");
        refresh();
    }

    void tick(float) {
        if (!Session::get().active()) { onClose(nullptr); return; }
        refresh();
    }

    void refresh() {
        auto& s = Session::get();
        if (!s.active()) return;
        if (m_tab == Players) return refreshPlayers();
        if (m_tab == Chat) {
            s.markChatRead();
            if (m_shownChat == s.chat().size()) return;
            m_shownChat = s.chat().size();
            return refreshChat();
        }
        if (m_shownHistory == s.history().size() && !s.history().empty() && lc::nowMs() - s.history().back().time > 10000) return;
        m_shownHistory = s.history().size();
        refreshHistory();
    }

    void addText(std::string const& text, char const* font, float scale, float x, float y, ccColor3B color, float anchorX, float maxWidth = 0) {
        auto l = label(text, font, scale, color);
        if (maxWidth > 0) l->limitLabelWidth(maxWidth, scale, 0.2f);
        l->setAnchorPoint({anchorX, 0.5f});
        l->setPosition({x, y});
        m_list->addChild(l);
    }

    void refreshPlayers() {
        auto& s = Session::get();
        m_list->removeAllChildren();
        float y = 152;
        addText("Player", "goldFont.fnt", 0.5f, 6, y, {255, 255, 255}, 0);
        addText("Status", "goldFont.fnt", 0.5f, 165, y, {255, 255, 255}, 0.5f);
        addText("Ping", "goldFont.fnt", 0.5f, 225, y, {255, 255, 255}, 0.5f);
        y -= 24;
        for (auto& [id, p] : s.players()) {
            bool me = id == s.myId(), isHost = id == lc::SyncEngine::kHostId;
            std::string name = p.name + (isHost ? " (host)" : "") + (me ? " (you)" : "");
            std::string state = p.state == 'T' ? "testing" : p.state == 'J' ? "playing" : "editing";
            if (p.viewOnly) state = "view only";
            ccColor3B stateColor = p.viewOnly ? ccColor3B{180, 180, 180} : p.state == 'E' ? ccColor3B{150, 255, 150} : ccColor3B{255, 210, 90};
            std::string ping = isHost ? "host" : p.ping < 0 ? "--" : std::to_string(p.ping) + " ms";
            addText(name, "bigFont.fnt", 0.36f, 6, y, lc::colorFor(id), 0, 125);
            addText(state, "bigFont.fnt", 0.34f, 165, y, stateColor, 0.5f);
            addText(ping, "bigFont.fnt", 0.34f, 225, y, {200, 220, 255}, 0.5f);

            float x = 272;
            if (!me && s.attached()) {
                auto go = smallButton("Go", "GJ_button_01.png", [id] {
                    if (!Session::get().jumpTo(id)) Notification::create("No position for that player yet", NotificationIcon::Info)->show();
                });
                go->setPosition({x, y});
                m_list->addChild(go);
            }
            if (m_host && !isHost) {
                bool vo = p.viewOnly;
                auto view = smallButton(vo ? "Edit" : "View", "GJ_button_05.png", [id, vo] { Session::get().setViewOnly(id, !vo); });
                view->setPosition({x + 34, y});
                m_list->addChild(view);
                auto kick = smallButton("Kick", "GJ_button_06.png", [id, name = p.name] {
                    createQuickPopup("Live Collab", "Remove <cy>" + name + "</c> from the room?", "Cancel", "Remove",
                                     [id](auto, bool yes) { if (yes) Session::get().kick(id); });
                });
                kick->setPosition({x + 68, y});
                m_list->addChild(kick);
            }
            y -= 24;
        }
        if (s.reconnecting()) addText("Connection lost, reconnecting...", "chatFont.fnt", 0.6f, 175, 8, {255, 200, 120}, 0.5f);
        else if (m_host) addText("View = can only watch.  Kick = remove from the room.", "chatFont.fnt", 0.5f, 175, 8, {180, 180, 180}, 0.5f);
    }

    void refreshChat() {
        auto& s = Session::get();
        m_list->removeAllChildren();
        // newest at the bottom; long messages wrap
        std::vector<std::pair<std::string, ccColor3B>> lines;
        for (auto& c : s.chat()) {
            std::string text = c.name + ": " + c.text;
            for (size_t i = 0; i < text.size(); i += 62) lines.push_back({text.substr(i, 62), lc::colorFor(c.from)});
        }
        size_t start = lines.size() > 11 ? lines.size() - 11 : 0;
        float y = 152;
        if (lines.empty()) addText("No messages yet. Say hi!", "chatFont.fnt", 0.7f, 175, 90, {180, 180, 180}, 0.5f);
        for (size_t i = start; i < lines.size(); ++i, y -= 14) addText(lines[i].first, "chatFont.fnt", 0.62f, 6, y, lines[i].second, 0);
    }

    void refreshHistory() {
        auto& s = Session::get();
        m_list->removeAllChildren();
        auto& h = s.history();
        float y = 152;
        if (h.empty()) addText("Nothing happened yet.", "chatFont.fnt", 0.7f, 175, 90, {180, 180, 180}, 0.5f);
        int shown = 0;
        for (auto it = h.rbegin(); it != h.rend() && shown < 11; ++it, ++shown, y -= 14) {
            std::string verb = it->verb.find("{}") != std::string::npos ? fmt::format(fmt::runtime(it->verb), it->count) : it->verb;
            if (it->count == 1) if (auto p = verb.find("1 objects"); p != std::string::npos) verb.replace(p, 9, "1 object");
            std::string who = it->who == s.myId() ? "You" : it->name;
            addText(ago(it->time), "chatFont.fnt", 0.6f, 6, y, {160, 160, 160}, 0);
            addText(who + " " + verb, "chatFont.fnt", 0.62f, 40, y, lc::colorFor(it->who), 0, 300);
        }
    }

public:
    static RoomPopup* create() {
        auto ret = new RoomPopup();
        if (ret->init()) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
    void selectTab(int tab) { showTab(Tab(tab)); }
    void closeWindow() { onClose(nullptr); }
};

geode::Ref<RoomPopup> g_testWindow;

// Same look as the right-column buttons of the editor pause menu (Settings, Export, Help...)
CCMenuItemSpriteExtra* pauseStyleButton(CCObject* target, SEL_MenuHandler handler) {
    auto bg = CCScale9Sprite::create("GJ_button_05.png");
    bg->setContentSize({82, 26});
    auto text = CCLabelBMFont::create("Collab", "bigFont.fnt");
    text->limitLabelWidth(50, 0.45f, 0.1f);
    text->setPosition({32.5f, 14});
    bg->addChild(text, 1);
    auto icon = CCSprite::createWithSpriteFrameName("GJ_sFriendsIcon_001.png");
    icon->setScale(std::min(1.f, 16.f / std::max(1.f, icon->getContentSize().height)));
    icon->setPosition({68, 13.5f});
    bg->addChild(icon, 1);
    auto btn = CCMenuItemSpriteExtra::create(bg, target, handler);
    btn->setID("collab-button"_spr);
    return btn;
}

// Right column of the pause menu: by ID (node-ids) or, without it, the right-most menu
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

// test mode: open / switch / close the room window (tab: 0 players, 1 chat, 2 history, -1 close)
void lcTestRoomWindow(int tab) {
    if (tab < 0) {
        if (g_testWindow) g_testWindow->closeWindow();
        g_testWindow = nullptr;
        return;
    }
    if (!g_testWindow) {
        g_testWindow = RoomPopup::create();
        g_testWindow->show();
    }
    g_testWindow->selectTab(tab);
}

class $modify(CollabEditorUI, EditorUI) {
    // undo/redo touch objects outside the selection: check everything over the next frames
    void undoLastAction(CCObject* sender) {
        EditorUI::undoLastAction(sender);
        Session::get().requestFullScan();
    }
    void redoLastAction(CCObject* sender) {
        EditorUI::redoLastAction(sender);
        Session::get().requestFullScan();
    }
};

class $modify(CollabEditorLayer, LevelEditorLayer) {
    // every removal (including objects GD removes together with others) reaches the session right away
    void removeObject(GameObject* obj, bool noUndo) {
        Ref<GameObject> keep = obj; // GD may release it inside; the session still needs the address
        LevelEditorLayer::removeObject(obj, noUndo);
        Session::get().onObjectRemoved(this, obj);
    }

    // "Next free group": with friends in the room each player only gets numbers of its own slot
    // (slot 0: 1, 6, 11...; slot 1: 2, 7, 12...), so two players never get the same group at once.
    int getNextFreeGroupID(std::unordered_set<int> const& exclude) {
        int first = LevelEditorLayer::getNextFreeGroupID(exclude);
        auto& s = Session::get();
        if (!s.slotsActive() || first <= 0) return first;
        auto used = [&](int n) {
            return exclude.contains(n) || (size_t(n) < m_groups.size() && m_groups[n] && m_groups[n]->count() > 0);
        };
        for (int n = first; n < 10000; ++n)
            if ((n - 1) % lc::kMaxPlayers == s.mySlot() && !used(n)) return n;
        return first;
    }
};

class $modify(CollabPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;
        auto btn = pauseStyleButton(this, menu_selector(CollabPauseLayer::onCollab));
        if (auto menu = findSettingsMenu(this)) {
            // right below the last button of the column, same spacing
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

    // Save and Play: the room stays open; the player plays the version saved right now
    void onSaveAndPlay(CCObject* sender) {
        Session::get().prepareForPlay();
        EditorPauseLayer::onSaveAndPlay(sender);
    }
};

// Unfocused, GD pauses the whole game (and the room with it: the host stops answering and everyone freezes).
// In a room, keep running in the background.
class $modify(CollabAppDelegate, AppDelegate) {
    void applicationDidEnterBackground() {
        // (the automated test opens two GDs on the same screen: neither may pause)
        if (Session::get().active() || Loader::get()->getLaunchArgument("livecollab-test")) return;
        AppDelegate::applicationDidEnterBackground();
    }
};

class $modify(CollabCreatorLayer, CreatorLayer) {
    bool init() {
        if (!CreatorLayer::init()) return false;

        // round GD-style button with the name below
        auto icon = CCSprite::createWithSpriteFrameName("accountBtn_friends_001.png");
        icon->setScale(36.f / std::max(1.f, icon->getContentSize().height));
        auto text = label("Collab", "goldFont.fnt", 0.42f);
        auto node = CCNode::create();
        node->setContentSize({44, 50});
        icon->setPosition({22, 30});
        text->setPosition({22, 6});
        node->addChild(icon);
        node->addChild(text);
        auto btn = CCMenuItemSpriteExtra::create(node, this, menu_selector(CollabCreatorLayer::onCollab));
        btn->setID("collab-button"_spr);

        if (auto menu = typeinfo_cast<CCMenu*>(getChildByID("bottom-left-menu"))) {
            menu->addChild(btn); // node-ids: alongside other mods' buttons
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
