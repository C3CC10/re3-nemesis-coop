# RE3 Nemesis Online Co-op

Online two-player co-op for the full campaign of **Resident Evil 3: Nemesis (1999)** on PC. Each player runs their own copy of the game on their own PC.

> **Status: early development.** Nothing is playable yet. Follow the roadmap below for progress.

## Goals

- Play the whole RE3 campaign with a friend over the internet
- Host-authoritative networking: the host runs the world, the client mirrors it
- Separate inventories, with every pickup existing once for both players
- A revive system instead of instant death
- Two presets: **Survival Horror** (original enemy counts, scarce ammo) and **Action Horror** (more enemies, ammo drops)
- A Nemesis aggro system: he chases the nearest player, switches when his target is down, and turns on whoever shoots him hardest

## Requirements

- Resident Evil 3: Nemesis, **GOG version** (32-bit Windows)
- Both players on the same game version and the same mod version

## Roadmap

- [ ] 0. Announce project; confirm no existing classic RE3 co-op mod
- [x] 1. Memory map: Jill's position, health, current room, enemy list
- [x] 2. Injected DLL that reads and prints those values
- [ ] 3. Ghost Player 2 drawn in the same room
- [ ] 4. Two PCs connected over ENet
- [ ] 5. Ghost driven by the other PC's position (proof of concept)
- [ ] 6. Tethered doors and room transitions
- [ ] 7. Enemy sync
- [ ] 8. Items, flags, story, Nemesis aggro, Live Selections
- [ ] 9. Revive system and difficulty presets
- [ ] 10. Room authority (players in different rooms), Carlos as Player 2, polish

## How it works

The mod is a C++ DLL injected into the game. It hooks game functions found through reverse engineering (Ghidra, x32dbg, Cheat Engine) and syncs the two games over UDP using [ENet](https://github.com/lsalzman/enet).

Phase 1 keeps both players in the same room (tethered). Phase 2 lets players split up, with each room run by whoever is in it.

## Repository layout

```
docs/       Design notes and the memory map
src/        DLL source code
tools/      Helper scripts and Cheat Engine tables
```

## Legal

This project contains **no game files or Capcom code**. You must own a legal copy of Resident Evil 3: Nemesis to use it. Resident Evil is a trademark of Capcom; this project is not affiliated with or endorsed by Capcom.

## Credits and references

- [Resident Evil PC decompilation](https://github.com/ecruells/resident-evil-pc-decomp) — reference for classic RE code structure
- Aydan Watkins' RE1 co-op mod and Depmify's RE1 SHATTERED — proof that classic RE co-op works
- [revelations2-coop](https://github.com/dolbaras/revelations2-coop) — design reference for host-authoritative campaign co-op

## License

MIT — see [LICENSE](LICENSE).
