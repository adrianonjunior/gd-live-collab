// Teste ponta a ponta dentro do jogo. So entra no build com -DLIVECOLLAB_TEST=ON.
// Abra dois GDs:  --geode:livecollab-test=host   e   --geode:livecollab-test=client
// Cada um abre o editor, conecta, um bot edita por 20s ao mesmo tempo que o outro,
// e no fim cada GD grava a fase em %TEMP%\livecollab-<papel>.txt para comparar.
#include <Geode/Geode.hpp>
#include <Geode/modify/AppDelegate.hpp>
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
    float t = 0, botStart = -1, nextAction = 0, playUntil = 0;
    int plays = 0;
    bool started = false, dumped = false;
    std::mt19937 rng{std::random_device{}()};

    void update(float dt) override {
        auto& s = lc::Session::get();
        if (int(t / 5.f) != int((t + dt) / 5.f)) log::info("TESTE {} t={:.0f} bot={:.0f} {}", role, t, botStart, s.debugInfo());
        t += dt;
        auto editor = LevelEditorLayer::get();

        if (!started) {
            started = true;
            if (role == "host") {
                auto level = GameLevelManager::get()->createNewLevel();
                level->m_levelName = "LC test host";
                CCDirector::get()->replaceScene(LevelEditorLayer::scene(level, false));
            } else {
                // --geode:livecollab-ip=<ip do host> para testar entre dois PCs
                auto ip = Loader::get()->getLaunchArgument("livecollab-ip").value_or("127.0.0.1");
                s.join(ip, kPort, "Bot", "");
            }
            return;
        }
        if (!editor || !editor->m_editorUI || !editor->getParent()) return;
        if (role == "host" && !s.active() && botStart < 0) {
            std::string err;
            if (!s.host(kPort, "Host", "", err)) log::error("TESTE: host falhou: {}", err);
            // tempo para o cliente entrar (--geode:livecollab-wait=<s>, padrao 10; "join" = quando alguem entrar)
            auto wait = Loader::get()->getLaunchArgument("livecollab-wait").value_or("10");
            botStart = wait == "join" ? 1e9f : t + std::stof(wait);
        }
        if (role == "host" && botStart > 1e8f && s.playerNames().size() >= 2) botStart = t + 4.f;
        if (role == "client" && botStart < 0 && s.active()) botStart = t + 4.f;
        if (botStart < 0 || t < botStart) return;

        bool playing = editor->m_playbackMode != PlaybackMode::Not;
        if (playing && (t >= playUntil || t >= botStart + kBotSeconds)) {
            editor->m_editorUI->onStopPlaytest(nullptr);
            log::info("TESTE {}: parou o playtest ({} jogadas)", role, plays);
            return;
        }
        if (t < botStart + kBotSeconds) {
            if (playing) return;
            if (t >= nextAction) {
                // ~1 vez a cada 4s: joga um pouco enquanto o outro continua editando
                if (rng() % 50 == 0) {
                    editor->m_editorUI->deselectAll();
                    editor->m_editorUI->onPlaytest(nullptr);
                    playUntil = t + 1.5f + (rng() % 20) / 10.f;
                    ++plays;
                    log::info("TESTE {}: comecou o playtest", role);
                } else {
                    botAction(editor);
                }
                nextAction = t + 0.02f + (rng() % 100) / 1000.f;
            }
            return;
        }
        if (!dumped && t > botStart + kBotSeconds + 15.f) {
            dumped = true;
            editor->m_editorUI->deselectAll();
            dump(editor);
        }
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

    void dump(LevelEditorLayer* editor) {
        std::vector<std::string> lines;
        for (auto o : CCArrayExt<GameObject*>(editor->m_objects)) lines.push_back(o->getSaveString(editor));
        std::sort(lines.begin(), lines.end());
        auto path = std::string(std::getenv("TEMP")) + "\\livecollab-" + role + ".txt";
        std::ofstream f(path);
        for (auto& l : lines) f << l << "\n";
        log::info("TESTE: {} objetos gravados em {}", lines.size(), path);
    }
};

TestDriver* g_driver = nullptr;
}

// dois GDs na mesma tela: o que perde o foco nao pode pausar
class $modify(AppDelegate) {
    void applicationDidEnterBackground() {
        if (!Loader::get()->getLaunchArgument("livecollab-test")) AppDelegate::applicationDidEnterBackground();
    }
};

class $modify(MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        auto role = Loader::get()->getLaunchArgument("livecollab-test");
        if (role && !g_driver) {
            g_driver = new TestDriver();
            g_driver->role = *role;
            CCDirector::get()->getScheduler()->scheduleUpdateForTarget(g_driver, 0, false);
            log::info("TESTE: modo {}", *role);
        }
        return true;
    }
};
