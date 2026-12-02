LIVE COLLAB - build the same Geometry Dash level with up to 5 friends, live
==========================================================================

YOU NEED
  - Geometry Dash 2.2091 (Steam, PC) with Geode 6.1.0  -> https://geode-sdk.org
    On GD 2.2081 / Geode 5.x the mod shows as "incompatible" and does not load:
    update GD in Steam to 2.2091 and run the Geode installer again (6.1.0).
  - Everyone on the same VPN: Radmin VPN or Tailscale (free)
  - Everyone on the SAME version of GD and of this mod

INSTALL
  1. Close Geometry Dash
  2. Double-click Install.bat
  3. If Geode asks to update the "Microsoft Visual C++ Redistributable" when
     the game opens, click Yes: without it the game cannot load Geode.

NO COMPILER NEEDED
  - You do NOT need Visual Studio or a C++ compiler: the mod comes ready in
    this zip. A compiler is only for people who want to change the code.
  - The "Visual C++ Redistributable" from step 3 is something else: a small
    Microsoft package (~25 MB, one click) that Geode ITSELF needs. Anyone who
    already uses a Geode mod has it and never sees the prompt. Live Collab
    asks for nothing beyond what Geode already needs.

HOST (whoever has the level)
  1. Open the level in the editor, press Pause (Esc) and click "Collab"
     (right column, right below "Help")
  2. Pick a name, a port (default 7777) and an optional password -> Host
  3. The first time, Windows asks about the firewall: click ALLOW and also
     tick "Public networks" (Radmin/Tailscale are usually public)
  4. Give your friends the IP shown (26.x = Radmin, 100.x = Tailscale) and
     the port. The "Collab" button shows them again at any time.

JOIN
  1. "Create" screen (the hammer on the main menu) -> round "Collab" button
     in the bottom-left corner
  2. Type the host's IP and port (and password, if any) -> Join
  3. The host's level opens in your levels as "Collab <host>". Joining the
     same room again reuses that level (its content is replaced by the room's).

USING IT
  - Everything anyone creates, moves, deletes, edits or undoes shows up for all
  - You see the others' cursors (colored name tags)
  - Level settings sync instantly too: game mode, speed, mini, dual,
    platformer, song, colors, background/ground, guidelines and the rest of
    "Level Settings"
  - THE ROOM WINDOW: Pause > Collab (or Create > Collab) has three tabs:
      Players  who is in the room, editing / testing / playing, ping.
               "Go" moves your camera to where that player is working.
               The host also gets "View" (that player can only watch) and
               "Kick" (remove from the room).
      Chat     talk to the room; new messages also pop up over the editor.
      History  what happened: "Ana created 40 objects", "Leo changed the
               song", joins and leaves.
  - LOCKS: what someone has selected gets an outline in their color and
    nobody else can grab it, so two people never edit the same object.
  - NEXT FREE GROUP gives each player different numbers, so two friends
    never get the same group at the same time.
  - CONNECTION DROPPED? You get back into the room by yourself (for up to a
    minute) and the edits you made meanwhile are kept.
  - Big levels work: tested with 400 thousand objects.
  - PLAY TOGETHER: everyone can playtest at the same time. Whoever is playing
    shows up for the others as a "ghost" (their icon with their name above).
    What others edit during your test is applied when you stop.
  - SAVE AND PLAY without leaving the room: you play the level as it was when
    you clicked; the others keep editing and see your ghost. When you exit the
    level you go straight back to the editor, with everything that changed.
  - Undo (Ctrl+Z) undoes YOUR actions; if a friend deleted or changed one of
    your objects, the undo for that object is dropped (prevents a crash)
  - Save the level as usual; the host's copy is the official one
  - Everyone needs the SAME mod version; a different version is refused

KNOWN LIMITS
  - Leaving the editor through "Save and Exit"/"Exit" leaves the room (if you
    are the host, it closes the room).
  - In a room GD keeps running even when minimized (on purpose: if the host
    paused, the whole room would freeze). Leave the room to restore pausing.
  - Selecting more than 1000 objects at once only locks the first 1000.

PROBLEMS?  https://github.com/adrianonjunior/gd-live-collab/issues
