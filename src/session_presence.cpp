// What the other players look like in the editor: cursors, ghosts, lock outlines, status line, chat feed.
#include "session.hpp"
#include "util.hpp"

#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/SimplePlayer.hpp>

using namespace geode::prelude;
using namespace lc;

namespace {
constexpr size_t kMaxOutlines = 1500;
constexpr int kFeedLines = 6;
}

void Session::detachVisuals() {
    // Ref keeps the nodes alive even if the editor is already gone: removing is always safe
    for (auto& [id, c] : m_cursors) c.label->removeFromParent();
    m_cursors.clear();
    for (auto& [id, g] : m_ghosts) g.node->removeFromParent();
    m_ghosts.clear();
    for (CCNode* node : {static_cast<CCNode*>(m_status.data()), static_cast<CCNode*>(m_lockDraw.data()), m_feed.data()})
        if (node) node->removeFromParent();
    m_status = nullptr;
    m_lockDraw = nullptr;
    m_feed = nullptr;
}

void Session::removePlayerVisuals(uint32_t id) {
    if (auto c = m_cursors.find(id); c != m_cursors.end()) { c->second.label->removeFromParent(); m_cursors.erase(c); }
    if (auto g = m_ghosts.find(id); g != m_ghosts.end()) { g->second.node->removeFromParent(); m_ghosts.erase(g); }
    m_locks.erase(id);
}

// ---------------------------------------------------------------- cursors

void Session::setCursor(uint32_t id, float x, float y) {
    if (!m_editor || id == myId()) return;
    auto& c = m_cursors[id];
    if (!c.label) {
        c.label = CCLabelBMFont::create(("> " + nameOf(id)).c_str(), "chatFont.fnt");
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
    float k = std::min(1.f, dt * 18.f); // smooth between packets (15/s)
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
    if (m_role == Role::Client) { if (m_net && !m_reconnecting) m_net->send(Net::kHostPeer, msg::Cursor, text); }
    else for (auto& [id, c] : m_clients) m_net->send(c.peer, msg::Cursor, "1 " + text);
}

// Players tab: center the camera on where that player is (their cursor, or their ghost while playing)
bool Session::jumpTo(uint32_t id) {
    if (!m_editor) return false;
    CCPoint target;
    if (auto g = m_ghosts.find(id); g != m_ghosts.end() && g->second.age < 0.5f) target = g->second.target;
    else if (auto c = m_cursors.find(id); c != m_cursors.end()) target = c->second.target;
    else return false;
    auto layer = m_editor->m_objectLayer;
    auto win = CCDirector::get()->getWinSize();
    layer->setPosition(CCPoint(win.width / 2, win.height / 2) - target * layer->getScale());
    return true;
}

// ---------------------------------------------------------------- ghosts: whoever is playing shows up for the others

void Session::setGhost(uint32_t id, std::vector<int> const& v) {
    if (!m_editor || id == myId()) return;
    auto& g = m_ghosts[id];
    if (!g.node) {
        auto gm = GameManager::get();
        g.node = SimplePlayer::create(std::clamp(v[3], 1, 999));
        g.node->setColors(gm->colorForIdx(std::clamp(v[4], 0, 200)), gm->colorForIdx(std::clamp(v[5], 0, 200)));
        g.node->setPosition({float(v[0]), float(v[1])});
        auto name = CCLabelBMFont::create(nameOf(id).c_str(), "chatFont.fnt");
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
        g.node->setVisible(g.age < 0.4f); // stopped playing -> hide
        auto p = g.node->getPosition();
        // big jump (died/restarted): teleport instead of sliding
        g.node->setPosition(p.getDistance(g.target) > 300 ? g.target : p + (g.target - p) * std::min(1.f, dt * 20.f));
        g.node->setRotation(g.rotation);
    }
    if (m_editor->m_playbackMode == PlaybackMode::Playing) sendGhost(m_editor->m_player1, dt);
}

void Session::sendGhost(PlayerObject* player, float dt) {
    if (!player || !m_net || m_reconnecting) return;
    if ((m_ghostTimer += dt) < 1.f / 20.f) return;
    m_ghostTimer = 0;
    auto gm = GameManager::get();
    auto text = fmt::format("{} {} {} {} {} {}", int(player->getPositionX()), int(player->getPositionY()),
                            int(player->getRotation()), gm->getPlayerFrame(), gm->getPlayerColor(), gm->getPlayerColor2());
    if (m_role == Role::Client) m_net->send(Net::kHostPeer, msg::Ghost, text);
    else for (auto& [cid, c] : m_clients) m_net->send(c.peer, msg::Ghost, "1 " + text);
}

// ---------------------------------------------------------------- locks: colored outline on what others are editing

void Session::updateLocks(float dt) {
    if (!m_lockDraw || (m_lockTimer += dt) < 0.1f) return;
    m_lockTimer = 0;
    m_lockDraw->clear();
    float zoom = std::max(0.1f, m_editor->m_objectLayer->getScale());
    float width = 1.2f / zoom;
    size_t drawn = 0;
    for (auto& [who, ids] : m_locks) {
        if (who == myId()) continue;
        auto c = colorFor(who);
        ccColor4F color{c.r / 255.f, c.g / 255.f, c.b / 255.f, 1.f};
        for (auto id : ids) {
            if (drawn >= kMaxOutlines) return;
            auto it = m_byId.find(id);
            if (it == m_byId.end()) continue;
            auto r = it->second->boundingBox();
            float pad = 2.f / zoom;
            CCPoint a(r.getMinX() - pad, r.getMinY() - pad), b(r.getMaxX() + pad, r.getMinY() - pad);
            CCPoint d(r.getMinX() - pad, r.getMaxY() + pad), e(r.getMaxX() + pad, r.getMaxY() + pad);
            m_lockDraw->drawSegment(a, b, width, color);
            m_lockDraw->drawSegment(b, e, width, color);
            m_lockDraw->drawSegment(e, d, width, color);
            m_lockDraw->drawSegment(d, a, width, color);
            ++drawn;
        }
    }
}

// ---------------------------------------------------------------- status line and chat feed

void Session::updateStatus(float dt) {
    if (!m_status || (m_statusTimer += dt) < 0.5f) return;
    m_statusTimer = 0;
    std::string text;
    if (m_reconnecting) text = fmt::format("Collab: reconnecting... {}s", (nowMs() - m_reconnectStart) / 1000);
    else text = fmt::format("Collab: {} online", m_players.size());
    if (viewOnly()) text += "  |  view only";
    if (m_engine->queued() > 20) {
        text += fmt::format("  |  syncing {}", m_engine->queued());
        if (m_editor->m_playbackMode != PlaybackMode::Not) text += " (applies when the test stops)";
    }
    if (m_unread > 0) text += fmt::format("  |  {} new message{} (Pause > Collab)", m_unread, m_unread == 1 ? "" : "s");
    m_status->setString(text.c_str());
}

// The latest chat lines over the left side of the editor; each one fades out after a few seconds
void Session::showChatLine(ChatLine const& line) {
    if (!m_feed) return;
    auto row = CCNode::create();
    auto name = CCLabelBMFont::create((line.name + ":").c_str(), "chatFont.fnt");
    name->setColor(colorFor(line.from));
    name->setScale(0.5f);
    name->setAnchorPoint({0, 0.5f});
    auto text = CCLabelBMFont::create(line.text.c_str(), "chatFont.fnt");
    text->setScale(0.5f);
    text->setAnchorPoint({0, 0.5f});
    text->setPosition({name->getScaledContentWidth() + 4, 0});
    float width = name->getScaledContentWidth() + 4 + text->getScaledContentWidth();
    auto bg = CCLayerColor::create({0, 0, 0, 110}, width + 8, 12);
    bg->setPosition({-4, -6});
    row->addChild(bg);
    row->addChild(name);
    row->addChild(text);

    for (auto old : CCArrayExt<CCNode*>(m_feed->getChildren())) old->setPositionY(old->getPositionY() + 13);
    m_feed->addChild(row);
    while (m_feed->getChildrenCount() > kFeedLines) static_cast<CCNode*>(m_feed->getChildren()->objectAtIndex(0))->removeFromParent();
    // fade every part (CCNode itself does not fade its children)
    for (auto part : CCArrayExt<CCNode*>(row->getChildren()))
        part->runAction(CCSequence::create(CCDelayTime::create(8.f), CCFadeOut::create(1.f), nullptr));
    row->runAction(CCSequence::create(CCDelayTime::create(9.1f), CCRemoveSelf::create(), nullptr));
}
