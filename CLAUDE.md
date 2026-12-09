# RE3 Nemesis Online Co-op — notes for Claude

Online two-player co-op mod for **Resident Evil 3: Nemesis (1999), GOG PC version**. The owner (GitHub: **C3CC10**) is an IT student learning reverse engineering through this project. Explain *why* things work or crash, not just what to type. Never use their real name anywhere in the repo or commits.

## Environment (owner's Windows PC)

- Game: `C:\Program Files (x86)\GOG Galaxy\Games\Resident Evil 3\ResidentEvil3.exe`
  - SHA-256 `f6ab367f757e6ee76695bc0d3e26957fb4e0a72a6e29f69cb3bc90efd35123ec`, 32-bit, image base `0x400000`, **no ASLR** → every address in `.data` is fixed.
  - Windowed mode: `dxcfg.ini` `display=1280x960@60` (+ `bio3.ini` `Mode=Windowed` with a `[Windowed]` section). F12 is the GOG overlay screenshot key, don't bind it.
- Repo: `C:\dev\re3-nemesis-coop`
- Compiler: MSVC Build Tools (VS 2026). The DLL **must be 32-bit**. `src\build.bat` works from any prompt: it finds Visual Studio with vswhere and loads the x86 environment itself → `build\re3coop.dll`. Prints `BUILD OK` or `BUILD FAILED`. The game must be closed first, or the DLL file is locked.
- Cheat Engine 7.5 built from official source with Lazarus 2.2.2 (Release 64-Bit), at `C:\dev\cheat-engine\cheat-engine-7.5\Cheat Engine\bin\cheatengine-x86_64.exe`. Defender exclusion on `C:\dev\cheat-engine`. Table: `tools\Resident Evil 3.CT`.
- Git: identity `C3CC10` / `244040704+C3CC10@users.noreply.github.com`. The PC also has a school GitHub login (`fci2206`) cached; the remote URL includes `C3CC10@` so pushes use the right account.

## Repo layout

- `src/re3coop.cpp` — the DLL (single file). `src/build.bat` — build script.
- `docs/memory-map.md` — **source of truth for every address and finding.** Update it whenever something is found or verified.
- `tools/` — Cheat Engine table.
- `build/` — output + `re3coop.log` (git-ignored). The log survives crashes and includes a crash reporter (address, registers, return address).
- Design doc (decisions on ownership, Nemesis aggro, revive, presets): https://claude.ai/artifact/BnMCN87BC8qC87M5rMQGFP

## Branches

- `main` = last version that works. Experiments go on their own branch and get merged once the owner has confirmed them in game. Tell the owner when it's time.
- `ghost-jill-model` (milestone 3 ghost model) was merged into `main` on 2026-12-09.
- `spawn-without-zombie` (spawn from a copy of Jill's block via the frame hook, respawn per room, shadow fix) was merged into `main` on 2026-12-09.
- `network-ghost` (milestone 4: ghost driven over UDP, loopback-tested; ghost not targetable) was merged into `main` on 2026-12-09.

## Test routine (the owner does the in-game parts)

1. Close the game (the loaded DLL locks the file).
2. Build (`src\build.bat`).
3. Launch RE3 from GOG, get into gameplay, open Cheat Engine, attach to `ResidentEvil3.exe`, **Memory View → Tools → Inject DLL** → `build\re3coop.dll`.
4. Owner presses keys, often records a clip, then reports. Read `build\re3coop.log` afterward (lines are ~1 s apart; `=== Room` lines count seconds).

DLL hotkeys: **F10** spawn the ghost (Jill's model, welded, mirrors her pose) · **F7** log Jill-vs-ghost comparison · **F8** record memory `0xA58000–0xA64000` for 8 s to `build\angle_rec.bin` · **End** unload.

## Key findings (details in docs/memory-map.md)

- Jill's block `0x00A5CBF4`: position X/Y/Z int32 at +0x34/+0x38/+0x3C (Y negative = up), facing angle int16 at **+0x6E** (4096 = one turn, not wrapped), health int16 at +0xCC, type byte +0x4A. Root matrix at +0x20 is rebuilt each frame from the angles.
- Stage `0x00A61FA6`, room `0x00A61FA8` (room file `R{stage+1}{room:02X}.rdt`, loader `0x004684D0`).
- Character list `0x00A5CDC4` (pointer array; slot 0 = Jill, slots 2+ = room characters in spawn order), end pointer `0x00A5CE6C`. Rebuilt each room load. Health −1 = dead. Dormant enemies (e.g. lying zombies) don't run their update.
- Per-frame update loop `0x0042B908` calls `TypeUpdateTable[type](block)`, table at `0x00A5E508`. **Never set an entry to 0** while a character of that type exists; use the `ret` at `0x004637A5` as a no-op.
- Clone function `0x00458080` (`block* Clone(block* src)`). Spawning only works **on the game thread** (we wrap a moving enemy's update for one frame), from an **enemy template**, followed by the game's own post-clone setup (`0x00456DB0`, `0x0045C340`). Cloning Jill directly or from another thread crashes in the renderer (`0x0041FA00`).
- Model: mesh at block +0x14 (part count in the byte before it), skeleton header at +0x10C (Jill keeps hers at +0xE8). Parts at block +0x108, count at +0x08, 0xBC bytes each: local matrix +0x14 (rotation) / +0x28 (translation), combined matrix +0x40, link (parent matrix ptr) +0x6C, parent part ptr +0xA4. Jill has 23 parts (two extras: gun, spare forearm; #4 is the gun hand); the clone gets 21.
- Welds: the vertices at a part's edge are drawn with the neighboring part's matrix so seams stay closed. Per part +0xA2 bit 0x10 (has weld) + +0xA8 (weld entry); block +0x11C = joint table. Installed per model by WeldSetup `0x00433A60` (`cdecl (block, blob)`). Never set the flag without the pointer: the draw code then writes off its stack and crashes.

## Current state

- **Milestone 3 done (2026-12-09):** F10 spawns a ghost Player 2 that looks like a whole Jill (welded via WeldSetup with her weld blob), follows her 1500 units to the side, and copies her **facing** and **pose** (rotation of each part) every frame. Unload is clean.
- **Next:** spawn without needing a moving zombie in the room (co-op needs Player 2 in every room). Today a zombie is needed for the game-thread hook and as the clone template. Lead (untested): clone a copy of Jill's block with +0x10C set to her skeleton (+0xE8); her +0x10C is 0, which may be why cloning Jill crashed. The ghost also vanishes on room change (the character list is rebuilt), so it must be re-spawned per room.
- **Spawning without a zombie (branch `spawn-without-zombie`, merged):** the spawn no longer needs an enemy. **Verified (13:28 clip):** (1) a game-thread hook retargets the 5-byte `call 0x00426730` at `0x0042B8EA` (per-frame gameplay function, just before the character update loop) to the DLL's `FrameHook`. It runs ~30×/s in any room, and End restores it. (2) The clone template is a copy of Jill's own block (0x1D0 bytes, zero-padded to 0x1FC) with her skeleton (+0xE8) put in +0x10C. Whole, welded ghost in an enemy-free room (R100) and again after a door (R101, via F10). Found: the shadow height comes from block +0x122 (floor height), which nothing updated for the ghost, so its shadow stayed at the spawn height. **13:32 build, verified (13:34/13:35 clips):** GhostUpdate copies Jill's +0x122, so the shadow stays under the ghost on stairs. After F10 the frame hook re-spawns the ghost ~1 s after it goes missing, and it reappeared by itself in R101 after the door. Only one door has been tested so far. Known: the ghost stands 1500 units to Jill's side, so it can end up inside walls (test behavior until milestone 4 drives its position). Open questions: does Jill's aim target the ghost (its +0x80 sub-object is registered with kind 2, like an enemy), and do room scripts that count enemies count it?
- **Milestone 4 (branch `network-ghost`, merged; 13:46 build): loopback test passed (13:49 clip).** Sent and received went up together at ~30/s (received = sent − 1, the packet in flight), 0 dropped. The ghost ran and aimed in sync with Jill, Jill no longer locks onto it, and End logged `Network closed.` **Two-PC test passed (14:37 clip, 2026-12-09):** this PC 10.0.0.130 ↔ second PC 10.0.0.124 on the home LAN, port 27300, same DLL build, same save (R100). Packets from the other PC started arriving about 25 s after injecting here (when the other PC injected). From then on both directions ran at ~30/s; 6698 sent, 5967 received, 0 dropped. On F10 the ghost stood and moved where the other PC's Jill was, independent of the local Jill (log: ghost position changes while local Jill stands still, and the other way round). Firewall: this PC already had Windows' "RESIDENT EVIL 3" allow rules (TCP+UDP, private+public); the second PC needed `New-NetFirewallRule … -Protocol UDP -LocalPort 27300` and its network set to Private. The second PC got its saves via GOG cloud sync; back up saves before tests (`C:\dev\re3-saves-backup\`) and don't save during a test, since both PCs upload on exit. Not tested yet: a door with the network on. **Next:** hide the ghost when the peer is in another room (right now it freezes and can end up on top of you). Design: two PCs; the ghost is driven by the other PC's position, floor height, facing and part rotations. Plain Winsock UDP, no library. Each state packet replaces the last, so lost or late packets are skipped. ENet was the original plan; add it later if reliable events (doors, items, damage) need it. Every gameplay frame, `FrameHook` (game thread) reads all waiting packets and sends one 520-byte `StatePacket` with local Jill's state. `GhostUpdate` shows the newest peer packet. If there is none, it's older than 60 frames, or the peer is in another room, the ghost freezes (hiding it is a later step). Settings: `build
e3coop.ini` (created on first run): `port=27300`, `peer=127.0.0.1:27300`. Our own packets coming back (same session id) are the **loopback test**: the ghost shows your own movement 1500 units to the side, through the whole network path. For two PCs, set `peer=` to the other PC's LAN IP; Windows Firewall will ask to allow ResidentEvil3.exe. The state print adds a `Net: sent/received/dropped` line. Same build: the ghost gets +0x47 bit 6 so Jill's aim skips it. Test: inject (console shows `[net] UDP port 27300 open … Loopback test`), F10, walk around (ghost follows with ~2 frames delay), aim near the ghost (no lock-on), go through a door, End.
- The ghost has no gun (Jill's gun-hand and gun parts #4/#22 aren't in its model). Revisit when the pose comes from the other player.
- Ghost parts still hold junk from the zombie clone in fields Jill keeps at 0 (see docs/memory-map.md). No visible effect so far.

### How the model was fixed (history)

- Remaining model bug: with rotation-only copying, the **head floats** above the body and **extra parts lie on the floor**. Copying part area **+0x88..+0xBB** fixes both but **stretches** the body. The current build splits that area into four mirror modes (F6: 1 = +0x88, 2 = +0x94, 3 = +0xA0, 4 = +0xAC, 5 = whole area) to find the field that attaches parts without stretching. **Result (2026-12-09):** only mode 3 (+0xA0..+0xAB) matters: it both attaches the parts and stretches the body. The other slices change nothing visible. Splitting it into 4-byte fields crashed on F10: copying +0xA0..+0xA3 gave the ghost Jill's +0xA2 weld flag without the matching +0xA8 pointer (see docs/memory-map.md, "Part weld data"). The current build splits it by meaning instead (F6: 1 = +0xA4 parent ptr only, 2 = weld flag bit 0x10 + +0xA8 together, 3 = whole +0xA0..+0xAB as the stretched reference, 0 = rotation only). F10/F7 part dumps now include `[weld]` lines (+0xA0, +0xA2, +0xA8, the weld entry and the first 24 stream bytes). **Result (12:56 clip):** +0xA4 does nothing; the weld pair alone attaches and stretches. Likely cause: the weld code reads joint positions from block +0x11C, which the ghost kept from the zombie clone because the game's WeldSetup (`0x00433A60`) never ran with Jill's blob. The current build tests that (F6: 1 = weld pair, the stretched reference and the mode F10 starts in; 2 = weld pair + Jill's block +0x11C; 0 = rotation only). Part dumps now also log both blocks' +0x11C and the first 23 joint-table entries (`[joint]` lines). **Result (13:04 clip): mode 2 fixes the model.** The ghost looks like a whole Jill, mirrors her, nothing on the floor, and unloading was clean. The ghost's +0x11C had been junk from the zombie clone. **Made permanent (13:08 build):** at F10 spawn the DLL calls the game's WeldSetup (`0x00433A60`) for the ghost with Jill's weld blob (found from her first welded part's +0xA8 − 8, checked against her +0x11C). The F6 modes and per-frame weld copying are gone. The ghost copies only facing and part rotations each frame. **Final test passed (13:11 clip):** WeldSetup ran (mask 0x2527, joint table `0x007189C4`); the welds were still set at F7; the ghost was a whole Jill from three camera angles in R103; unload was clean. **Cleanup (13:15 build):** F9 (zombie ghost) and F11 (borrow Jill's parts) removed; spawn messages now log as `[spawn]`; console help text updated. Confirmed in game (13:17 clip), then merged.

## Working style that has worked

- Find things by reading the exe and confirming in game, rather than guessing. objdump isn't on this PC's PATH; MSVC's `dumpbin /disasm:nobytes /range:0xSTART,0xEND ResidentEvil3.exe` (in the Build Tools `bin\Hostx64\x86` folder) works.
- A crash report's registers often still hold the caller's values: functions that don't touch ebx/esi/edi/ebp leave them as the caller had them.
- Keep every experiment behind a hotkey, log everything, and make it safe to unload.
- One change per test; ask for a short clip when the result is visual.
