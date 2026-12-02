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

void lcTestRoomWindow(int tab); // ui.cpp

namespace {
constexpr uint16_t kPort = 47999;
float kBotSeconds = 20.f; // --geode:livecollab-botseconds=<s>

class TestDriver : public CCObject {
public:
    std::string role;
    float t = 0, botStart = -1, nextAction = 0, playUntil = 0, savePlayUntil = 0;
    int plays = 0, savePlays = 0, quitLogged = 0, frames = 0, chats = 0;
    bool faultDone = false, kicked = false, jumped = false;
    float dumpAt = float(std::atoi(Loader::get()->getLaunchArgument("livecollab-dumpat").value_or("10").c_str()));
    bool quiet = Loader::get()->getLaunchArgument("livecollab-botmode").value_or("") == "quiet";
    bool noSavePlay = Loader::get()->getLaunchArgument("livecollab-nosaveplay").has_value();
    float maxDt = 0;
    bool quitting = false, editClicked = false, panLogged = false, panAfterLeaveLogged = false;
    bool started = false, dumped = false;
    std::mt19937 rng{std::random_device{}()};

    void update(float dt) override {
        auto& s = lc::Session::get();
        frames++;
        maxDt = std::max(maxDt, dt);
        if (int(t / 5.f) != int((t + dt) / 5.f)) {
            log::info("TEST {} t={:.0f} bot={:.0f} fps={:.0f} worstFrame={:.0f}ms {}", role, t, botStart, frames / 5.f, maxDt * 1000, s.debugInfo());
            frames = 0;
            maxDt = 0;
        }
        t += dt;
        // always through the scene on screen (never a stored GD pointer)
        auto scene = CCDirector::get()->getRunningScene();
        auto editor = scene ? scene->getChildByType<LevelEditorLayer>(0) : nullptr;
        auto playLayer = scene ? scene->getChildByType<PlayLayer>(0) : nullptr;

        if (role == "reopen") { reopen(editor); return; }
        if (role == "pastecheck") { pasteCheck(editor); return; }
        if (role == "replacecheck") { replaceCheck(editor); return; }
        if (role == "savecopy") { // the level as GD itself saves it (--geode:livecollab-out=<file>)
            if (!started) {
                started = true;
                auto level = GameLevelManager::get()->createNewLevel();
                std::ifstream in(*Loader::get()->getLaunchArgument("livecollab-level"), std::ios::binary);
                level->m_levelString = std::string(std::istreambuf_iterator<char>(in), {});
                CCDirector::get()->replaceScene(LevelEditorLayer::scene(level, false));
                return;
            }
            if (editor && editor->m_editorUI && !dumped && t > 6.f) {
                dumped = true;
                std::ofstream out(*Loader::get()->getLaunchArgument("livecollab-out"), std::ios::binary);
                out << ZipUtils::compressString(editor->getLevelString(), false, 0, 0);
                log::info("TEST: level saved by GD");
            }
            return;
        }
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
                // --geode:livecollab-level=<file with a compressed level string> (big real levels)
                if (auto file = Loader::get()->getLaunchArgument("livecollab-level")) {
                    std::ifstream in(*file, std::ios::binary);
                    level->m_levelString = std::string(std::istreambuf_iterator<char>(in), {});
                    log::info("TEST: loaded level file {} ({} bytes)", *file, level->m_levelString.size());
                }
                CCDirector::get()->replaceScene(LevelEditorLayer::scene(level, false));
            } else {
                // --geode:livecollab-ip=<host ip> to test across two PCs
                auto ip = Loader::get()->getLaunchArgument("livecollab-ip").value_or("127.0.0.1");
                s.join(ip, kPort, Loader::get()->getLaunchArgument("livecollab-name").value_or("Bot"), "");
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
        // --geode:livecollab-nohost: same bot, no room (is it the mod or GD?)
        if (role == "host" && botStart < 0 && Loader::get()->getLaunchArgument("livecollab-nohost")) { botStart = t + 3.f; savePlays = 1; }
        if (role == "host" && !s.active() && botStart < 0) {
            std::string err;
            if (!s.host(editor, kPort, "Host", "", err)) log::error("TEST: host failed: {}", err);
            // time for the client to join (--geode:livecollab-wait=<s>, default 10; "join" = when someone joins)
            auto wait = Loader::get()->getLaunchArgument("livecollab-wait").value_or("10");
            botStart = wait == "join" ? 1e9f : t + std::stof(wait);
        }
        // --geode:livecollab-players=<n>: start when that many are in the room (default 2)
        static size_t wanted = size_t(std::max(2, std::atoi(Loader::get()->getLaunchArgument("livecollab-players").value_or("2").c_str())));
        if (role == "host" && botStart > 1e8f && s.players().size() >= wanted) botStart = t + 4.f;
        if (role == "client" && botStart < 0 && s.active()) botStart = t + 4.f;
        if (botStart < 0 || t < botStart) return;

        bool playing = editor->m_playbackMode != PlaybackMode::Not;
        if (playing && (t >= playUntil || t >= botStart + kBotSeconds)) {
            editor->m_editorUI->onStopPlaytest(nullptr);
            log::info("TEST {}: stopped playtest ({} runs)", role, plays);
            return;
        }
        if (t < botStart + kBotSeconds) {
            if (Loader::get()->getLaunchArgument("livecollab-shots") && !editorShot && t > botStart + kBotSeconds - 3.f) {
                editorShot = true;
                shot("editor");
            }
            // host: the guest is view-only for a while (its edits must be undone by the host's corrections)
            if (role == "host" && s.players().size() >= 2) {
                uint32_t guest = std::prev(s.players().end())->first;
                bool want = t > botStart + 6.f && t < botStart + 10.f;
                if (s.players().at(guest).viewOnly != want) {
                    log::info("TEST host: guest {} view-only = {}", guest, want);
                    s.setViewOnly(guest, want);
                }
            }
            // client: the connection dies in the middle (kill = closed, freeze = silent), edits continue offline
            if (role == "client" && !faultDone && t > botStart + 8.f) {
                if (auto fault = Loader::get()->getLaunchArgument("livecollab-netfault")) {
                    faultDone = true;
                    log::info("TEST client: network fault '{}'", *fault);
                    s.testNetFault(*fault == "freeze");
                }
            }
            if (playing) return;
            if (t >= nextAction) {
                int r = rng() % 1000;
                // --geode:livecollab-botmode=quiet: only the Save and Play, no edits
                if (quiet && r >= 0) r = savePlays == 0 && t > botStart + (role == "host" ? 5.f : 9.f) ? 500 : 9999;
                if (r < 8) {
                    s.sendChat(fmt::format("msg {} from {}", ++chats, role));
                } else if (r < 16 && editor->m_objects->count() > 0) {
                    // "next free group": with two players each one only gets numbers of its own slot
                    int g = editor->getNextFreeGroupID({});
                    auto o = static_cast<GameObject*>(editor->m_objects->objectAtIndex(rng() % editor->m_objects->count()));
                    if (o->addToGroup(g) == 1) editor->addToGroup(o, g, false);
                    int slot = -1;
                    if (auto me = s.players().find(s.myId()); me != s.players().end()) slot = me->second.slot;
                    bool ok = s.players().size() < 2 || (g - 1) % lc::kMaxPlayers == slot;
                    log::info("TEST {}: next free group {} (slot {}) {}", role, g, slot, ok ? "ok" : "SLOT MISMATCH");
                } else if (r < 20) {
                    // play a bit in the editor while the other keeps editing
                    editor->m_editorUI->deselectAll();
                    editor->m_editorUI->onPlaytest(nullptr);
                    playUntil = t + 1.5f + (rng() % 20) / 10.f;
                    ++plays;
                    log::info("TEST {}: started playtest", role);
                } else if (r < 45 && !Loader::get()->getLaunchArgument("livecollab-actions")) {
                    changeSettings(editor);
                } else if (savePlays == 0 && !noSavePlay && t > botStart + (role == "host" ? 5.f : 9.f)) {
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
                } else if (r < 9999) {
                    botAction(editor);
                }
                nextAction = t + 0.02f + (rng() % 100) / 1000.f;
            }
            return;
        }
        // Sweep the camera across the whole level: GD only "activates" (draws) objects when they come on screen
        float after = t - (botStart + kBotSeconds);
        // "Go" in the players tab: the camera jumps to each other player
        if (!jumped && after > 1.f && s.active()) {
            jumped = true;
            for (auto& [id, p] : s.players()) {
                if (id == s.myId()) continue;
                auto before = editor->m_objectLayer->getPosition();
                bool ok = s.jumpTo(id);
                auto now = editor->m_objectLayer->getPosition();
                log::info("TEST {}: go to {} -> {} (camera {:.0f},{:.0f} -> {:.0f},{:.0f})", role, p.name, ok ? "ok" : "no position", before.x, before.y, now.x, now.y);
            }
        }
        // --geode:livecollab-shots: pictures of the room window tabs (%TEMP%\lc-shot-*.png)
        if (Loader::get()->getLaunchArgument("livecollab-shots") && s.active()) {
            static char const* names[] = {"players", "chat", "history"};
            if (shotStep < 6 && after > 2.f + shotStep * 0.6f) {
                if (shotStep % 2 == 0) lcTestRoomWindow(shotStep / 2);
                else shot(names[shotStep / 2]);
                ++shotStep;
            } else if (shotStep == 6 && after > 6.f) {
                lcTestRoomWindow(-1);
                ++shotStep;
            }
        }
        auto pan = [&](float phase) {
            float x = 60.f * phase * 40.f; // ~2400 units per second
            editor->m_objectLayer->setPosition({-std::fmod(x, 3600.f) * editor->m_objectLayer->getScale(), 0.f});
        };
        if (after > 2.f && after < 12.f) { if (!panLogged) { panLogged = true; log::info("TEST {}: sweeping the camera", role); } pan(after); }
        // host closes the room first (like the host's Save and Exit): the client is disconnected mid-edit
        // host: removes the last player who joined (kick), after everyone wrote its dump
        if (role == "host" && !kicked && after > 14.f && s.players().size() >= 2 && Loader::get()->getLaunchArgument("livecollab-kick")) {
            kicked = true;
            auto victim = std::prev(s.players().end());
            log::info("TEST host: kicking {} (id {})", victim->second.name, victim->first);
            s.kick(victim->first);
        }
        if (after > std::max(dumpAt + 5.f, role == "host" ? 30.f : 34.f) && s.active()) s.leave("test: leaving the room");
        if (after > 36.f && after < 46.f) pan(after);
        if (after > 46.f && !panAfterLeaveLogged) { panAfterLeaveLogged = true; log::info("TEST {}: swept the camera after leaving the room without a crash", role); }
        // dump while still in the room (settings come from the session), after everything settled
        // --geode:livecollab-dumpat=<s>: write the dump later (wait for players who started later)
        if (!dumped && after > dumpAt) {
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

    // Does creating objects from their strings give back the same strings? (--geode:livecollab-objects=<file>,
    // one object string per line). Logs which keys change.
    bool pasteDone = false;
    void pasteCheck(LevelEditorLayer* editor) {
        if (!started) {
            started = true;
            auto level = GameLevelManager::get()->createNewLevel();
            level->m_levelName = "LC test paste";
            CCDirector::get()->replaceScene(LevelEditorLayer::scene(level, false));
            return;
        }
        if (!editor || !editor->m_editorUI || pasteDone || t < 3.f) return;
        pasteDone = true;
        std::ifstream in(*Loader::get()->getLaunchArgument("livecollab-objects"));
        std::vector<std::string> inputs;
        for (std::string line; std::getline(in, line);) if (line.size() > 3) inputs.push_back(line);
        std::map<std::string, int> keyDiffs;
        int same = 0, differ = 0;
        auto keys = [](std::string const& s) {
            std::map<std::string, std::string> m;
            auto p = lc::split(s, ',');
            for (size_t i = 0; i + 1 < p.size(); i += 2) m[std::string(p[i])] = std::string(p[i + 1]);
            return m;
        };
        // batch mode (one call for everything, like the session does): --geode:livecollab-batch
        std::vector<GameObject*> batch;
        bool batched = Loader::get()->getLaunchArgument("livecollab-batch").has_value();
        if (batched) {
            std::string all;
            for (auto& str : inputs) all += str + ";";
            auto made = editor->createObjectsFromString(all, true, true);
            for (auto o : CCArrayExt<GameObject*>(made)) batch.push_back(o);
            log::info("TEST paste: batch of {} gave {} objects", inputs.size(), batch.size());
        }
        for (size_t i = 0; i < inputs.size(); ++i) {
            auto& str = inputs[i];
            GameObject* obj = nullptr;
            if (batched) {
                if (i >= batch.size()) break;
                obj = batch[i];
            } else {
                auto made = editor->createObjectsFromString(str + ";", true, true);
                if (!made || made->count() == 0) continue;
                obj = static_cast<GameObject*>(made->objectAtIndex(0));
            }
            std::string out = obj->getSaveString(editor);
            while (!out.empty() && out.back() == ';') out.pop_back();
            if (out == str) { ++same; continue; }
            ++differ;
            auto a = keys(str), b = keys(out);
            for (auto& [k, v] : a) if (!b.contains(k) || b[k] != v) keyDiffs[k]++;
            for (auto& [k, v] : b) if (!a.contains(k)) keyDiffs[k]++;
            if (differ <= 3) log::info("TEST paste: in  {}\nTEST paste: out {}", str.substr(0, 200), out.substr(0, 200));
        }
        std::string summary;
        for (auto& [k, n] : keyDiffs) summary += fmt::format(" {}:{}", k, n);
        log::info("TEST paste: {} same, {} differ; keys changed:{}", same, differ, summary);

        // replace check: create A, create B from the same string, remove A for good, then look at B
        // (what a remote edit does: the old version goes away, the new one stays)
        int replaced = 0, broken = 0;
        for (auto& str : inputs) {
            if (replaced >= 400) break;
            if (str.find(",57,") == std::string::npos) continue;
            auto a = editor->createObjectsFromString(str + ";", true, true);
            auto b = editor->createObjectsFromString(str + ";", true, true);
            if (!a || !b || !a->count() || !b->count()) continue;
            Ref<GameObject> oldObj = static_cast<GameObject*>(a->objectAtIndex(0));
            auto newObj = static_cast<GameObject*>(b->objectAtIndex(0));
            auto before = newObj->getSaveString(editor);
            editor->removeObject(oldObj, true);
            a->removeAllObjects();
            oldObj = nullptr; // freed here
            auto after = newObj->getSaveString(editor);
            ++replaced;
            if (after != before) {
                if (++broken <= 3) log::info("TEST paste: replace broke {}\n  before {}\n  after  {}", str.substr(0, 60), before.substr(0, 160), after.substr(0, 160));
            }
        }
        log::info("TEST paste: replace check {} objects, {} changed after the old one was freed", replaced, broken);
    }

    // Inside a big real level (--geode:livecollab-level): replace objects that have groups the way a
    // remote edit does (remove, then create from the same string) and look for corrupted group lists.
    std::vector<std::pair<Ref<GameObject>, std::string>> replaced;
    std::vector<Ref<GameObject>> graveyard;
    int replaceStep = 0;
    static bool badGroups(std::string const& s) {
        auto at = s.find(",57,");
        if (at == std::string::npos) return false;
        auto end = s.find(',', at + 4);
        for (auto g : lc::split(std::string_view(s).substr(at + 4, end == std::string::npos ? std::string::npos : end - at - 4), '.')) {
            int v = 0;
            if (!lc::parseNum(g, v) || v <= 0 || v > 9999) return true;
        }
        return false;
    }
    void replaceCheck(LevelEditorLayer* editor) {
        if (!started) {
            started = true;
            auto level = GameLevelManager::get()->createNewLevel();
            level->m_levelName = "LC test replace";
            if (auto file = Loader::get()->getLaunchArgument("livecollab-level")) {
                std::ifstream in(*file, std::ios::binary);
                level->m_levelString = std::string(std::istreambuf_iterator<char>(in), {});
            }
            CCDirector::get()->replaceScene(LevelEditorLayer::scene(level, false));
            return;
        }
        if (!editor || !editor->m_editorUI || t < 6.f) return;
        if (replaceStep == 0) {
            replaceStep = 1;
            std::vector<GameObject*> pick;
            for (auto o : CCArrayExt<GameObject*>(editor->m_objects))
                if (o->m_groupCount > 0 && o->m_objectID != 749) pick.push_back(o);
            std::shuffle(pick.begin(), pick.end(), rng);
            if (pick.size() > 3000) pick.resize(3000);
            int badNow = 0, badBefore = 0;
            for (auto old : pick) {
                std::string str = old->getSaveString(editor);
                while (!str.empty() && str.back() == ';') str.pop_back();
                badBefore += badGroups(str);
                graveyard.emplace_back(old); // keep_alive (like the session)
                editor->removeObject(old, true);
                auto made = editor->createObjectsFromString(str + ";", true, true);
                if (!made || !made->count()) continue;
                auto obj = static_cast<GameObject*>(made->objectAtIndex(0));
                std::string out = obj->getSaveString(editor);
                while (!out.empty() && out.back() == ';') out.pop_back();
                badNow += badGroups(out);
                replaced.push_back({obj, str});
            }
            log::info("TEST replace: {} replaced, bad groups before {}, right after {}", replaced.size(), badBefore, badNow);
            replaceStep = 2;
            reopenAt = t + 3.f;
            return;
        }
        if (replaceStep == 2 && t > reopenAt) {
            replaceStep = 3;
            int later = 0, differ = 0;
            for (auto& [obj, str] : replaced) {
                std::string out = obj->getSaveString(editor);
                while (!out.empty() && out.back() == ';') out.pop_back();
                later += badGroups(out);
                if (out != str && differ++ < 3) log::info("TEST replace: differs\n  in  {}\n  out {}", str.substr(0, 160), out.substr(0, 160));
            }
            log::info("TEST replace: 3 s later {} bad groups, {} differ from their string", later, differ);
        }
    }

    int shotStep = 0;
    bool editorShot = false;
    void shot(std::string const& name) {
        auto win = CCDirector::get()->getWinSize();
        // with a stencil buffer: text inputs use a clipping mask
        auto rt = CCRenderTexture::create(int(win.width), int(win.height), kCCTexture2DPixelFormat_RGBA8888, 0x88F0 /* GL_DEPTH24_STENCIL8 */);
        rt->begin();
        CCDirector::get()->getRunningScene()->visit();
        rt->end();
        auto img = rt->newCCImage(true);
        auto path = std::string(std::getenv("TEMP")) + "\\lc-shot-" + role + "-" + name + ".png";
        img->saveToFile(path.c_str(), false);
        img->release();
        log::info("TEST {}: screenshot {}", role, path);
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
        // --geode:livecollab-actions=<letters>: only these (c create, m move, s select+move, r rotate, d delete)
        static std::string only = Loader::get()->getLaunchArgument("livecollab-actions").value_or("");
        if (!only.empty()) {
            char a = only[rng() % only.size()];
            k = a == 'c' ? 0 : a == 'm' ? 40 : a == 's' ? 60 : a == 'r' ? 75 : a == 'd' ? 85 : 95;
            if (a == 'c' && n >= 5) n = 0; // force the create branch
        }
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
        auto& s = lc::Session::get();
        lines.insert(lines.begin(), "CONFIG " + s.debugSettings());
        log::info("TEST {}: chat={} history={} {}", role, s.chat().size(), s.history().size(), s.debugInfo());
        int shown = 0;
        for (auto it = s.history().rbegin(); it != s.history().rend() && shown < 6; ++it, ++shown)
            log::info("TEST {}: history: {} {} (x{})", role, it->name, it->verb, it->count);
        auto tag = Loader::get()->getLaunchArgument("livecollab-tag").value_or("");
        auto path = std::string(std::getenv("TEMP")) + "\\livecollab-" + role + (tag.empty() ? "" : "-" + tag) + ".txt";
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
            auto num = [](char const* arg, int def) { auto v = Loader::get()->getLaunchArgument(arg); return v ? std::atoi(v->c_str()) : def; };
            kBotSeconds = float(num("livecollab-botseconds", 20));
            lc::Net::setTestConditions(num("livecollab-lag", 0), num("livecollab-jitter", 0));
        }
        return true;
    }
};
