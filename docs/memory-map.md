# Memory Map — RE3 Nemesis (GOG)

Notes on where the game keeps its data in memory. Addresses are for the GOG executable; record the exe's SHA-256 so notes stay tied to one build.

**Game exe:** `TODO`  
**SHA-256:** `TODO`  
**Classic REbirth:** yes / no (version: `TODO`)

## Player (Jill)

| Value | Address / pointer path | Type | Notes |
| --- | --- | --- | --- |
| Position X | | | |
| Position Y | | | |
| Position Z | | | |
| Facing angle | | | |
| Health | | | |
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
