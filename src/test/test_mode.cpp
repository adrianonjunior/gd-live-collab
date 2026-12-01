// End-to-end test inside the game. Only built with -DLIVECOLLAB_TEST=ON.
// Open two GDs:  --geode:livecollab-test=host   and   --geode:livecollab-test=client
// Each opens the editor and connects, a bot edits for 20s at the same time as the other,
// and at the end each GD writes the level to %TEMP%\livecollab-<role>.txt for comparison.
#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>

#include "../session.hpp"

#include <algorithm>
#include <fstream>
#include <random>

using namespace geode::prelude;

namespace {
constexpr uint16_t kPort = 47999;
constexpr float kBotSeconds = 20.f;

class TestDriver : public CCObject {
public:
    std::string role;
    float t = 0, botStart = -1, nextAction = 0, playUntil = 0, savePlayUntil = 0;
    int plays = 0, savePlays = 0, quitLogged = 0;
    bool quitting = false, editClicked = false, panLogged = false, panAfterLeaveLogged = false;
    bool started = false, dumped = false;
    std::mt19937 rng{std::random_device{}()};

    void update(float dt) override {
        auto& s = lc::Session::get();
        if (int(t / 5.f) != int((t + dt) / 5.f)) log::info("TEST {} t={:.0f} bot={:.0f} {}", role, t, botStart, s.debugInfo());
        t += dt;
        // always through the scene on screen (never a stored GD pointer)
        auto scene = CCDirector::get()->getRunningScene();
        auto editor = scene ? scene->getChildByType<LevelEditorLayer>(0) : nullptr;
        auto playLayer = scene ? scene->getChildByType<PlayLayer>(0) : nullptr;

        if (role == "reopen") { reopen(editor); return; }
        if (!started) {
            started = true;
            if (role == "editpath") { // same path as a player: level screen -> Edit
                auto level = GameLevelManager::get()->createNewLevel();
                level->m_levelName = "LC test editpath";
                CCDirector::get()->replaceScene(EditLevelLayer::scene(level));
                return;
            }
            if (role == "host" || role == "dump") {
                auto level = GameLevelManager::get()->createNewLevel();
                level->m_levelName = "LC test host";
                CCDirector::get()->replaceScene(LevelEditorLayer::scene(level, false));
            } else {
                // --geode:livecollab-ip=<host ip> to test across two PCs
                auto ip = Loader::get()->getLaunchArgument("livecollab-ip").value_or("127.0.0.1");
                s.join(ip, kPort, "Bot", "");
            }
            return;
        }
        // Save and Play in progress: play a few seconds and go back to the editor
        if (playLayer) {
            if (t >= savePlayUntil && !quitting) {
                quitting = true;
                log::info("TEST {}: leaving Save and Play", role);
                playLayer->onQuit();
            }
            return;
        }
        quitting = false;
        // level screen (after leaving Save and Play): click Edit, like a player would
        if (auto edit = scene ? scene->getChildByType<EditLevelLayer>(0) : nullptr) {
            if (!editClicked && (role != "editpath" || t > 3.f)) {
                editClicked = true;
                log::info("TEST {}: level screen, clicking Edit", role);
                edit->onEdit(nullptr);
            }
            return;
        }
        editClicked = false;
        if (!editor && scene && quitLogged < 12 && int(t * 2) != int((t - dt) * 2)) {
            ++quitLogged;
            std::string kids;
            for (auto ch : CCArrayExt<CCNode*>(scene->getChildren())) kids += std::string(typeid(*ch).name()) + " ";
            log::info("TEST {}: scene {} children: {}", role, typeid(*scene).name(), kids);
        }
        if (!editor || !editor->m_editorUI) return;
        if (role == "dump" || role == "editpath") {
            if (!dumped && (role == "editpath" || t > 3.f)) { dumped = true; dumpUI(editor); }
            return;
        }
        if (role == "host" && !s.active() && botStart < 0) {
            std::string err;
            if (!s.host(editor, kPort, "Host", "", err)) log::error("TEST: host failed: {}", err);
            // time for the client to join (--geode:livecollab-wait=<s>, default 10; "join" = when someone joins)
            auto wait = Loader::get()->getLaunchArgument("livecollab-wait").value_or("10");
            botStart = wait == "join" ? 1e9f : t + std::stof(wait);
        }
        if (role == "host" && botStart > 1e8f && s.players().size() >= 2) botStart = t + 4.f;
        if (role == "client" && botStart < 0 && s.active()) botStart = t + 4.f;
        if (botStart < 0 || t < botStart) return;

        bool playing = editor->m_playbackMode != PlaybackMode::Not;
        if (playing && (t >= playUntil || t >= botStart + kBotSeconds)) {
            editor->m_editorUI->onStopPlaytest(nullptr);
            log::info("TEST {}: stopped playtest ({} runs)", role, plays);
            return;
        }
        if (t < botStart + kBotSeconds) {
            if (playing) return;
            if (t >= nextAction) {
                int r = rng() % 1000;
                if (r < 20) {
                    // play a bit in the editor while the other keeps editing
                    editor->m_editorUI->deselectAll();
                    editor->m_editorUI->onPlaytest(nullptr);
                    playUntil = t + 1.5f + (rng() % 20) / 10.f;
                    ++plays;
                    log::info("TEST {}: started playtest", role);
                } else if (r < 45) {
                    changeSettings(editor);
                } else if (savePlays == 0 && t > botStart + (role == "host" ? 5.f : 9.f)) {
                    // real Save and Play: leave the editor, play the saved version and come back
                    ++savePlays;
                    savePlayUntil = t + 4.f;
                    editor->m_editorUI->deselectAll();
                    editor->m_editorUI->onPause(nullptr);
                    if (auto pause = findPause(editor)) {
                        log::info("TEST {}: Save and Play ({}x)", role, savePlays);
                        pause->onSaveAndPlay(nullptr);
                    } else {
                        log::error("TEST {}: pause menu not found", role);
                    }
                } else {
                    botAction(editor);
                }
                nextAction = t + 0.02f + (rng() % 100) / 1000.f;
            }
            return;
        }
        // Sweep the camera across the whole level: GD only "activates" (draws) objects when they come on screen
        float after = t - (botStart + kBotSeconds);
        auto pan = [&](float phase) {
            float x = 60.f * phase * 40.f; // ~2400 units per second
            editor->m_objectLayer->setPosition({-std::fmod(x, 3600.f) * editor->m_objectLayer->getScale(), 0.f});
        };
        if (after > 2.f && after < 12.f) { if (!panLogged) { panLogged = true; log::info("TEST {}: sweeping the camera", role); } pan(after); }
        // host closes the room first (like the host's Save and Exit): the client is disconnected mid-edit
        if (after > (role == "host" ? 12.f : 17.f) && s.active()) s.leave("test: leaving the room");
        if (after > 18.f && after < 28.f) pan(after);
        if (after > 28.f && !panAfterLeaveLogged) { panAfterLeaveLogged = true; log::info("TEST {}: swept the camera after leaving the room without a crash", role); }
        if (!dumped && t > botStart + kBotSeconds + 15.f) {
            dumped = true;
            editor->m_editorUI->deselectAll();
            dump(editor);
        }
    }

    // Editor -> level screen -> editor again, then OBJ-colored (1004) spikes on screen. A closed
    // editor that the mod kept alive used to be destroyed inside the new one's init, clearing
    // GameManager::m_gameLayer and crashing in GameObject::shouldBlendColor.
    Ref<GJGameLevel> reopenLevel;
    int reopenStep = 0;
    float reopenAt = 0;
    void reopen(LevelEditorLayer* editor) {
        if (t < reopenAt) return;
        auto gm = GameManager::get();
        switch (reopenStep) {
        case 0: case 2:
            if (!reopenLevel) { reopenLevel = GameLevelManager::get()->createNewLevel(); reopenLevel->m_levelName = "LC test reopen"; }
            CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, LevelEditorLayer::scene(reopenLevel, false)));
            break;
        case 1:
            if (!editor) return;
            CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, EditLevelLayer::scene(reopenLevel)));
            break;
        case 3:
            if (!editor) return;
            log::info("TEST reopen: gm.gameLayer={} editor={}", (void*)gm->m_gameLayer, (void*)editor);
            for (int i = 0; i < 60; ++i) editor->createObject(8, CCPoint(15.f + 30.f * i, 105.f), false);
            break;
        default:
            if (!editor) return;
            editor->m_objectLayer->setPosition({-std::fmod(t * 600.f, 1800.f) * editor->m_objectLayer->getScale(), 0.f});
            if (reopenStep == 40) log::info("TEST reopen: OK, no crash (gm.gameLayer={})", (void*)gm->m_gameLayer);
            if (reopenStep > 40) return;
        }
        ++reopenStep;
        reopenAt = t + (reopenStep < 4 ? 2.5f : 0.1f);
    }

    static EditorPauseLayer* findPause(LevelEditorLayer* editor) {
        auto scene = CCDirector::get()->getRunningScene();
        if (auto p = scene->getChildByType<EditorPauseLayer>(0)) return p;
        return editor->getChildByType<EditorPauseLayer>(0);
    }

    // mode, speed, mini and background color: must arrive identical on the other player
    void changeSettings(LevelEditorLayer* editor) {
        auto lso = editor->m_levelSettings;
        lso->m_startMode = int(rng() % 7);
        lso->m_startSpeed = static_cast<Speed>(rng() % 4);
        lso->m_startMini = rng() % 2;
        editor->m_level->m_songID = 0; // random official song
        editor->m_level->m_audioTrack = int(rng() % 20);
        // background color the way GD's color screen does it: the channel's "from" color, in the level settings
        if (auto bg = lso->m_effectManager ? lso->m_effectManager->getColorAction(1000) : nullptr) {
            bg->m_fromColor = ccColor3B{GLubyte(rng() % 256), GLubyte(rng() % 256), GLubyte(rng() % 256)};
            editor->levelSettingsUpdated();
        }
        log::info("TEST {}: changed settings (mode {}, mini {})", role, lso->m_startMode, lso->m_startMini);
    }

    void botAction(LevelEditorLayer* editor) {
        auto ui = editor->m_editorUI;
        auto objs = editor->m_objects;
        int n = objs->count();
        int k = rng() % 100;
        auto randomObj = [&] { return static_cast<GameObject*>(objs->objectAtIndex(rng() % n)); };
        if (k < 35 || n < 5) {
            static int const ids[] = {1, 2, 3, 4, 8, 39, 211, 1764, 899};
            CCPoint pos(15.f + 30.f * (rng() % 100), 105.f + 30.f * (rng() % 15));
            editor->createObject(ids[rng() % 9], pos, false);
        } else if (k < 55) {
            ui->moveObject(randomObj(), CCPoint(30.f * (int(rng() % 5) - 2), 30.f * (int(rng() % 5) - 2)));
        } else if (k < 70) {
            ui->deselectAll();
            auto o = randomObj();
            ui->selectObject(o, true);
            ui->moveObject(o, CCPoint(15, 0));
        } else if (k < 80) {
            auto arr = CCArray::create();
            arr->addObject(randomObj());
            ui->rotateObjects(arr, 90.f, static_cast<GameObject*>(arr->objectAtIndex(0))->getPosition(), false);
        } else if (k < 93) {
            auto o = randomObj();
            if (o->m_isSelected) ui->deselectObject(o);
            editor->removeObject(o, false);
        } else if (k < 97) {
            ui->deselectAll();
        } else {
            ui->undoLastAction(nullptr);
        }
    }

    // Node tree (to place buttons in GD's style)
    static std::string frameName(CCSprite* spr) {
        auto cache = CCSpriteFrameCache::sharedSpriteFrameCache();
        for (auto [key, fr] : CCDictionaryExt<std::string, CCSpriteFrame*>(cache->m_pSpriteFrames)) {
            if (fr->getTexture() == spr->getTexture() && fr->getRect().equals(spr->getTextureRect())) return key;
        }
        return "";
    }
    static void dumpNode(std::ofstream& f, CCNode* n, int depth) {
        auto p = n->getPosition();
        auto c = n->getContentSize();
        f << std::string(depth * 2, ' ') << typeid(*n).name() << " id=" << n->getID() << " pos=" << p.x << "," << p.y
          << " size=" << c.width << "x" << c.height << " scale=" << n->getScale() << " z=" << n->getZOrder();
        if (auto l = typeinfo_cast<CCLabelBMFont*>(n)) f << " text=\"" << l->getString() << "\"";
        if (auto s = typeinfo_cast<CCSprite*>(n)) f << " frame=" << frameName(s);
        if (auto b = typeinfo_cast<CCSpriteBatchNode*>(n)) {
            for (auto [key, tex] : CCDictionaryExt<std::string, CCTexture2D*>(CCTextureCache::sharedTextureCache()->m_pTextures))
                if (tex == b->getTexture()) f << " texture=" << key;
            if (b->getChildrenCount()) f << " rect0=" << static_cast<CCSprite*>(b->getChildren()->objectAtIndex(0))->getTextureRect().origin.x
                << "," << static_cast<CCSprite*>(b->getChildren()->objectAtIndex(0))->getTextureRect().origin.y;
        }
        f << "\n";
        if (depth < 7) for (auto ch : CCArrayExt<CCNode*>(n->getChildren())) dumpNode(f, ch, depth + 1);
    }
    void dumpUI(LevelEditorLayer* editor) {
        std::ofstream f(std::string(std::getenv("TEMP")) + "\\livecollab-dump.txt");
        auto win = CCDirector::get()->getWinSize();
        f << "win=" << win.width << "x" << win.height << "\n== EditorPauseLayer\n";
        dumpNode(f, EditorPauseLayer::create(editor), 0);
        f << "== CreatorLayer\n";
        dumpNode(f, CreatorLayer::create(), 0);
        log::info("TEST: UI dump written");
    }

    void dump(LevelEditorLayer* editor) {
        std::vector<std::string> lines;
        for (auto o : CCArrayExt<GameObject*>(editor->m_objects)) lines.push_back(o->getSaveString(editor));
        std::sort(lines.begin(), lines.end());
        lines.insert(lines.begin(), "CONFIG " + lc::Session::get().debugSettings());
        auto path = std::string(std::getenv("TEMP")) + "\\livecollab-" + role + ".txt";
        std::ofstream f(path);
        for (auto& l : lines) f << l << "\n";
        log::info("TEST: {} objects written to {}", lines.size(), path);
    }
};

TestDriver* g_driver = nullptr;
}

class $modify(MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        auto role = Loader::get()->getLaunchArgument("livecollab-test");
        if (role && !g_driver) {
            g_driver = new TestDriver();
            g_driver->role = *role;
            CCDirector::get()->getScheduler()->scheduleUpdateForTarget(g_driver, 0, false);
            log::info("TEST: mode {}", *role);
        }
        return true;
    }
};
