<p align="center">
  <img src="assets/banner-poster.gif" alt="Live Collab: build Geometry Dash levels together, live" width="100%">
</p>

<p align="center">
  <a href="../../releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/adrianonjunior/gd-live-collab?style=for-the-badge&color=FA3B54&label=release&labelColor=1a1020"></a>
  <a href="../../releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/adrianonjunior/gd-live-collab/total?style=for-the-badge&color=FDBA02&labelColor=1a1020"></a>
  <img alt="Geometry Dash 2.2091" src="https://img.shields.io/badge/Geometry%20Dash-2.2091-97F728?style=for-the-badge&labelColor=1a1020">
  <img alt="Geode 6.1.0" src="https://img.shields.io/badge/Geode-6.1.0-2F88F8?style=for-the-badge&labelColor=1a1020">
  <img alt="Windows" src="https://img.shields.io/badge/platform-Windows-E945F7?style=for-the-badge&labelColor=1a1020">
</p>

<p align="center">
  <b>Live Collab</b> is a <a href="https://geode-sdk.org">Geode</a> mod that lets <b>up to 5 players edit the same level at the same time</b>,<br>
  see each other's cursors, change level settings live, and playtest together without ever leaving the room.
</p>

<p align="center">
  <a href="../../releases/latest"><b>Download</b></a> ·
  <a href="#-features">Features</a> ·
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-faq">FAQ</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

---

## ✨ Features

### 🛠️ Editing together
- Up to **5 players** edit the same level at the same time
- Everything anyone **creates, moves, rotates, deletes, edits or undoes** shows up for everyone instantly
- Works with **every editor tool**, including ones from other mods
- **Ctrl+Z** undoes only your own actions
- **Level settings sync live**: game mode, speed, mini, dual, platformer, song, colors, background, ground, guidelines and the rest of *Level Settings*
- 🔒 **Object locks**: what someone has selected gets an outline in their color and nobody else can grab or edit it
- 🔢 **No group clashes**: "next free group" gives each player different numbers
- Teleport portals, linked objects, editor layers and triggers stay intact

### 👀 Seeing your friends
- 🖱️ **Named cursors** in each player's color
- 👻 **Ghosts**: whoever is playtesting shows up for the others as their icon with their name
- **Status line** in the editor: players online, syncing, new messages, view-only

### ▶️ Playing
- Everyone can **playtest at the same time**
- **Save and Play without leaving the room**: play the level as it was when you clicked, then land back in the editor with everything your friends changed meanwhile

### 🪟 The Collab window (*Pause → Collab*)
| Tab | What it does |
|---|---|
| 👥 **Players** | Who is in the room, editing / testing / playing, ping. **Go** jumps your camera to a player. The host also gets **View** (watch only) and **Kick** |
| 💬 **Chat** | Room messages; new ones also pop up over the editor |
| 📜 **History** | Who did what: "Ana created 40 objects", "Leo changed the song and speed", joins and leaves |

Plus the host's IPs to share and a button to close / leave the room.

### 🔌 Connection and safety
- 🏠 **Self-hosted**: one player hosts (the server lives inside the mod); friends join by IP over **Radmin VPN** or **Tailscale**, with an optional password
- **Automatic reconnect**: a dropped connection comes back by itself (up to 1 minute) and keeps the edits you made meanwhile
- If the host's game closes, you keep your copy as **"Collab &lt;host&gt;"**
- **Self-healing**: if anyone's level ever drifts, it is fixed automatically
- Every network message is validated; different mod versions are refused with a clear message
- The game keeps running when minimized while in a room (a paused host would freeze everyone)

### 🏔️ Huge levels
- Tested with **LIMBO (392k objects)** and **ORBIT (310k)**
- A friend joins in about **5 seconds** (the level travels compressed, in chunks)
- After Save and Play, objects already in the editor are recognized instead of rebuilt

### 📥 Easy to get in
- **Create → Collab** (round button, bottom-left) to join, **Pause → Collab** in the editor to host
- Rejoining the same room reuses the same level copy
- One-click install (`Install.bat`), **no compiler needed**, ~300 KB
## 📦 Requirements

- **Geometry Dash 2.2091** (Steam, Windows) — the current Steam version
- **[Geode](https://geode-sdk.org) 6.1.0** ([release](https://github.com/geode-sdk/geode/releases/tag/v6.1.0), Nov 28 2026)

> [!IMPORTANT]
> **On GD 2.2081 / Geode 5.x?** Geode will show Live Collab as *incompatible* and not load it (nothing breaks).
> Update first: in Steam, let Geometry Dash update to 2.2091 (if you pinned an old version, remove the beta/branch or manual downgrade),
> then run the [Geode installer](https://geode-sdk.org/install) again to get Geode 6.1.0.
> Check your versions in GD: **Geode button (main menu) → the version shown at the top**, and GD's version at the bottom of the settings.
- Everyone in the room on the **same mod version**
- A virtual LAN between players: **[Radmin VPN](https://www.radmin-vpn.com/)** or **[Tailscale](https://tailscale.com/)** (both free)

## 🚀 Quick start

### Install
1. Download `LiveCollab-vX.Y.Z.zip` from the [latest release](../../releases/latest).
2. Close Geometry Dash, extract the zip and double-click **`Install.bat`**.
3. Open the game. If Geode asks to update the *Microsoft Visual C++ Redistributable*, click **Yes** (see [FAQ](#-faq)).

<details>
<summary>Manual install</summary>

Copy `livecollab.editor.geode` into `Geometry Dash\geode\mods` and start the game.
</details>

### Host a room
1. Open your level in the editor, press **Pause (Esc) → Collab** (right column, below *Help*).
2. Pick a name, a port (default `7777`) and an optional password → **Host**.
3. The first time, Windows asks about the firewall: click **Allow** and also tick **Public networks** (Radmin/Tailscale are usually public).
4. Send your friends the IP shown in the window (`26.x` = Radmin, `100.x` = Tailscale) and the port.

### Join a room
1. Main menu → **Create** (the hammer) → round **Collab** button, bottom-left.
2. Type the host's IP and port (and password, if any) → **Join**.
3. The host's level opens in your levels as **`Collab <host>`**. Joining the same room again reuses that level.

## 🧠 How it works

```mermaid
flowchart LR
    subgraph Host["Host (the level owner)"]
        HE[Editor] --> HS[Sync engine<br/>global order + canon]
    end
    C1[Friend 1] <-- "edits / ordered edits" --> HS
    C2[Friend 2] <-- "edits / ordered edits" --> HS
    C3[Friend 3] <-- "edits / ordered edits" --> HS
    HS -. "hash every 2 s<br/>auto resync on mismatch" .-> C1 & C2 & C3
```

- **One global order.** The host orders every edit and sends it to everyone, sender included, so all players apply the same changes in the same sequence.
- **Optimistic and instant.** Your own edits appear immediately; while one is in flight, older remote edits to that object are ignored, so yours wins.
- **Self-healing.** The host broadcasts a hash of the level every 2 seconds. If a client ever drifts, it silently pulls a fresh snapshot.
- **No per-tool hooks.** Edits are detected by comparing editor state (pointer diff, selection fingerprints, a round-robin check), so every editor tool, including ones from other mods, just works.
- **Big levels stream in compressed chunks** and are loaded by GD's own level loader; after Save and Play, identical objects are simply recognized, not rebuilt.
- **Untrusted input is validated.** Every network message is checked before it touches the game.

## ❓ FAQ

**Do I need a C++ compiler or Visual Studio?**
No. The mod ships precompiled in the zip. A compiler is only needed if you want to [build it yourself](#-building).

**Geode asked me to update the "Microsoft Visual C++ Redistributable". Is that the compiler?**
No. It is a small Microsoft package (~25 MB, one click) that **Geode itself** needs (`MSVCP140.dll` / `VCRUNTIME140.dll`). Anyone already using Geode mods has it. Live Collab asks for nothing beyond what Geode already needs.

**Can I use it on Android / macOS / with Hamachi?**
Windows only for now. Any VPN that puts players on the same virtual network works; Radmin VPN and Tailscale are the tested ones.

**Geode says "incompatible" / the mod doesn't show up.**
You are on an older GD (e.g. 2.2081) or Geode (5.x). Live Collab needs GD **2.2091** + Geode **6.1.0**: update GD in Steam and reinstall Geode (see [Requirements](#-requirements)). Everyone in the room needs the same versions.

**Why isn't it on the Geode mod index?**
The index does not accept mods written mostly with AI, and this one was. Install it from the releases instead.

## ⚠️ Known limitations

- Leaving the editor with *Save and Exit* / *Exit* leaves the room (if you are the host, it closes the room).
- While in a room, the game keeps running when minimized, on purpose: a paused host would freeze everyone.
- Selections over 1000 objects only lock the first 1000.
- *BetterEdit* has no version for GD 2.2091 yet, so it could not be tested.

## 🛠️ Building

```powershell
./build.ps1          # release build: installs into GD and creates the release zip
./build.ps1 -Test    # also includes the bot test mode (do not distribute this one)
```

Requires Visual Studio with *Desktop development with C++*, the [Geode CLI](https://docs.geode-sdk.org/getting-started/geode-cli) and `GEODE_SDK` pointing to SDK v6.1.0.

## 🧪 Testing

```powershell
./test/run-tests.ps1   # no game needed: protocol, network and 200 simulated 5-player games (settings and Save and Play included)
./test/run-ingame.ps1  # with the game (after build -Test): 2 GDs + bots editing, chatting, using Save and Play; compares both levels at the end
./test/run-ingame.ps1 -Level limbo.k4                                   # a huge real level
./test/run-ingame.ps1 -ClientArgs livecollab-lag=150,livecollab-jitter=100  # bad network
./test/run-ingame.ps1 -ClientArgs livecollab-netfault=freeze -BotSeconds 50  # dead connection + reconnect
```

## 🗂️ Project layout

| Path | Role |
|---|---|
| `src/protocol.hpp` | Message format and validation (network data is untrusted) |
| `src/net.*` | Winsock TCP on its own thread, `TCP_NODELAY`, wakes instantly on every send |
| `src/sync.hpp` | Host global order, optimistic edits, level settings, hash + auto resync, reload after Save and Play |
| `src/session.cpp` | Room lifecycle, network messages, reconnect, chat, history, permissions, lock table |
| `src/session_editor.cpp` | The GD editor as the engine's world: applying edits, rebuilding levels, detecting local edits |
| `src/session_presence.cpp` | Cursors, ghosts, lock outlines, status line and chat over the editor |
| `src/ui.cpp` | Buttons, the room window (players / chat / history), hooks |
| `src/test/test_mode.cpp` | In-game test bots (only with `-Test`) |
| `test/` | Self-test and in-game test scripts |
| `dist/` | Installer and readme shipped in the release zip |
| `assets/` | Animated logo and banner (`make-banner.ps1` rebuilds the banner from the logo) |

## 🐞 Reporting bugs

Open an [issue](../../issues/new/choose) and attach your Geode log (`Geometry Dash\geode\logs`, the newest file) and, if the game crashed, the newest file in `Geometry Dash\geode\crashlogs`.
