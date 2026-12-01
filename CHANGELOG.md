# Changelog

## Unreleased
- New colorful logo (animated in the README, static as the Geode mod icon).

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
