// The GD editor as the engine's World: applying remote edits, rebuilding the level, detecting local edits.
#include "session.hpp"
#include "util.hpp"

#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>

using namespace geode::prelude;
using namespace lc;

namespace {
constexpr size_t kRoundRobin = 150;      // objects checked per frame (safety net)
constexpr size_t kFullScanBudget = 3000; // per frame after undo/redo
constexpr float kSettingsInterval = 0.5f;

// Child of the attached editor: onExit runs when the editor leaves the stage, before GD frees it.
class EditorWatch : public CCNode {
public:
    bool armed = true;
    static EditorWatch* create() {
        auto ret = new EditorWatch();
        ret->init();
        ret->autorelease();
        return ret;
    }
    void onExit() override {
        CCNode::onExit();
        if (std::exchange(armed, false)) Session::get().onEditorExit();
    }
};

// Child of the editor that owns the objects we removed from it (released when GD destroys the editor)
class ObjectKeeper : public CCNode {
public:
    std::vector<Ref<GameObject>> objects;
    static ObjectKeeper* create() {
        auto ret = new ObjectKeeper();
        ret->init();
        ret->autorelease();
        return ret;
    }
};

// Header keys that change on their own or are view preferences (not part of the level itself)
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

int objectIdOf(std::string const& data) { // "1,<id>,..." (already validated)
    int id = 0;
    auto rest = std::string_view(data).substr(2);
    parseNum(rest.substr(0, rest.find(',')), id);
    return id;
}

// The teleport portal's exit (749): GD creates it from its entrance (747, whose key 54 is the offset),
// removes it together with the entrance and never saves it. So it is never synced on its own: it comes
// and goes with its entrance, and moving it is an edit of the entrance.
bool isAuto(GameObject* o) {
    return o->m_objectID == 749;
}

// GD's paste (createObjectsFromString) puts objects in the editor layer you are viewing: put each one
// back in the layer it came with (key 20), or the level would slowly lose its layers.
void restoreLayer(GameObject* obj, std::string const& data) {
    int layer = 0;
    parseNum(headerValue(data, "20"), layer);
    obj->m_editorLayer = short(layer);
}
}

GameObject* Session::entranceOf(GameObject* exit) {
    // cached: on a huge level the search is a full pass, and a dragged exit asks every frame
    if (auto it = m_exitOwner.find(exit); it != m_exitOwner.end() && m_byObj.contains(it->second)) {
        auto portal = typeinfo_cast<TeleportPortalObject*>(it->second);
        if (portal && portal->m_orangePortal == exit) return it->second;
    }
    for (auto& [obj, tr] : m_byObj) {
        auto portal = typeinfo_cast<TeleportPortalObject*>(obj);
        if (portal && portal->m_orangePortal == exit) return m_exitOwner[exit] = obj;
    }
    return nullptr;
}

// ---------------------------------------------------------------- attach / detach

void Session::attach(LevelEditorLayer* editor, bool reload) {
    auto t0 = nowMs();
    m_editor = editor;
    m_editorLeft = false;
    m_watch = EditorWatch::create();
    editor->addChild(m_watch);
    m_keeper = ObjectKeeper::create();
    editor->addChild(m_keeper);
    m_roomLevel = editor->m_level;
    m_byObj.clear();
    m_byId.clear();
    m_prevSel.clear();
    m_dirty.clear();
    m_localRemoved.clear();
    m_sentSelection.clear();
    m_lastSettings = currentSettings();
    // a client always gets the room's level right after attaching (first join: the snapshot is
    // already queued); until it is applied, nothing in the editor is a local edit
    if (m_role == Role::Client) m_reloadUntilReset = m_engine->resets() + 1;
    if (reload) {
        // Back from Save and Play: the level GD reloaded is the old version (saved before playing).
        // The engine rebuilds it from the current room state (identical objects are kept as they are).
        m_reloadUntilReset = m_engine->resets() + 1;
        if (m_role == Role::Host) m_engine->hostReload();
        else {
            m_engine->clientReload();
            if (m_net && m_welcomed && !m_reconnecting) m_net->send(Net::kHostPeer, msg::Resync, "");
        }
        log::info("Live Collab: back in the editor, reloading the room level");
    }
    m_autoCount = 0;
    for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) m_autoCount += isAuto(obj);
    if (!reload && m_role == Role::Host) {
        for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
            if (isAuto(obj)) continue;
            auto id = m_engine->newId();
            auto str = serialize(obj);
            track(obj, id, str);
            if (validObjectString(str)) m_engine->seed(id, std::move(str));
        }
        if (validSettings(m_lastSettings)) m_engine->seed(kSettingsId, m_lastSettings);
        m_historySettings = m_lastSettings;
    }
    log::info("Live Collab: editor attached to the room ({} objects, {} ms)", editor->m_objects->count(), nowMs() - t0);

    m_status = CCLabelBMFont::create("", "chatFont.fnt");
    m_status->setAnchorPoint({0.5f, 1.f});
    m_status->setScale(0.5f);
    m_status->setOpacity(200);
    auto win = CCDirector::get()->getWinSize();
    m_status->setPosition({win.width / 2, win.height - 34}); // right below the position bar
    editor->m_editorUI->addChild(m_status, 100);
    m_statusTimer = 1;

    m_lockDraw = CCDrawNode::create();
    editor->m_objectLayer->addChild(m_lockDraw, 9997);

    m_feed = CCNode::create();
    m_feed->setPosition({8, win.height * 0.62f});
    editor->m_editorUI->addChild(m_feed, 100);
}

void Session::detachEditor() {
    if (auto watch = static_cast<EditorWatch*>(m_watch.data()); watch && std::exchange(watch->armed, false))
        watch->removeFromParent(); // editor still on stage (leave() from our update)
    m_watch = nullptr;
    m_keeper = nullptr; // stays inside the editor until GD destroys it
    detachVisuals();
    m_byObj.clear();
    m_byId.clear();
    m_prevSel.clear();
    m_dirty.clear();
    m_removedRemote.clear();
    m_keepAlive.clear();
    m_localRemoved.clear();
    m_pool.clear();
    m_poolGone.clear();
    m_rebuilding = false;
    m_clearUndo = false;
    m_exitOwner.clear();
    m_editor = nullptr;
}

// LevelEditorLayer::removeObject, after GD removed it. GD also removes some objects together with
// others (linked ones): tracking stops right here, so nothing is ever removed twice.
void Session::onObjectRemoved(LevelEditorLayer* editor, GameObject* obj) {
    if (!obj || editor != m_editor) return;
    if (m_applying && m_keeper) static_cast<ObjectKeeper*>(m_keeper.data())->objects.emplace_back(obj);
    if (m_rebuilding) m_poolGone.insert(obj);
    if (isAuto(obj) && m_autoCount > 0) --m_autoCount;
    auto it = m_byObj.find(obj);
    if (it == m_byObj.end()) return;
    m_keepAlive.emplace_back(obj); // GD may still be using it until the frame ends
    if (m_applying) m_removedRemote.emplace_back(obj); // gone because of a remote edit: purge its undo entries
    else m_localRemoved.push_back(it->second.id);      // the player deleted it: becomes an R op
    untrack(obj);
}

// ---------------------------------------------------------------- World

// Keys 155/156 (m_mainColorKeyIndex/m_detailColorKeyIndex) are indices into a color/group table each GD
// builds for itself when it loads a level. They are not part of the object: carried to another GD (or
// across a reload) they point at the wrong entry, and GD then reads and writes the wrong group lists.
// Each GD computes its own, so they never travel and never count as a difference.
std::string Session::serialize(GameObject* obj) {
    std::string raw = obj->getSaveString(m_editor);
    while (!raw.empty() && (raw.back() == ';' || raw.back() == '\n')) raw.pop_back();
    std::string out;
    out.reserve(raw.size());
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t keyEnd = raw.find(',', pos);
        if (keyEnd == std::string::npos) { out.append(raw, pos); break; }
        size_t valEnd = raw.find(',', keyEnd + 1);
        if (valEnd == std::string::npos) valEnd = raw.size();
        auto key = std::string_view(raw).substr(pos, keyEnd - pos);
        if (key != "155" && key != "156") {
            if (!out.empty()) out += ',';
            out.append(raw, pos, valEnd - pos);
        }
        pos = valEnd + 1;
    }
    return out;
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
    m_byId.erase(id); // may free the object: must be last
}

void Session::removeFromEditor(GameObject* obj) {
    if (obj->m_isSelected) m_editor->m_editorUI->deselectObject(obj);
    m_applying = true;
    m_editor->removeObject(obj, true);
    m_applying = false;
    if (m_keeper) static_cast<ObjectKeeper*>(m_keeper.data())->objects.emplace_back(obj);
}

bool Session::apply(Op const& op) {
    return applyBatch({op});
}

// Remote ops in order. Consecutive creations go to GD in one call (much faster on big levels);
// during a rebuild, an object already in the editor with the same content is reused instead.
bool Session::applyBatch(std::vector<Op> const& ops) {
    bool ok = true;
    std::vector<Op const*> run;
    std::unordered_set<uint64_t> inRun;
    auto flush = [&] {
        if (run.empty()) return;
        createRun(run) || (ok = false);
        run.clear();
        inRun.clear();
    };
    auto claim = [&](Op const& op) {
        auto pit = m_pool.find(op.data);
        if (pit == m_pool.end()) return false;
        auto& v = pit->second;
        while (!v.empty()) {
            Ref<GameObject> o = v.back();
            v.pop_back();
            if (m_poolGone.contains(o.data())) continue;
            track(o, op.id, op.data);
            ++m_rbClaimed;
            if (v.empty()) m_pool.erase(pit);
            return true;
        }
        m_pool.erase(pit);
        return false;
    };

    for (auto& op : ops) {
        if (op.kind == 'S') {
            flush();
            if (!applySettings(op.data)) ok = false;
            continue;
        }
        bool fresh = op.kind != 'R' && !m_byId.contains(op.id) && !inRun.contains(op.id);
        if (fresh && m_rebuilding) {
            // reuse an identical object; otherwise create it only at the end, after the leftovers are gone
            // (an object and its old version in the editor at once share GD's unique ID and links)
            if (claim(op)) continue;
            if (auto d = m_deferredAt.find(op.id); d != m_deferredAt.end()) m_deferred[d->second] = op;
            else {
                m_deferredAt[op.id] = m_deferred.size();
                m_deferred.push_back(op);
            }
            continue;
        }
        if (fresh) {
            run.push_back(&op);
            inRun.insert(op.id);
            continue;
        }
        flush();
        auto it = m_byId.find(op.id);
        if (it == m_byId.end()) continue; // R for something already gone
        GameObject* old = it->second.data();
        if (op.kind != 'R' && m_byObj[old].str == op.data) continue;
        m_removedRemote.emplace_back(old); // keep the object until it is purged from the undo history
        untrack(old);
        removeFromEditor(old);
        if (op.kind != 'R') {
            run.push_back(&op);
            inRun.insert(op.id);
        }
    }
    flush();
    return ok;
}

bool Session::createRun(std::vector<Op const*> const& run) {
    std::string joined;
    size_t bytes = 0;
    for (auto op : run) bytes += op->data.size() + 1;
    joined.reserve(bytes);
    for (auto op : run) joined.append(op->data).push_back(';');

    m_applying = true;
    auto made = m_editor->createObjectsFromString(joined, true, true);
    m_applying = false;
    // teleport exits come along with their entrances: they belong to GD, not to the run
    std::vector<GameObject*> created;
    if (made) {
        for (auto o : CCArrayExt<GameObject*>(made)) {
            if (isAuto(o)) ++m_autoCount;
            else created.push_back(o);
        }
    }
    unsigned n = unsigned(created.size());
    auto at = [&](unsigned i) { return created[i]; };

    if (run.size() == 1) {
        if (n == 0) {
            log::error("Live Collab: GD did not create object {}", run[0]->data.substr(0, 80));
            return false;
        }
        restoreLayer(at(0), run[0]->data);
        track(at(0), run[0]->id, serialize(at(0)));
        for (unsigned i = 1; i < n; ++i) removeFromEditor(at(i)); // string with more than one object: should not happen
        return true;
    }

    bool match = n == run.size();
    for (unsigned i = 0; match && i < n; ++i) match = at(i)->m_objectID == objectIdOf(run[i]->data);
    if (match) {
        for (unsigned i = 0; i < n; ++i) {
            restoreLayer(at(i), run[i]->data);
            track(at(i), run[i]->id, serialize(at(i)));
        }
        return true;
    }
    // GD skipped or reordered something: undo the batch and go one by one
    log::warn("Live Collab: batch of {} created {} objects, applying one by one", run.size(), n);
    for (unsigned i = 0; i < n; ++i) removeFromEditor(at(i));
    bool ok = true;
    for (auto op : run) ok &= createRun({op});
    return ok;
}

void Session::beginRebuild() {
    auto t0 = nowMs();
    m_editor->m_editorUI->deselectAll();
    m_rebuilding = true;
    m_rbClaimed = m_rbCreated = 0;
    m_deferred.clear();
    m_deferredAt.clear();
    m_pool.clear();
    m_poolGone.clear();
    for (auto obj : CCArrayExt<GameObject*>(m_editor->m_objects)) {
        if (isAuto(obj)) continue; // stays or goes with its entrance
        auto it = m_byObj.find(obj);
        m_pool[it != m_byObj.end() ? it->second.str : serialize(obj)].emplace_back(obj);
    }
    m_byObj.clear();
    m_byId.clear();
    m_prevSel.clear();
    m_dirty.clear();
    m_localRemoved.clear();
    m_clearUndo = true; // level rebuilt: no old undo entry is valid anymore
    log::info("Live Collab: rebuilding the level ({} objects in the editor, {} ms)", m_editor->m_objects->count(), nowMs() - t0);
}

bool Session::endRebuild() {
    size_t removed = 0;
    for (auto& [str, objs] : m_pool) {
        for (auto& o : objs) {
            if (m_poolGone.contains(o.data())) continue;
            removeFromEditor(o);
            ++removed;
        }
    }
    m_pool.clear();
    m_poolGone.clear();
    m_rebuilding = false;
    // the old versions are gone: now create what the room has and the editor did not
    bool ok = true;
    std::vector<Op const*> run;
    for (auto& op : m_deferred) {
        run.push_back(&op);
        if (run.size() == 2000) { ok &= createRun(run); run.clear(); }
    }
    if (!run.empty()) ok &= createRun(run);
    m_rbCreated = m_deferred.size();
    m_deferred.clear();
    m_deferredAt.clear();
    m_autoCount = 0;
    for (auto obj : CCArrayExt<GameObject*>(m_editor->m_objects)) m_autoCount += isAuto(obj);
    log::info("Live Collab: level rebuilt ({} objects: {} kept, {} created, {} removed)", m_byId.size(), m_rbClaimed, m_rbCreated, removed);
    return ok;
}
// Undo/redo of something another player deleted or replaced would make GD remove an object
// that already left the editor (crash). Drop only the history entries that point to those objects.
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
    m_editor->m_editorUI->updateButtons(); // undo/redo buttons reflect the new history
}

// ---------------------------------------------------------------- level settings
//
// Mode, speed, mini, dual, platformer, music, colors, background/ground, guidelines... everything in
// the level header (LevelSettingsObject) + the song (GJGameLevel). Travels as an 'S' op in the same queue.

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

    // Colors: each kS38 channel ("key_value_..." separated by '|', key 6 = channel). They live in the
    // level settings' effectManager (the one GD's color screen edits and that gets saved);
    // levelSettingsUpdated() pushes them to what the editor shows.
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

    m_editor->levelSettingsUpdated(); // the editor rebuilds background, ground, start mode etc.
    m_editor->updateLevelColors();
    m_lastSettings = currentSettings(); // local serialization of what arrived: do not resend it as my own edit
    return true;
}

void Session::checkSettings(std::vector<Op>& ops) {
    auto s = currentSettings();
    if (s == m_lastSettings) return;
    m_lastSettings = s;
    if (validSettings(s)) ops.push_back({'S', kSettingsId, std::move(s)});
}

// ---------------------------------------------------------------- local edit detection
//
// No per-tool editor hooks: compare the game state with the last known state.
//  - deletions             -> straight from GD's removeObject (hook), exact and instant
//  - count went up         -> the new objects are the untracked ones (normally at the end of the list)
//  - selection moved       -> cheap fingerprint (position/rotation/scale) every frame
//  - left the selection    -> compare the string (catches edits made in popups)
//  - round-robin           -> check a few objects per frame: catches any forgotten path
//  - full diff             -> every few seconds, in case GD ever removes an object some other way
//  - settings              -> compare the level header twice per second

void Session::scanLocal(float dt) {
    std::vector<Op> ops;
    auto ui = m_editor->m_editorUI;
    unsigned n = m_editor->m_objects->count();
    bool full = false;
    if ((m_diffTimer += dt) >= (n < 50000 ? 1.f : 10.f)) {
        m_diffTimer = 0;
        full = true;
    }
    diffPointers(ops, full);

    std::unordered_set<GameObject*> sel;
    auto select = [&](GameObject* o) {
        if (!isAuto(o)) return void(sel.insert(o));
        if (auto e = entranceOf(o)) sel.insert(e); // dragging a teleport exit changes its entrance
    };
    if (ui->m_selectedObject) select(ui->m_selectedObject);
    for (auto o : CCArrayExt<GameObject*>(ui->m_selectedObjects)) select(o);
    for (auto o : m_prevSel) if (!sel.contains(o)) m_dirty.insert(o);
    for (auto o : sel) {
        auto it = m_byObj.find(o);
        if (it != m_byObj.end() && fingerprint(o) != it->second.fp) m_dirty.insert(o);
    }
    if ((m_selTimer += dt) >= 0.25f) { // edit popups do not change the fingerprint
        m_selTimer = 0;
        if (sel.size() <= 300) m_dirty.insert(sel.begin(), sel.end());
    }
    m_prevSel = std::move(sel);

    // idle: send right away; dragging: at most 20x/s (4x/s for huge selections)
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
    n = objs->count();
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
    sendMySelection(false);
}

// Everything at once (before leaving the editor to play)
void Session::flushLocal() {
    if (m_reloadUntilReset || m_rebuilding || !m_engine->idle()) return; // level being rebuilt: nothing local to send
    std::vector<Op> ops;
    diffPointers(ops, true);
    // everything, even on huge levels (~1 s for 400k objects, while GD itself saves the level): what GD
    // saves must be exactly what the room has, so coming back only has to recognize the objects
    for (auto& [obj, tr] : m_byObj) check(obj, tr, ops);
    m_dirty.clear();
    checkSettings(ops);
    m_engine->localOps(std::move(ops));
}

void Session::diffPointers(std::vector<Op>& ops, bool full) {
    for (auto id : m_localRemoved) ops.push_back({'R', id, {}});
    m_localRemoved.clear();

    auto objs = m_editor->m_objects;
    unsigned n = objs->count();
    auto at = [&](unsigned i) { return static_cast<GameObject*>(objs->objectAtIndex(i)); };
    auto addNew = [&](GameObject* o) {
        auto id = m_engine->newId();
        auto str = serialize(o);
        if (validObjectString(str)) ops.push_back({'A', id, str});
        else log::warn("Live Collab: ignored unsyncable object: {}", str.substr(0, 80));
        track(o, id, std::move(str));
    };

    // every removal untracks right away (hook), so tracked objects are all in the editor and the new
    // ones are exactly the untracked ones (besides teleport exits, which are counted apart). GD adds
    // objects at the end of its list: walk back from there while they are untracked.
    if (!full && n >= m_byObj.size() + m_autoCount) {
        if (n == m_byObj.size() + m_autoCount) return;
        std::vector<GameObject*> fresh;
        unsigned autos = 0;
        for (unsigned i = n; i-- > 0;) {
            auto o = at(i);
            if (m_byObj.contains(o)) break;
            if (isAuto(o)) ++autos;
            else fresh.push_back(o);
        }
        // an old exit right at the end makes this ambiguous: then the full pass below decides
        if (n == m_byObj.size() + fresh.size() + m_autoCount + autos) {
            m_autoCount += autos;
            for (auto it = fresh.rbegin(); it != fresh.rend(); ++it) addNew(*it);
            return;
        }
    }
    std::unordered_set<GameObject*> current;
    current.reserve(n);
    m_autoCount = 0;
    for (unsigned i = 0; i < n; ++i) {
        auto o = at(i);
        current.insert(o);
        if (isAuto(o)) ++m_autoCount;
        else if (!m_byObj.contains(o)) addNew(o);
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

std::vector<uint64_t> Session::selectedIds() {
    std::vector<uint64_t> out;
    if (!m_editor) return out;
    auto ui = m_editor->m_editorUI;
    auto add = [&](GameObject* o) {
        if (out.size() >= kMaxLocks) return;
        if (isAuto(o) && !(o = entranceOf(o))) return; // a teleport exit locks its entrance
        if (auto it = m_byObj.find(o); it != m_byObj.end()) out.push_back(it->second.id);
    };
    if (ui->m_selectedObject) add(ui->m_selectedObject);
    for (auto o : CCArrayExt<GameObject*>(ui->m_selectedObjects)) add(o);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}
