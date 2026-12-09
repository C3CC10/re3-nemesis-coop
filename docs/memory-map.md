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
| Facing angle | | | |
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
| Enemy list base | | | |
| Max enemies per room | | | |
| Enemy struct size | | | |
| Enemy type | | | offset in struct |
| Enemy position | | | offset in struct |
| Enemy health | | | offset in struct |
| Enemy state / AI | | | offset in struct |

## Functions

| Function | Address | What it does |
| --- | --- | --- |
| Main game loop | | |
| Room load | `0x004684D0` | Builds `R???.rdt` from stage and room, using the hex table at `0x0051BD24`. |
| Spawn character | | |
| Enemy AI update | | |
| Damage applied | | |
| Item pickup | | |
| Door transition | | |
