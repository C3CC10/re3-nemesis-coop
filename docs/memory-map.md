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
| Main state ("routine") | +0x04 (+0x05..+0x07 sub-states) | 1 byte each | Indexes the per-type AI state table, see "Enemy update and AI". 0 = setup. |
| Animation / frame | +0xC8 / +0xC9 | 1 byte each | Very likely (code + 2026-12-14 log). +0xE4 = pointer to the current frame entry. |
| Part count / parts | +0x08 / +0x108 | byte / pointer | Same as Jill: parts array, stride 0xBC. Zombie 0x1E: 11 parts; type 0x2D: 15. |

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
- Calling the clone from another thread, or cloning Jill's block, crashes in the renderer (`0x0041FA00`). ~~Cloning Jill's block crashes~~: cloning a *fixed copy* of it works (see below). The old crash had at least two causes in the copy: her +0x10C is 0 (the clone reads the skeleton header through it), and her block is only 0x1D0 bytes, so a 0x1FC copy picks up the character list.
- Dormant enemies (e.g. zombies lying on the floor) don't run their update. Hook a moving one.
- Never set a live type's table entry to 0. To disable, point it at a `ret` in game code (`0x004637A5`).

### Spawning without an enemy (verified 2026-12-09, 13:28 clip)

- **Game-thread hook:** the per-frame gameplay function `0x0042B0E0` does `call 0x00426730` at `0x0042B8EA` (bytes `E8 41 AE FF FF`), right before the character update loop. The callee only does `or [0x00A5C880], 0x04000000`. The DLL retargets that call's 4-byte offset to its own function, which calls `0x00426730` and then does its work. Swapped with one `InterlockedCompareExchange64` on the aligned 8 bytes at `0x0042B8E8`. Runs about **30 times per second** (the game's logic rate), in any room. It doesn't run while the game is paused or in menus.
- **New Game flow (03:23 log):** New Game starts in R103; after the first street a cutscene runs with Jill's block cleared (reads R100, HP 0, pos 0,0,0) and the hook paused, then play continues in R10D on a new game thread.
- **The gameplay thread can change.** In the 03:04 test the hook first ran on thread 27460 (in R103 with 7 characters, before the save was loaded) and later on thread 1820 (R100 after loading). So the game runs its frame loop on a new thread at some point (loading a save or leaving the title screen). Our code doesn't care which thread calls it, but never cache the game thread id.
- **Template = copy of Jill's block:** 0x1D0 bytes from `0x00A5CBF4` (the character list starts right after it), zero-padded to 0x1FC, type 0x00, flags bit 0 set, +0x47 bit 7 clear, and **+0x10C = her skeleton header from +0xE8**. Then the usual clone + post-clone setup + WeldSetup. Result: a whole, welded Jill in a room with no enemies (R100), and again in R101.
- The copy keeps some Jill-only pointers: +0x110/+0x114 point at Jill's block (Jill's own are self-pointers), and +0x180..+0x1B4 point to extra model data. No visible effect so far.
- List slot 1 is a static block at `0x00A5CE70` (the bytes right after the list's end pointer). Unused list entries also hold `0x00A5CE70`. A ghost spawned in an empty room lands in slot 2.
- The ghost disappears on a room change (the list is rebuilt). After F10 the DLL re-spawns it 30 gameplay frames (~1 s) after it goes missing from the list. **Verified 13:34:** R100 → R101, re-spawned by itself in list slot 2.
- The frame hook doesn't run during the door animation (the frame counter stood still across the room change), so nothing of ours runs while the next room loads.

### Hidden characters: flags bit 4 (found 2026-12-09)

- **Flags (+0x00) bit 4 (0x10) = hidden.** The game's own switch, used by the `hide-ghost` branch for the ghost when the peer is elsewhere. **Verified (two-PC test, log 15:05):** setting it removes the model and shadow, Jill walks through the spot, and clearing it shows the ghost again, while its update keeps running the whole time.
- Draw: the per-character loop at `0x0042BB7A` (flags bit 0 required) calls `0x004357D0(block, parts, flags, pos)`. That function returns at once if `flags & 0x10`; it also skips when `0x00425540()` is nonzero and `flags & 0x02`. `flags & 0x40` draws every part without the `0x00426790` check. The loop then clears flags bits 24-27 (`and 0F0FFFFFFh`).
- Shadow: `0x00457130(entry, floorY, facing, flags & 0x30)` sets the entry's visible bit (+0x0E bit 2) and clears it again when the flags argument is nonzero (unless entry +0x0E bit 7). So bits 4 and 5 both turn the shadow off.
- Sub-object list: `0x0045C450` builds the active list at `0x00A36900` from the linked list at `0x00A36340` (sub-object = block + 0x80, next at sub + 0x34, owner block at sub + 4). It leaves out a character unless flags bit 0 is set, bit 4 is clear and `(flags & 0x6000) != 0x6000`, except when the sub-object's id byte has bit 7. `0x0045C700` runs that list through `0x0045CAA0`/`0x0045C4C0`/`0x0045C570`/`0x0045C740` (contact handling, not traced further).
- The update loop (`0x0042B908`) and the matrix loop (`0x0042BAB6`) don't test bit 4, so a hidden character keeps updating.
- The game sets bit 4 itself on dead enemies: in the 03:23 clip a dead zombie (type 0x54, HP -1) in R101 had it (the `[hidden]` marker in the state print).

### Aim targets (found 2026-12-09)

- Jill locked her aim onto the ghost (13:40 clip). The target picker is `0x00452930(block, …)`, called from `0x0046441A`/`0x00464430`/`0x00464517`. It walks list slots 2+ and skips a character unless: flags (+0x00) bit 0 is set, **`+0x47 & 0xC0` is 0**, and health (+0xCC) ≥ 0. Then it does a distance and line-of-sight check, using the part at +0x121. It writes the nearest target to **block +0x110**, or the block itself if there is none. That's why Jill's +0x110 normally points at Jill.
- **+0x47 bit 6 (0x40) = not a target.** Seven other weapon/hit search functions test the same `0xC0` mask (`0x00452E4D`, `0x004538AA`, `0x00454DE2`, `0x0045502F`, `0x004559DF`, `0x0046394D`, `0x00464DC9`), and `0x00460BE2` tests `0xE0`. Enemy code sets bit 6 on itself while it can't be hit, and clears it with `and word [+46h], 0BFFFh`. The character update loop only tests bit 7, so a character with bit 6 set still updates.
- The ghost's template now gets +0x47 bit 6 set. **Verified (13:49 clip):** the ghost's +0x47 = 0x40, and Jill aims straight ahead next to it instead of locking onto it.

### Per-character shadows

- Block +0x160 → a 0x68-byte entry in the shadow table at `0x00A5D0F8` (50 entries; flag byte at entry +0x0E, 0 = free). `0x00456DB0` claims one (the post-clone "SetupCollision" call is really this): entry +0x14 = pointer to the block's position (+0x34), +0x04 = size (`0x012C0190`).
- A second loop in `0x0042B0E0`, at `0x0042BAA0`, walks **all** list slots (Jill included) for active characters. It calls `0x00435580(block, parts, flags, &pos)`, which probably builds the part matrices, then `0x00457130(entry, floorY, facing, flags & 0x30)`. Its arguments are block +0x122 and +0x6E.
- `0x00457130` sets entry +0x08 = X from the position pointer, **entry +0x0A = block +0x122**, entry +0x10 = facing. So **block +0x122 (int16) is the floor height under the character**, and the shadow is drawn at that height. The drawing loop is at `0x00457200`.
- The ghost's shadow followed it in X/Z but stayed at the spawn height (13:28 clip), because nothing updates the ghost's +0x122. Fix, **verified (13:34/13:35 clips):** GhostUpdate copies Jill's +0x122 every frame; the ghost's shadow now stays under its feet on the R101 stairs and landings.

### Ghost part mirror test (2026-12-09)

Ghost with Jill's model (F10), copying each part's rotation (+0x14..+0x27) from Jill every frame plus one slice of +0x88..+0xBB (pointers into Jill's parts/block are rebased onto the ghost's). Result from the clip, lined up with the log:

| Mode | Extra bytes copied | Head | Loose parts on floor | Stretched |
| --- | --- | --- | --- | --- |
| 0 | none | floats above body | yes | no |
| 1 | +0x88..+0x93 | floats | yes | no |
| 2 | +0x94..+0x9F | floats | yes | no |
| 3 | **+0xA0..+0xAB** | attached | no | **yes** |
| 4 | +0xAC..+0xBB | floats | yes | no |
| 5 | +0x88..+0xBB | attached | no | yes (same look as mode 3) |

- Everything (both the fix and the stretch) is in +0xA0..+0xAB. The other three slices change nothing visible.
- ~~Parent pointer (+0xA4) explains it.~~ Wrong: Jill's own parts #15–#20 also have parent 0 and link `0x0051C378`, and her parents for #0–#20 match the ghost's after rebasing. So +0xA4 probably isn't what differs. The weld data below is the better candidate.

### Part weld data, +0xA2 / +0xA8 (found 2026-12-09 from a crash)

Copying only +0xA0..+0xA3 crashed the game on the first ghost frame: write to `0x1E9E00C8` at `0x0041C704`, on the game thread.

- `0x00433A60` (model setup, called from `0x00447E28`, `0x0045FAF2`, `0x0046B0B1`): takes a blob `[u32 part bitmask][u16 offset][u16 count]…`. For every part whose bit is set it does `part+0xA2 |= 0x10` and `part+0xA8 = pointer to that part's 8-byte entry` in the blob, and stores `blob + offset` at block +0x11C. So **+0xA2 is a flags byte (bit 0x10 = has weld data)** and **+0xA8 points to the weld entry**. The two only make sense together.
- `0x00435C60` (per-part draw, stack frame 0x2B4) calls `0x00433AC0(..., part)`, which follows `[part+0xA8]` to a byte stream and calls `0x00433CD0`. That function walks the stream: a part index (transform with that part's combined matrix +0x40), then triples of vertex indices. It writes each vertex's screen XY into a stack buffer at `esp+0x10C` (4 bytes per vertex) and Z into `esp+0x2C` (2 bytes per vertex), **indexed by vertex index with no bounds check**.
- Screen XY comes from `0x00507640` → renderer object `[0x005349C8]`, vtable +0x160 = `0x0041C6D0`, which copies three packed XY pairs from renderer +0xB0..+0xBA. That looks like an emulated PS1 GTE (SXY0–2).
- What went wrong: the ghost got Jill's flag byte (bit 0x10) but kept its own +0xA8, so the game read a wrong weld stream. Vertex index 254 → `esp+0x10C + 254*4`, past the 0x2B4-byte frame and off the top of the thread's stack → access violation. Never copy +0xA2 without +0xA8.
- **Test 2026-12-09 (12:56 clip):** copying only +0xA4 (parent) changes nothing. Copying only the weld pair (+0xA2 bit 0x10 and +0xA8) attaches everything but stretches, and looks the same as copying the whole +0xA0..+0xAB slice. So **welds do both the attaching and the stretching.**
- Log at F10: Jill has weld data on parts 0, 1, 2, 5, 8, 10, 13 (`a2 001B`). The ghost has no 0x10 bits, and its +0xA0/+0xA8 are leftover garbage (e.g. `0x004D4D4D`, `0x80008000`). Its other +0xA2 bits (`000B` / `0000`) match Jill's part for part.
- `0x00433A60` is `void __cdecl WeldSetup(block*, blob*)`. The game calls it when it loads a character model. The ghost's model swap (F10) never calls it with Jill's blob.
- **Block +0x11C = weld joint table** (set by WeldSetup to `blob + (u16)blob[4]`). In `0x00433CD0`, every weld segment's translation is read as 3 shorts from `[block+0x11C] + partIndex*6`.
- **Verified 2026-12-09 (13:04 clip): this was the stretch.** The ghost's +0x11C was junk left in the zombie clone (`0x10A60C85`, unaligned, pointing at zeros), so every weld joint sat at (0,0,0). Copying Jill's weld pair **and** her +0x11C (`0x007189C4`) gives a whole, unstretched Jill that mirrors her pose. Nothing lies on the floor any more.
- Jill's weld blob is `0x00718984` (2026-12-09): mask at +0 (parts 0, 1, 2, 5, 8, 10, 13), u16 offset 0x40 at +4, seven 8-byte entries from +8 (`0x0071898C`…`0x007189BC`), joint table at +0x40 = `0x007189C4`. The DLL finds it as (her first welded part's +0xA8) − 8, checks it against her +0x11C, then calls WeldSetup(ghost, blob) at spawn.
- Verified 2026-12-09 13:11: calling WeldSetup(ghost, blob) once at spawn gives the ghost the same welded parts as Jill (mask 0x2527 = parts 0, 1, 2, 5, 8, 10, 13) and her joint table, and they are still set later (F7). The ghost looks whole without copying anything but rotations each frame.
- Still in the ghost's parts: many fields Jill has as 0 or small values (e.g. +0x38/+0x3C, +0x60/+0x64, +0x78..+0x9C, +0xAC..+0xB8) hold junk left over from the zombie clone's memory. No visible effect yet; a suspect if something else looks wrong later.
- Jill's joint table holds 15 entries (#0–#14). Each is a part's pivot in model space, negated: the running sum of the part offsets (+0x28) up the parent chain, e.g. #3 = #2 − part 3's offset = (45, 127, 376). After #14 the bytes are the start of part 0's weld stream, so the welds only use parts 0–14.
- The ghost also still has the zombie's skeleton pointer at block +0xE8 (`0x00675E7C`); Jill keeps hers there. Another leftover from the zombie clone.
- Guess, not verified: welding is what glues neighboring parts' vertices together (the neck, the joints), which would explain why copying the whole slice attached the head and loose parts. If Jill's weld streams reference parts #21/#22, which only she has (spare hand, gun), the ghost would read memory past its 21-part array as a matrix. That would explain the stretch.

### Weapon model (found 2026-12-10, from the ghost-gun work)

- **Block +0x46 = weapon number** (1 byte). Jill with the handgun: 3. The weapon loader `0x00447EA0` (cdecl `(block, firstNewPart, fileSlot)`) builds the weapon file name from it (`+0x46 >> 4` and `& 0xF` as hex digits, +0x4A picks the costume letter), loads the file into `firstNewPart + 0x2F0` (it leaves room for 4 parts), adds the file's part count to block +0x08 (Jill: 21 -> 23), initializes the new parts (mesh +0x08 from the file's mesh table, 0x18 bytes per entry; link +0x6C = dummy matrix `0x0051C378`; index byte +0x84), uploads the weapon texture, and puts the file's first mesh (the hand holding the gun) on **part #4, the right hand** (`parts + 0x2F8`).
- Then it calls `[0x00529CF0 + weapon*4](block)`. These per-weapon functions (`0x004526C0`, `0x00452750`, `0x004527E0`, `0x00452830`, `0x00452880`, `0x004528D0`; `0x00405EA0` = no gun part) all attach **part #22 (the gun)** to part #4: +0xA4 parent = part #4, +0x6C link = part #4 + 0x40, +0xA2 |= 0x0B, +0x00 = 0 or 1, a weapon-specific offset at +0x28/+0x2C/+0x30 (handgun, weapons 2/3/0x0D/0x11/0x12: (0, 150, 0)), some set +0x96 = 0xFF. Weapon 3 -> `0x00452830`.
- Seen in tests: weapon 3 (handgun, from a save), 15 (start of a new game, 2026-12-13), 0 = nothing equipped (the ghost then gets a bare hand; Jill's own part count with weapon 0 wasn't checked).
- Jill's part #21 holds the plain hand mesh (body mesh entry 4, `0x00714A04`) with the dummy link: apparently a spare for swapping back.
- Part layout confirmed by the loader's init loop: +0x14 local MATRIX (9 shorts rotation, translation = the offset at +0x28..+0x33), +0x40 combined MATRIX (rotation at +0x40..+0x51, translation +0x54..+0x5F), +0x68 color `0x808080`.
- The room heap (`0x00A5C8A0`) is a plain bump allocator: no limit checks anywhere it's written. A few functions read it without writing (`0x0043DF7D`, `0x0043E4C1`, ...), probably using the space after it as scratch.

### Enemy update and AI (found 2026-12-14 from the disassembly; partly checked in game, see the test at the end)

- **Per-frame update:** the character loop in `0x0042B0E0` walks list slots 1+ (from `0x0042B908`). For each block with flags bit 0 set and +0x47 bit 7 clear, it stores the distance to Jill at +0x154, then `call [0x00A5E508 + type*4](block)` at `0x0042B978` (7 bytes: `FF 94 96 A8 3D 00 00`; esi = `0x00A5A760` in that function).
- `0x00A5E508` (per-type update table) is filled per room by `0x00438B20` from a bank table at `0x00A5E6C8`: two banks of 0x70 entries, filled once at startup by `0x00438880`, with the bank in use tracked at `0x00A5EA88`.
- **Types in our logs:** 0x1E (zombie; update `0x004CA520`) and 0x2D (update `0x0048A2F0`; HP 250, Y around -2000, six of them in R10D).
- **Zombie update `0x004CA520(block)`, in order:**
  1. **Pick a target:** normally Jill's position `0x00A5CC28`. It's **list slot 1's block (`[0x00A5CDC8]` + 0x34)** when global `0x00A61F5C` bit 31 is set and the top bits of block +0x158 are 0x40000000, or when block +0x47 bit 1 is set. `0x004ED620(block, targetPos, [+0x1E9], 0)` then works out where the target is.
  2. **Count down timers** at +0x1ED, +0x1F2, +0x1FB, +0x12D and +0x1E4.
  3. **The AI:** `call [0x0052EF1C + byte(+0x04)*4](block, [+0xF0], [+0xF4])`.
     - Byte +0x04 is the main state: 0 = `0x004CA6C0` (setup: rolls random numbers with `0x00426AD0`, then sets +0x04 = 1); 1 = `0x004CB8B0`; 2 = `0x004CB930`; 3 = `0x004CBB60`; 4 = `0x004CBC90`; 7 = `0x004CBEA0`.
     - The states dispatch further on bytes +0x05 and +0x06 (more tables from `0x0052EF40`).
  4. **Animation-frame events:** if the high nibble of the word at `[+0xE4]` is 0x1000 or 0x7000, it calls `0x004C2CA0`.
  5. **Collision heights:** `0x00458010` sets +0x134/+0x136 from part Y (the parts array is `[+0x108]`, stride 0xBC; translation Y is at part +0x58).
  6. **Sound:** `0x00456B70` takes the frame event's high nibble n and calls `0x00429D70(n-1, block)`, probably a sound such as a footstep. +0x1DC = the previous state.
- **Animation player `0x004364B0(block, arg1, animTable, flags)`** (648 callers, all in AI states):
  - +0xC8 = animation number. Its entry is at animTable + n*8: u16 frame count, then u16 offset to the frames.
  - +0xC9 = frame number.
  - +0xE4 = pointer to the current frame's 2-byte entry: the low byte is the keyframe and the high nibble is the event above.
  - It then calls `0x00436B90` or `0x00436570`, probably to set the part rotations. `0x00437040` (158 callers) also sets +0xE4.
  - **The AI picks the animations, so skipping the AI also stops the animation.**
- **What a character's pose is made of** (inputs of the matrix builder `0x00435580(block, parts, flags, &pos)`, which the loop at `0x0042BAA0` runs for every character):
  - Block position and angles (+0x6C..+0x70).
  - Block flags: 0x10 hidden; 0x100000 = vertical scale from +0xD0; 0x80000 and 0x40000 = extra tilt from +0x1BC/+0x1BE. Zombie code sets 0x80000.
  - Per part: flags bit 0 (off = not drawn), rotation +0x14, offset +0x28.
  - **Part #0's offset is animated:** `0x00436570` writes its Y (+0x2C) from every keyframe, scaled by block +0x12A (0x1000 = 1.0). It's the hip height, low when lying or kneeling. The other parts' offsets aren't written by that function.
- **Test 2026-12-14 (03:36 clip + log, `shared-world` build, R10D right after the New Game intro):**
  - **The update hook works.** The game's call at `0x0042B978` now goes to `CharUpdateDispatch`, and nothing changed until F5. With F5, 360 updates a second were skipped (12 enemies x 30 frames), and the zombies froze mid-pose. End restored the original bytes cleanly.
  - **+0xC8 / +0xC9 are the animation and frame (very likely).**
    - Animation numbers change with the state: walking (state 01.01) plays animations 0-2; 01.07 plays 23/24 and 10; the grab (01.03) goes 12 -> 13 -> 14.
    - The frame number climbs during an animation (seen up to 52) and stops with F5.
  - **Part counts (+0x08):** zombie type 0x1E has 11 parts; type 0x2D has 15. At 0x14 bytes per part, a zombie's pose is 220 bytes.
  - **Type 0x2D in R10D:** six of them, 15 parts, HP 250, about 2000 units up (Y around -2000). They stayed in state 01.00 with animation 0 the whole time. Unknown what they are; maybe something on the rooftops.
  - **Slot 1** was empty, with partner flag `0x00A61F5C` bit 31 off, the whole time in R10D.
  - **Freezing a zombie mid-grab traps Jill.** Zombie slot 3 was in its grab (state 01.03.08, animation 14) when F5 was pressed. Jill's HP still dropped once more (170 -> 140), and her position didn't change for the last 15 s. The zombie's own update is likely what ends a grab, so mirrored grabs need their own handling (design doc: "host asks the grabbed player first").
  - **Not answered yet:** whether shots lower a frozen zombie's HP. No enemy's HP changed during the freezes.
- **Story-partner slot:** list slot 1 (`0x00A5CDC8`) is read in 49 functions, so the game has a real "partner" character (Carlos or Brad fighting beside Jill). Zombies already know how to target it (step 1 above). Idea: put the client's ghost in slot 1 on the host, so zombies chase and grab it with the game's own code.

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
| Gameplay frame | `0x0042B0E0` | Runs once per gameplay frame (~30/s). Contains the character update loop, Jill's update (edi = `0x00A5CBF4` from `0x0042B999`) and the matrix/shadow loop at `0x0042BAA0`. Our hook is the call at `0x0042B8EA`. |
| Character update loop | `0x0042B908` | Each frame, walks list slots 1+ and calls `TypeUpdateTable[type](block)` for every character whose flags (block + 0) have bit 0 set and block + 0x47 bit 7 clear. |
| Shadow update | `0x00457130` | cdecl `(entry, floorY, facing, flags)`. Copies a character's position, floor height (+0x122) and facing into its shadow entry. |
| Character draw | `0x004357D0` | `(block, parts, flags, pos)`, called per character from `0x0042BBA6`. Returns at once if flags & 0x10 (hidden). |
| Damage applied | | |
| Item pickup | | |
| Door transition | | |

## Network link (milestone 4, verified 2026-12-09)

Our own code, not the game's, but recorded here so the packet layout has one place.

- Plain Winsock UDP, non-blocking, port from `build\re3coop.ini` (`port=27300`, `peer=IP:port`). `SIO_UDP_CONNRESET` is turned off: otherwise Windows turns an ICMP "port unreachable" from a peer that isn't running yet into a `WSAECONNRESET` error on the next `recvfrom`.
- All socket work runs on the game thread inside the frame hook (`0x0042B8EA` → `FrameHook`): read every waiting packet, keep the newest, then send one `StatePacket` per gameplay frame (~30/s). No network thread, so no locking against the game.
- Packets (packed), **version 2** since the `lobby` branch: a 16-byte header (magic `0x4F433352`, version, kind, flags, session id (random per DLL load), sequence number shared by both kinds). Kind 0 = state (522 bytes, game thread, once per gameplay frame): part count, stage, room, X/Y/Z (block +0x34/+0x38/+0x3C), floor (+0x122), angles (+0x6C/+0x6E/+0x70), then 24 part poses of 0x14 bytes from the parts array (+0x108). Kind 1 = lobby (header only, main thread, every 50 ms while our frame hook isn't running: title screen, loading, doors, menus): flags bit 0 = ready, bit 1 = countdown running or GO < 3 s ago. A `CRITICAL_SECTION` keeps the two threads off the socket at the same time. Version 1 (milestone 4 to autoload) had no kind byte and is dropped, with a one-time log line naming the version.
- **Version 4 (`shared-world` branch, 2026-12-14 evening), on top of version 3 below:**
  - **State packet** (538 bytes): adds the sender's gameplay frame number, plus the hip offset (part #0 +0x28..+0x33).
  - **Enemy record** (58 bytes + part rotations): adds the hip offset, a bit per part for "drawn" (part flags bit 0), the pose flags (block flags & 0x1C0010), tilt (+0x1BC/+0x1BE) and vertical scale (+0xD0). The separate hidden byte is gone.
  - **In step:** enemy packets carry the same frame number as the host's state packet. The client keeps 16 host frames of enemies and shows the enemies of the frame the ghost is showing, so the smoothing covers both.
- **Version 3 (`shared-world` branch, 2026-12-14):**
  - **Roles:** header flags bit 0x80 on every packet = the sender is the host. Set with `role=host` under `[net]` in re3coop.ini; the default is client. Both or neither host: logged, and no enemy sharing.
  - **Kind 2 = enemies,** host to client, every gameplay frame while the client is in the host's room. Each packet stays under 1200 bytes: a head (stage, room, host frame number, total enemies, records in this packet), then the records.
    - Each 32-byte record: index, type, part count, animation, frame, state[4], hidden bit, HP, floor, angles[3], X/Y/Z. Then part count x 0x14 bytes of part rotations.
    - Index = the enemy's place among slots 2+ leaving out the ghost, so both PCs number a room's enemies the same way even if the ghost spawned between them.
    - A zombie record is 252 bytes. 12 enemies come to about 3 packets a frame, roughly 100 KB/s.
  - **The client mirrors:** once the host's data for its room arrives, `CharUpdateDispatch` calls `MirrorEnemy` instead of each enemy's own update, for as long as the client stays in that room.
    - Each frame it copies position, floor, angles, HP, state (when the host's main state isn't 0), animation, frame, the hidden bit and part rotations.
    - Exceptions: an enemy still in its own setup (state 0) runs it first. An enemy with no host match (missing, or another type) is frozen and logged.
    - Before each copy it compares the enemy's HP and state with what it wrote last frame. A difference means the client's own game changed it (a hit), logged as `[hit]`.
- Receiver drops packets with a bad size/magic/version, and older sequence numbers from the same session. A new session id resets the peer's state (their DLL restarted). A packet with our own session id is our echo (loopback test) and is shown 1500 units to the side.
- Ghost rules (`lobby` branch, in milliseconds so they also run while our game is paused): shows the newest state; frozen if no state for 2 s (door/menu on the other PC, their heartbeats still arrive); hidden if no packets at all for 10 s, the peer is in another room, or only heartbeats for 60 s (title screen, long pause).
- Verified: loopback (13:49 clip) and two PCs on a LAN (14:37 clip): ~30 packets/s each way, 0 dropped.
- `ghost-gun` branch: the state packet's former `pad` byte (after the part count) is the **weapon number** (block +0x46). Same size and version, so an older build sends 0 there. The `Smooth:` status line counts frames by new partner states (see CLAUDE.md).
- `smoothing` branch: received states also go into a 16-deep queue; the ghost plays one per frame with an adaptive reserve (1-6 states: the longest recent wait between packets, decaying when calm), F6 toggles it. The status checks (other room, gun) use the state being shown, so they lag the newest by the same 1-2 frames.
