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
| Position X | | | |
| Position Y | | | |
| Position Z | | | |
| Facing angle | | | |
| Health | `0x00A5CCC0` (`ResidentEvil3.exe+0x65CCC0`) | 2 bytes | Static, in .data. Max 200. Verified: setting 20 shows Danger. |
| Status (fine/caution/danger/poison) | | | |
| Current animation | | | |

## World

| Value | Address / pointer path | Type | Notes |
| --- | --- | --- | --- |
| Current stage | | | |
| Current room | | | |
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
| Room load | | |
| Spawn character | | |
| Enemy AI update | | |
| Damage applied | | |
| Item pickup | | |
| Door transition | | |
