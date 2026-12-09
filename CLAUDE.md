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

- `main` = last version that works. `ghost-jill-model` = current experiment.
- Merge `ghost-jill-model` into `main` once the ghost looks like a whole Jill, mirrors her, and unloading doesn't crash. Tell the owner when it's time.

## Test routine (the owner does the in-game parts)

1. Close the game (the loaded DLL locks the file).
2. Build (`src\build.bat`).
3. Launch RE3 from GOG, get into gameplay, open Cheat Engine, attach to `ResidentEvil3.exe`, **Memory View → Tools → Inject DLL** → `build\re3coop.dll`.
4. Owner presses keys, often records a clip, then reports. Read `build\re3coop.log` afterward (lines are ~1 s apart; `=== Room` lines count seconds).

DLL hotkeys: **F9** zombie ghost · **F10** ghost with Jill's model (mirrors her pose) · **F11** ghost borrows Jill's parts (toggle, test only) · **F6** next mirror mode · **F7** log Jill-vs-ghost comparison · **F8** record memory `0xA58000–0xA64000` for 8 s to `build\angle_rec.bin` · **End** unload.

## Key findings (details in docs/memory-map.md)

- Jill's block `0x00A5CBF4`: position X/Y/Z int32 at +0x34/+0x38/+0x3C (Y negative = up), facing angle int16 at **+0x6E** (4096 = one turn, not wrapped), health int16 at +0xCC, type byte +0x4A. Root matrix at +0x20 is rebuilt each frame from the angles.
- Stage `0x00A61FA6`, room `0x00A61FA8` (room file `R{stage+1}{room:02X}.rdt`, loader `0x004684D0`).
- Character list `0x00A5CDC4` (pointer array; slot 0 = Jill, slots 2+ = room characters in spawn order), end pointer `0x00A5CE6C`. Rebuilt each room load. Health −1 = dead. Dormant enemies (e.g. lying zombies) don't run their update.
- Per-frame update loop `0x0042B908` calls `TypeUpdateTable[type](block)`, table at `0x00A5E508`. **Never set an entry to 0** while a character of that type exists; use the `ret` at `0x004637A5` as a no-op.
- Clone function `0x00458080` (`block* Clone(block* src)`). Spawning only works **on the game thread** (we wrap a moving enemy's update for one frame), from an **enemy template**, followed by the game's own post-clone setup (`0x00456DB0`, `0x0045C340`). Cloning Jill directly or from another thread crashes in the renderer (`0x0041FA00`).
- Model: mesh at block +0x14 (part count in the byte before it), skeleton header at +0x10C (Jill keeps hers at +0xE8). Parts at block +0x108, count at +0x08, 0xBC bytes each: local matrix +0x14 (rotation) / +0x28 (translation), combined matrix +0x40, link (parent matrix ptr) +0x6C, parent part ptr +0xA4. Jill has 23 parts (two extras: gun, spare forearm; #4 is the gun hand); the clone gets 21.

## Current state (milestone 3: ghost Player 2)

- Ghost spawns, follows Jill (1500 units to the side), copies her **facing** and **pose** (rotation of each part).
- Remaining model bug: with rotation-only copying, the **head floats** above the body and **extra parts lie on the floor**. Copying part area **+0x88..+0xBB** fixes both but **stretches** the body. The current build splits that area into four mirror modes (F6: 1 = +0x88, 2 = +0x94, 3 = +0xA0, 4 = +0xAC, 5 = whole area) to find the field that attaches parts without stretching. **Next step: run that test.**
- After the model is fixed: hide/skip the extra parts, then clean up the experiment keys, merge to `main`, then milestone 4 (two PCs connected over ENet; the ghost driven by the other PC's position, facing and pose).

## Working style that has worked

- Find things by reading the exe (`objdump -d -M intel ResidentEvil3.exe`) and confirming in game, rather than guessing.
- Keep every experiment behind a hotkey, log everything, and make it safe to unload.
- One change per test; ask for a short clip when the result is visual.
