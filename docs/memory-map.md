# Memory Map — RE3 Nemesis (GOG)

Notes on where the game keeps its data in memory. Addresses are for the GOG executable; record the exe's SHA-256 so notes stay tied to one build.

**Game exe:** `ResidentEvil3.exe` (GOG, 1,287,048 bytes)  
**SHA-256:** `f6ab367f757e6ee76695bc0d3e26957fb4e0a72a6e29f69cb3bc90efd35123ec`  
**Classic REbirth:** no  
**Image base:** `0x400000`, ASLR off — all addresses in the exe are fixed every launch.

| Section | Range |
| --- | --- |
| .text (code) | `0x401000`–`0x50947A` |
| .rdata (constants) | `0x50A000`–`0x513BC8` |
| .data (globals) | `0x514000`–`0xA63D90` |

## Player (Jill)

| Value | Address / pointer path | Type | Notes |
| --- | --- | --- | --- |
| Position X | `0x00A5CC28` (`ResidentEvil3.exe+0x65CC28`) | 4 bytes, signed | Verified: editing moves Jill. Health − 0x98. |
| Position Y (height) | `0x00A5CC2C` (`ResidentEvil3.exe+0x65CC2C`) | 4 bytes, signed | Verified: 0 at ground level, −1800 on a raised walkway. Negative is up. |
| Position Z | `0x00A5CC30` (`ResidentEvil3.exe+0x65CC30`) | 4 bytes, signed | Verified: editing moves Jill. Health − 0x90. |
| Facing angle (Y) | `0x00A5CC62` (block + 0x6E) | 2 bytes | 4096 = one full turn, not wrapped (use `& 0xFFF`). X/Z angles at +0x6C/+0x70 (0). The root matrix at +0x20 is rebuilt from these each frame. Found by matching a memory recording against the matrix. |
| Health | `0x00A5CCC0` (`ResidentEvil3.exe+0x65CCC0`) | 2 bytes | Static, in .data. Max 200. Verified: setting 20 shows Danger. |
| Status (fine/caution/danger/poison) | | | |
| Current animation | | | |

### Player block notes

Position and health sit in one block of player data around `0x00A5CC28`–`0x00A5CCC0`, so the rest of Jill's data (facing angle, status, animation) is likely nearby.

The position is stored four times. Only set 1 moves Jill when edited; the others are likely previous-frame or collision copies.

| Set | X | Y | Z | Field size |
| --- | --- | --- | --- | --- |
| 1 (real) | `0x00A5CC28` | `0x00A5CC2C` | `0x00A5CC30` | 4 bytes |
| 2 | `0x00A5CC34` | `0x00A5CC36`? | `0x00A5CC38` | 2 bytes |
| 3 | `0x00A5CC7C` | `0x00A5CC80`? | `0x00A5CC84` | 4 bytes |
| 4 | `0x00A5CC88` | `0x00A5CC8A`? | `0x00A5CC8C` | 2 bytes |

`?` = expected from the pattern, not yet checked.

### Unknown values

| Address | Type | Behavior |
| --- | --- | --- |
| `0x0051C358` | 2 bytes | Changes while walking; small values. Unknown. |
| `0x0051C35C`, `0x0051C360`, `0x0051C362` | 2 bytes, signed | Change while walking, coordinate-sized, but don't match Jill's position and editing does nothing. Possibly camera. |
| `0x0051C35E` | 2 bytes | Changes while walking. Unknown. |

## World

| Value | Address / pointer path | Type | Notes |
| --- | --- | --- | --- |
| Current stage | `0x00A61FA6` (`ResidentEvil3.exe+0x661FA6`) | 2 bytes, signed | 0-based. Room file's first digit is stage + 1. Found by reading the room loader at `0x4684D0`. |
| Current room | `0x00A61FA8` (`ResidentEvil3.exe+0x661FA8`) | 2 bytes, signed | Written as 2 hex digits in the room file name. Stage 0 + room 0x09 = `R109.rdt`. |
| Camera ID | | | |
| Game timer | | | |
| Random seed / RNG state | | | |
| Story flags | | | |
| Item pickup flags | | | |

## Enemies

| Value | Address / pointer path | Type | Notes |
| --- | --- | --- | --- |
| Character list | `0x00A5CDC4` | array of 4-byte pointers | Rebuilt on every room load. Slot 0 = Jill (`0x00A5CBF4`). Slot 1 = static block at `0x00A5CE70` (partner?). Slots 2+ (`0x00A5CDCC`…) = room characters in spawn order, one per enemy. Verified: slot 3 tracked one zombie's health down to −1. |
| End of list | `0x00A5CE6C` | 4-byte pointer | Enemy loops run from `0x00A5CDCC` until this value. Enemy count = (end − `0x00A5CDCC`) / 4. Up to 42 slots. |
| Character block | — | — | Same layout for Jill and enemies. Jill's block starts at `0x00A5CBF4`. |
| Type | +0x4A | 1 byte | 0x34/0x35/0x36: health saved separately, likely Nemesis. |
| Position X / Y / Z | +0x34 / +0x38 / +0x3C | 4 bytes, signed each | Same as Jill. |
| Health | +0xCC | 2 bytes, signed | Verified on a zombie: −1 when killed. A fresh zombie showed 60. |
| Enemy state / AI | | | offset in struct |

### Character list observations

- In one room, slots 3–6 pointed to blocks exactly `0xA10` bytes apart (`0x006752B8`, `0x00675CC8`, `0x006766D8`, `0x006770E8`), likely a pool of enemy blocks.
- Slot 2 sometimes points outside that pool (`0x0065532C`, `0x006553F8`). Its role isn't confirmed yet.
- Enemy block addresses change from room to room. Always find enemies through the list, never by fixed address.

### Room load behavior (from `0x004684D0`)

- Clears a 0x1FC-byte **placeholder block** at `0x00A5CE70`, then points list slots 1–41 at it. Empty slots always point here.
- Resets the end marker `0x00A5CE6C` to `0x00A5CDCC` (no enemies).
- Jill's type byte (`0x00A5CC3E`, block + 0x4A): types ≥ 8 reset health to 200 and stash the other character's health at `0x00A61FCC`. This is the Jill ↔ Carlos swap.

### Spawning a character (verified 2026-12-09)

- `TypeUpdateTable` at `0x00A5E508`: one 4-byte function pointer per type byte, called as cdecl `void fn(block*)`. Type 0x00 (Jill's) has no entry.
- Working recipe: from inside an enemy's update (game thread), clone a live enemy with `0x00458080`, set the copy's type to 0x00, put our own function in `TypeUpdateTable[0x00]`, then run the same post-clone setup the game does at `0x0048B7C9` (collision `0x00456DB0`, sub-object `0x0045C340`).
- Calling the clone from another thread, or cloning Jill's block, crashes in the renderer (`0x0041FA00`).
- Dormant enemies (e.g. zombies lying on the floor) don't run their update. Hook a moving one.
- Never set a live type's table entry to 0. To disable, point it at a `ret` in game code (`0x004637A5`).

### Other globals

| Address | What |
| --- | --- |
| `0x00A5C8A0` | Room heap pointer. New character blocks and their model data are allocated here. |
| `0x00A5C910` | Per-type update function table (4-byte function pointers, indexed by type byte). |
| `0x00A5CBEF` | Character counter, incremented by the clone function. |

## Functions

| Function | Address | What it does |
| --- | --- | --- |
| Main game loop | | |
| Room load | `0x004684D0` | Builds `R???.rdt` from stage and room, using the hex table at `0x0051BD24`. |
| Clone character | `0x00458080` | cdecl `block* Clone(block* source)`. Adds a copy of `source` to the next list slot, allocates from the room heap (`0x00A5C8A0`), copies 0x1FC bytes, sets up model data. Used by self-duplicating enemies. |
| Character update loop | `0x0042B908` | Each frame, walks list slots 1+ and calls `TypeUpdateTable[type](block)` for every character whose flags (block + 0) have bit 0 set and block + 0x47 bit 7 clear. |
| Damage applied | | |
| Item pickup | | |
| Door transition | | |
