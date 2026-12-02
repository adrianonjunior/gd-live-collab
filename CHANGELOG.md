# Changelog

## v1.3.0
Everyone in the room needs v1.3.0 (older versions are refused with a clear message).

### New
- **Room chat**: a Chat tab, and new messages pop up over the editor.
- **Object locks**: what a friend has selected gets an outline in their color and can't be grabbed by anyone else; the host refuses edits to objects someone else is holding.
- **Players tab**: **Go** jumps the camera to a player; the host can make a player **view-only** or **kick** them.
- **History tab**: "Ana created 40 objects", "Leo changed the song and speed", joins and leaves.
- **Next free group** gives each player its own numbers (slot 0: 1, 6, 11...; slot 1: 2, 7, 12...): no more two friends getting the same group.
- **Automatic reconnect**: a dropped connection comes back by itself for up to a minute, keeping the edits made meanwhile. A host that crashes is detected and you keep your copy.
- New colorful logo.

### Fixed (found by testing with LIMBO, 392k objects, and ORBIT, 310k)
- Huge levels failed to reach whoever joined (one message was bigger than the 32 MB limit). The level now goes in compressed chunks (45 MB -> 10 MB) and is loaded by GD's own level loader: LIMBO joins in about 5 s.
- Coming back from Save and Play recreated the whole level; now identical objects are simply recognized (392k kept, 0 recreated).
- Coming back from Save and Play on a big level interrupted GD's own loading screen, leaving the editor half built: groups got corrupted and the game could crash later.
- Teleport portals: the exit (749) was sent as a separate object, so guests got duplicated exits and could crash.
- Objects created by friends lost their editor layer (key 20).
- Keys 155/156 (a per-game color cache) were sent between players, pointing GD at the wrong table entries.
- GD removing linked objects together could make the mod remove one twice (crash).
- A giant paste could exceed the message limit and drop the connection; edits now go in chunks.
- No local edit detection while the room's level is still being applied (it used to resend the whole level).

## v1.2.1
- **Fix: crash when opening the editor again** (for example after a room closed): the mod kept the closed editor alive and it was destroyed inside the new one, leaving GD without a current layer (crash in `GameObject::shouldBlendColor` / `createObject`). The mod no longer keeps editors alive at all.
- Whole project in English: in-game text, installer, docs and code.
- New logo (also shown as the mod icon in Geode) and README banner.
- Release zip now ships `Install.bat` and `README.txt`.

## v1.2.0
- **Collab** button moved into the editor pause menu (right column, GD style) and a round **Collab** button on the Create screen.
- **Save and Play** inside the room: play the level as it was when you clicked and return to the up-to-date editor.
- **Live level settings**: game mode, speed, mini, dual, platformer, song, colors, background, ground, guidelines and more.
- **Players tab**: who is online, editing / testing / playing, and ping.
- Many stability fixes (undo after remote deletes, reload races, color sync).

## v1.1.1
- First public release: real-time collaborative editing for up to 5 players, named cursors, simultaneous playtest with ghosts, self-hosted over Radmin VPN or Tailscale.
- The game keeps running in the background while in a room, so an unfocused host no longer freezes everyone.
