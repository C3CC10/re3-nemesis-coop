// re3coop.cpp - Milestone 2: read RE3 game state from inside the game.
// Target: GOG ResidentEvil3.exe (SHA-256 f6ab367f...123ec), 32-bit.
// Build as a 32-bit DLL (see build.bat). Inject with Cheat Engine:
// Memory View -> Tools -> Inject DLL. Press END in-game to unload.

#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstdarg>
#include <cstring>

// ---- Logging: console + build\re3coop.log (survives crashes) -------------
static FILE* g_log = nullptr;

static void OpenLog(HMODULE module) {
    char path[MAX_PATH];
    GetModuleFileNameA(module, path, MAX_PATH);
    char* dot = strrchr(path, '.');
    if (dot) strcpy_s(dot, path + MAX_PATH - dot, ".log");
    fopen_s(&g_log, path, "w");
}

static void Log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    if (g_log) {
        va_start(args, fmt);
        vfprintf(g_log, fmt, args);
        va_end(args);
        fflush(g_log);
    }
}

// ---- Addresses (see docs/memory-map.md) ------------------------------------
namespace addr {
    constexpr uintptr_t Player      = 0x00A5CBF4; // Jill's character block
    constexpr uintptr_t CharList    = 0x00A5CDC4; // array of character pointers
    constexpr uintptr_t CharListEnd = 0x00A5CE6C; // pointer to end of the list
    constexpr uintptr_t Stage       = 0x00A61FA6; // int16, 0-based
    constexpr uintptr_t Room        = 0x00A61FA8; // int16
    // Game function: clones a character block into the next free list slot
    // and returns the new block. cdecl, one argument: source block pointer.
    constexpr uintptr_t CloneCharacter = 0x00458080;
    constexpr uintptr_t RoomHeap       = 0x00A5C8A0; // next free room memory
    constexpr uintptr_t CharCounter    = 0x00A5CBEF; // byte
    // Per-type update functions for list characters (slots 1+), indexed by
    // the type byte. Called every frame from the loop at 0x0042B978 as
    // cdecl void fn(block*). Jill's type has no entry here.
    constexpr uintptr_t TypeUpdateTable = 0x00A5E508;
    // Setup the game runs right after every clone (see 0x0048B7C4):
    constexpr uintptr_t SetupCollision  = 0x00456DB0; // cdecl (blk+0x160, 0, size, 0, blk+0x34)
    constexpr uintptr_t RegisterSubObj  = 0x0045C340; // cdecl (blk+0x80, 0)
    // Installs a model's weld data on a character: per welded part +0xA2 |= 0x10
    // and +0xA8 = its weld entry; block +0x11C = joint table. cdecl (block, blob).
    constexpr uintptr_t WeldSetup       = 0x00433A60;
    // A single 'ret' (0xC3) inside the game's code. Used as a do-nothing
    // update function on unload, so a leftover ghost just freezes in place.
    constexpr uintptr_t GameRet         = 0x004637A5;
    // Game-thread hook point. The per-frame gameplay function (0x0042B0E0)
    // has a 5-byte 'call 0x00426730' here, right before it updates the
    // characters. That callee only sets bit 0x04000000 in 0x00A5C880.
    // The call runs on every gameplay frame, in any room, with or without enemies.
    constexpr uintptr_t FrameHookSite   = 0x0042B8EA;
    constexpr uintptr_t FrameHookTarget = 0x00426730;
}

// ---- Offsets inside a character block (same for Jill and enemies) ----------
namespace off {
    constexpr uintptr_t X      = 0x34; // int32
    constexpr uintptr_t Y      = 0x38; // int32, negative is up
    constexpr uintptr_t Z      = 0x3C; // int32
    constexpr uintptr_t Type   = 0x4A; // uint8
    constexpr uintptr_t Facing = 0x6E; // int16, Y angle, 4096 = one turn (X at 0x6C, Z at 0x70)
    constexpr uintptr_t Health = 0xCC; // int16, below 0 = dead
    // int16, floor height under the character (same units as Y). The game's
    // per-frame loop at 0x0042BAA0 draws each character's shadow at this
    // height (0x00457130); X/Z come from the position at +0x34.
    constexpr uintptr_t Floor  = 0x122;
}

constexpr int kFirstEnemySlot = 2;
constexpr int kMaxSlots       = 42;

// Counts calls to our frame hook (game thread); printed with the state.
static volatile LONG g_hookFrames = 0;

template <typename T>
T Read(uintptr_t address) { return *reinterpret_cast<volatile T*>(address); }

struct Character {
    int32_t x, y, z;
    uint8_t type;
    int16_t health;
};

// Reads one character block. Returns false if the memory isn't readable
// (for example, a stale pointer during a room change).
static bool ReadCharacter(uintptr_t block, Character& out) {
    __try {
        out.x      = Read<int32_t>(block + off::X);
        out.y      = Read<int32_t>(block + off::Y);
        out.z      = Read<int32_t>(block + off::Z);
        out.type   = Read<uint8_t>(block + off::Type);
        out.health = Read<int16_t>(block + off::Health);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void PrintState() {
    int16_t stage = Read<int16_t>(addr::Stage);
    int16_t room  = Read<int16_t>(addr::Room);

    Character jill{};
    ReadCharacter(addr::Player, jill);

    uintptr_t end   = Read<uint32_t>(addr::CharListEnd);
    uintptr_t first = addr::CharList + kFirstEnemySlot * 4;
    int count = (end >= first) ? static_cast<int>((end - first) / 4) : 0;
    if (count > kMaxSlots - kFirstEnemySlot) count = 0; // list not ready

    Log("\n=== Room R%X%02X | Jill HP %d | pos (%d, %d, %d) ===\n",
           stage + 1, room, jill.health, jill.x, jill.y, jill.z);
    Log("Characters after Jill's slots: %d | frame hook calls: %ld\n", count, g_hookFrames);

    for (int i = 0; i < count; ++i) {
        int slot = kFirstEnemySlot + i;
        uintptr_t block = Read<uint32_t>(addr::CharList + slot * 4);
        Character c{};
        if (block && ReadCharacter(block, c)) {
            Log("  slot %2d  type 0x%02X  HP %5d  pos (%d, %d, %d)%s\n",
                   slot, c.type, c.health, c.x, c.y, c.z,
                   c.health < 0 ? "  [dead]" : "");
        } else {
            Log("  slot %2d  (unreadable)\n", slot);
        }
    }
}

// ---- Crash reporter: logs access violations on ANY thread after a spawn ---
static volatile LONG g_watchCrashes = 0;
static PVOID g_vehHandle = nullptr;

static LONG CALLBACK CrashReporter(EXCEPTION_POINTERS* ep) {
    if (!g_watchCrashes) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;

    CONTEXT* c = ep->ContextRecord;
    ULONG_PTR rw   = ep->ExceptionRecord->ExceptionInformation[0];
    ULONG_PTR bad  = ep->ExceptionRecord->ExceptionInformation[1];
    uintptr_t ret  = 0;
    __try { ret = *reinterpret_cast<uint32_t*>(c->Esp); } __except (1) {}

    Log("\n[CRASH] access violation (%s 0x%08X) at 0x%08X, thread %lu\n",
        rw ? "write" : "read", static_cast<unsigned>(bad),
        static_cast<unsigned>(c->Eip), GetCurrentThreadId());
    Log("[CRASH] eax=%08X ebx=%08X ecx=%08X edx=%08X\n",
        c->Eax, c->Ebx, c->Ecx, c->Edx);
    Log("[CRASH] esi=%08X edi=%08X ebp=%08X esp=%08X [esp]=%08X\n",
        c->Esi, c->Edi, c->Ebp, c->Esp, static_cast<unsigned>(ret));
    return EXCEPTION_CONTINUE_SEARCH; // let the game handle (or die) as usual
}

// ---- Ghost Player 2: our update function, run by the game every frame -----
static volatile uintptr_t g_ghostBlock = 0;
static volatile LONG g_ghostCalls = 0;
static int g_ghostType = -1; // table entry we installed, restored on unload

// Copies Jill's current pose into the ghost every frame: her facing angles and
// each body part's rotation. Only plain numbers are copied, never pointers, so
// the ghost's parts stay its own (sharing parts made the game apply the pose twice).
static volatile LONG g_mirrorPose = 0;

// Body part layout (0xBC bytes each, details in docs/memory-map.md):
//   +0x14 local matrix: rotation (9 shorts) at +0x14..+0x25, translation at +0x28..+0x33
//   +0x40 combined matrix (parent x local), used as the parent of child parts
//   +0xA2 flags (u16), bit 0x10 = has weld data; +0xA4 parent part ptr; +0xA8 weld entry ptr
// Welds draw the vertices at a part's edge with the neighboring part's matrix,
// so the seams (neck, joints) stay closed. They're installed once per model by
// the game's WeldSetup, see SetupGhostWelds below.

static void MirrorJillPose(uintptr_t ghost) {
    __try {
        uintptr_t jb = addr::Player;
        // Facing: rotation angles X/Y/Z at block +0x6C/+0x6E/+0x70 (4096 = one
        // turn). The game rebuilds the root matrix (+0x20) from these each frame.
        for (unsigned k = 0x6C; k < 0x72; k += 2)
            *reinterpret_cast<volatile uint16_t*>(ghost + k) = Read<uint16_t>(jb + k);

        uintptr_t jp = Read<uint32_t>(jb + 0x108);
        unsigned  jc = Read<uint8_t>(jb + 0x08);
        uintptr_t gp = Read<uint32_t>(ghost + 0x108);
        unsigned  gc = Read<uint8_t>(ghost + 0x08);
        if (!jp || !gp || jc > 32 || gc > 32) return;
        unsigned n = jc < gc ? jc : gc;
        for (unsigned i = 0; i < n; ++i) {
            // Rotation part of the local matrix, +0x14..+0x27.
            for (unsigned k = 0x14; k < 0x28; k += 4)
                *reinterpret_cast<volatile uint32_t*>(gp + i * 0xBC + k) = Read<uint32_t>(jp + i * 0xBC + k);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static bool logged = false;
        if (!logged) { logged = true; Log("[mirror] exception while copying pose, mirroring off.\n"); }
        InterlockedExchange(&g_mirrorPose, 0);
    }
}

static void DumpParts(const char* label, uintptr_t block); // defined below

// F7: compare Jill and the ghost right now (parts + first 0x100 bytes of the blocks).
static void DumpCompare() {
    if (!g_ghostBlock) { Log("[F7] No ghost.\n"); return; }
    Log("[F7] ---- compare Jill and the ghost ----\n");
    DumpParts("jill ", addr::Player);
    DumpParts("ghost", g_ghostBlock);
    __try {
        uintptr_t jp = Read<uint32_t>(addr::Player + 0x108), gp = Read<uint32_t>(g_ghostBlock + 0x108);
        unsigned jc = Read<uint8_t>(addr::Player + 0x08), gc = Read<uint8_t>(g_ghostBlock + 0x08);
        unsigned n = jc < gc ? jc : gc;
        if (n > 32) n = 32;
        for (unsigned i = 0; i < n; ++i) {
            for (unsigned k = 0; k < 0xBC; k += 4) {
                uint32_t a = Read<uint32_t>(jp + i * 0xBC + k), b = Read<uint32_t>(gp + i * 0xBC + k);
                if (a == b) continue;
                bool aPtr = a >= jp && a < jp + jc * 0xBC, bPtr = b >= gp && b < gp + gc * 0xBC;
                if (aPtr && bPtr && a - jp == b - gp) continue; // same relative pointer
                if (a - addr::Player == b - g_ghostBlock && a - addr::Player < 0x1FC) continue;
                Log("[F7] part #%2u +0x%02X jill 0x%08X  ghost 0x%08X\n", i, k, a, b);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("[F7] part diff failed\n"); }
    __try {
        for (unsigned k = 0; k < 0x100; k += 2) {
            uint16_t a = Read<uint16_t>(addr::Player + k), b = Read<uint16_t>(g_ghostBlock + k);
            if (a != b) Log("[F7] block +0x%03X jill %6d (0x%04X)  ghost %6d (0x%04X)\n",
                            k, static_cast<int16_t>(a), a, static_cast<int16_t>(b), b);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("[F7] block read failed\n"); }
}

// Gives the ghost Jill's welds the same way the game sets them up for Jill:
// WeldSetup(block, blob) with her model's weld blob. The clone builds fresh
// parts without welds (floating head, loose legs). With a zombie template the
// block +0x11C was junk, and copying only the per-part welds stretched the body.
// The blob address isn't stored anywhere, but WeldSetup leaves two traces in
// Jill's block that pin it down: her first welded part's +0xA8 is blob + 8,
// and her block +0x11C is blob + (u16)blob[4]. Both are checked before calling.
static void SetupGhostWelds(uintptr_t ghost) {
    using WeldSetupFn = void(__cdecl*)(uintptr_t block, uintptr_t blob);
    uintptr_t jp = Read<uint32_t>(addr::Player + 0x108);
    unsigned  jc = Read<uint8_t>(addr::Player + 0x08);
    unsigned  gc = Read<uint8_t>(ghost + 0x08);
    if (!jp || jc > 32) { Log("[weld] Jill's parts look wrong. Skipping welds.\n"); return; }
    unsigned first = jc;
    for (unsigned i = 0; i < jc; ++i)
        if (Read<uint16_t>(jp + i * 0xBC + 0xA2) & 0x10) { first = i; break; }
    if (first == jc) { Log("[weld] Jill has no welded parts. Skipping welds.\n"); return; }

    uintptr_t blob  = Read<uint32_t>(jp + first * 0xBC + 0xA8) - 8;
    uint32_t  mask  = Read<uint32_t>(blob);
    uintptr_t table = blob + (Read<uint32_t>(blob + 4) & 0xFFFF);
    uintptr_t jillTable = Read<uint32_t>(addr::Player + 0x11C);
    bool firstBitOk = ((mask >> first) & 1) && (mask & ((1u << first) - 1)) == 0;
    bool fitsGhost  = gc >= 32 || (mask >> gc) == 0;
    if (!firstBitOk || table != jillTable || !fitsGhost) {
        Log("[weld] Jill's weld blob doesn't check out (blob 0x%08X, mask 0x%08X, table 0x%08X, "
            "Jill's 0x%08X, ghost parts %u). Skipping welds; the ghost will look unwelded.\n",
            static_cast<unsigned>(blob), mask, static_cast<unsigned>(table),
            static_cast<unsigned>(jillTable), gc);
        return;
    }
    reinterpret_cast<WeldSetupFn>(addr::WeldSetup)(ghost, blob);
    Log("[weld] WeldSetup(ghost 0x%08X, blob 0x%08X): welded parts mask 0x%08X, joint table 0x%08X\n",
        static_cast<unsigned>(ghost), static_cast<unsigned>(blob), mask,
        Read<uint32_t>(ghost + 0x11C));
}

static void __cdecl GhostUpdate(uintptr_t block) {
    if (InterlockedIncrement(&g_ghostCalls) == 1)
        Log("[ghost] Update running on game thread %lu for block 0x%08X\n",
            GetCurrentThreadId(), static_cast<unsigned>(block));
    // Test behavior: follow Jill, 1500 units to her side.
    auto pos = [](uintptr_t b, uintptr_t o) {
        return reinterpret_cast<volatile int32_t*>(b + o);
    };
    *pos(block, off::X) = *pos(addr::Player, off::X) + 1500;
    *pos(block, off::Y) = *pos(addr::Player, off::Y);
    *pos(block, off::Z) = *pos(addr::Player, off::Z);
    // Jill's update keeps her floor height current; nothing does it for the
    // ghost, so without this its shadow stays at the height where it spawned.
    *reinterpret_cast<volatile int16_t*>(block + off::Floor) = Read<int16_t>(addr::Player + off::Floor);
    if (g_mirrorPose) MirrorJillPose(block);
}

// Exception details for the __except blocks around game calls during a spawn.
static DWORD g_exCode = 0;
static uintptr_t g_exAddr = 0;

static int RecordException(EXCEPTION_POINTERS* ep) {
    g_exCode = ep->ExceptionRecord->ExceptionCode;
    g_exAddr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_EXECUTE_HANDLER;
}

// The spawn runs on the GAME thread: F10 only sets g_spawnPending, and our
// frame hook (FrameHook, below) spawns the ghost on the next gameplay frame,
// just before the game updates its characters. The clone template is a copy
// of Jill's own block, so no enemy is needed.
static volatile LONG g_spawnPending = 0;
// Set by F10. From then on the frame hook re-spawns the ghost whenever it's
// missing from the character list (the game rebuilds the list in every room).
static volatile LONG g_ghostWanted = 0;

// Logs a character's body-part table (block + 0x108, count in block + 0x08,
// 0xBC bytes per part). Fields as written by the model builder at 0x435F30.
static void DumpParts(const char* label, uintptr_t block) {
    __try {
        uint8_t count = Read<uint8_t>(block + 0x08);
        uintptr_t parts = Read<uint32_t>(block + 0x108);
        Log("[parts] %s block 0x%08X: %u parts at 0x%08X, mesh 0x%08X, skel 0x%08X / 0x%08X\n",
            label, static_cast<unsigned>(block), count, static_cast<unsigned>(parts),
            Read<uint32_t>(block + 0x14), Read<uint32_t>(block + 0x10C), Read<uint32_t>(block + 0xE8));
        if (count > 32) count = 32;
        for (unsigned i = 0; i < count; ++i) {
            uintptr_t p = parts + i * 0xBC;
            Log("[parts] %s #%2u mesh 0x%08X off (%6d,%6d,%6d) link 0x%08X parent 0x%08X\n",
                label, i, Read<uint32_t>(p + 0x08),
                Read<int32_t>(p + 0x28), Read<int32_t>(p + 0x2C), Read<int32_t>(p + 0x30),
                Read<uint32_t>(p + 0x6C), Read<uint32_t>(p + 0xA4));
            // Weld data: +0xA2 flags (bit 0x10 = has weld), +0xA8 -> 8-byte entry;
            // stream = entry + (u16)entry[0]. The stream starts with a part index,
            // so this shows which parts each part's welds reference.
            uint16_t a0 = Read<uint16_t>(p + 0xA0), a2 = Read<uint16_t>(p + 0xA2);
            uint32_t a8 = Read<uint32_t>(p + 0xA8);
            if (!(a2 & 0x10) || !a8) {
                Log("[weld]  %s #%2u a0 %04X a2 %04X a8 0x%08X\n", label, i, a0, a2, a8);
                continue;
            }
            __try {
                uint32_t e0 = Read<uint32_t>(a8), e1 = Read<uint32_t>(a8 + 4);
                uintptr_t s = a8 + (e0 & 0xFFFF);
                char hex[24 * 3 + 1];
                for (unsigned b = 0; b < 24; ++b)
                    snprintf(hex + b * 3, 4, "%02X ", Read<uint8_t>(s + b));
                Log("[weld]  %s #%2u a0 %04X a2 %04X a8 0x%08X entry %08X %08X stream: %s\n",
                    label, i, a0, a2, a8, e0, e1, hex);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Log("[weld]  %s #%2u a0 %04X a2 %04X a8 0x%08X (entry unreadable)\n", label, i, a0, a2, a8);
            }
        }
        // Weld joint table at block +0x11C: 3 shorts per part index (read by 0x00433CD0).
        uint32_t jt = Read<uint32_t>(block + 0x11C);
        Log("[joint] %s block+0x11C = 0x%08X\n", label, jt);
        if (jt) {
            __try {
                for (unsigned i = 0; i < 23; i += 4) {
                    char line[160]; int len = 0;
                    for (unsigned j = i; j < i + 4 && j < 23; ++j)
                        len += snprintf(line + len, sizeof(line) - len, " #%2u (%6d,%6d,%6d)", j,
                                        Read<int16_t>(jt + j * 6), Read<int16_t>(jt + j * 6 + 2),
                                        Read<int16_t>(jt + j * 6 + 4));
                    Log("[joint] %s%s\n", label, line);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Log("[joint] %s table unreadable\n", label);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("[parts] %s: unreadable\n", label);
    }
}

// Logs a block's raw bytes, 16 per line, so templates can be compared later.
static void DumpBlock(const char* label, uintptr_t block, size_t size) {
    for (size_t o = 0; o < size; o += 16) {
        Log("[block] %s +%03X  %08X %08X %08X %08X\n", label, static_cast<unsigned>(o),
            Read<uint32_t>(block + o), Read<uint32_t>(block + o + 4),
            Read<uint32_t>(block + o + 8), Read<uint32_t>(block + o + 12));
    }
}

// The clone copies 0x1FC bytes from its source, but Jill's block is directly
// followed by the character list (0x00A5CDC4), so it's only 0x1D0 bytes long.
// Cloning her block as is would copy list pointers into the ghost's last 0x2C
// bytes, so the template lives in our own buffer instead.
constexpr size_t kCloneSize     = 0x1FC;
constexpr size_t kJillBlockSize = addr::CharList - addr::Player; // 0x1D0

// Returns false if nothing was spawned. `verbose` adds the part and block dumps.
static bool DoSpawnOnGameThread(bool verbose) {
    using CloneFn = uintptr_t(__cdecl*)(uintptr_t source);
    using CollisionFn = void(__cdecl*)(uintptr_t, int, uint32_t, int, uintptr_t);
    using RegisterFn = void(__cdecl*)(uintptr_t, int);
    auto clone        = reinterpret_cast<CloneFn>(addr::CloneCharacter);
    auto setupCollide = reinterpret_cast<CollisionFn>(addr::SetupCollision);
    auto registerSub  = reinterpret_cast<RegisterFn>(addr::RegisterSubObj);

    uintptr_t end = Read<uint32_t>(addr::CharListEnd);
    int used = (end >= addr::CharList) ? static_cast<int>((end - addr::CharList) / 4) : kMaxSlots;
    if (used >= kMaxSlots - 1) { Log("[spawn] Character list full (%d slots used).\n", used); return false; }

    const uint8_t ghostType = 0x00;
    auto table = reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable);
    table[ghostType] = reinterpret_cast<uintptr_t>(&GhostUpdate);
    g_ghostType = ghostType;

    // Template: a copy of Jill's block, zeros after her 0x1D0 bytes.
    static uint8_t source[kCloneSize];
    memset(source, 0, sizeof(source));
    memcpy(source, reinterpret_cast<const void*>(addr::Player), kJillBlockSize);
    source[off::Type] = ghostType;
    // The update loop only runs characters whose flags (+0x00) have bit 0 set
    // and whose +0x47 has bit 7 clear. Jill normally has both already.
    uint32_t jillFlags = Read<uint32_t>(addr::Player);
    uint8_t  jill47    = Read<uint8_t>(addr::Player + 0x47);
    *reinterpret_cast<uint32_t*>(source) |= 1;
    source[0x47] &= 0x7F;

    // The clone builds the body parts from the mesh at +0x14 (part count in the
    // byte before it) and the skeleton header at +0x10C. Jill's mesh is already
    // in the copy. Her +0x10C is 0 (she keeps her skeleton header at +0xE8), and
    // the clone would read through that null pointer, so put the skeleton there.
    uint32_t jillMesh = Read<uint32_t>(addr::Player + 0x14);
    uint32_t jillSkel = Read<uint32_t>(addr::Player + 0xE8);
    if (verbose)
        Log("[spawn] Template = Jill's block: flags 0x%08X, +0x47 0x%02X, mesh 0x%08X (%u parts), "
            "skeleton 0x%08X (her +0x10C 0x%08X)\n", jillFlags, jill47, jillMesh,
            jillMesh ? Read<uint8_t>(jillMesh - 4) : 0, jillSkel, Read<uint32_t>(addr::Player + 0x10C));
    if (!jillMesh || !jillSkel) { Log("[spawn] Jill's model pointers are null. Aborting.\n"); return false; }
    *reinterpret_cast<uint32_t*>(source + 0x10C) = jillSkel;

    uintptr_t heapBefore = Read<uint32_t>(addr::RoomHeap);
    uintptr_t block = 0;
    __try {
        block = clone(reinterpret_cast<uintptr_t>(source));
        if (!block) { Log("[spawn] Clone returned null.\n"); return false; }

        // Mirror the game's own post-clone setup (from 0x0048B7C9).
        setupCollide(block + 0x160, 0, 0x012C0190, 0, block + off::X);
        uintptr_t parts = Read<uint32_t>(block + 0x108);
        auto w8  = [](uintptr_t a, uint8_t v)  { *reinterpret_cast<volatile uint8_t*>(a)  = v; };
        auto w16 = [](uintptr_t a, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(a) = v; };
        auto w32 = [](uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = v; };
        w16(block + 0x134, 100);
        w32(block + 0x13C, static_cast<uint32_t>(parts + 0x40));
        w16(block + 0x136, 0xFF9C);
        w8 (block + 0x138, 0x50);
        w8 (block + 0x139, 0xA0);
        w16(block + 0x13A, 100);
        w32(block + 0x140, 0);
        uintptr_t sub = block + 0x80;
        w32(sub + 0x04, static_cast<uint32_t>(block));
        w16(block + 0x9C, 0x1E);
        w16(sub + 0x1A, 0x1E);
        w16(sub + 0x1E, 100);
        w16(sub + 0x24, 0);
        w16(sub + 0x28, 0);
        w16(sub + 0x26, 0);
        w8 (sub + 0x01, 0);
        w8 (sub + 0x02, 2);
        registerSub(sub, 0);
    } __except (RecordException(GetExceptionInformation())) {
        Log("[spawn] CRASH during spawn: exception 0x%08X at 0x%08X\n",
            g_exCode, static_cast<unsigned>(g_exAddr));
        return false;
    }

    g_ghostBlock = block;
    InterlockedExchange(&g_watchCrashes, 1);
    // Still on the game thread, before the ghost is drawn for the first time.
    __try { SetupGhostWelds(block); }
    __except (RecordException(GetExceptionInformation())) {
        Log("[weld] Exception 0x%08X at 0x%08X during weld setup; the ghost will look unwelded.\n",
            g_exCode, static_cast<unsigned>(g_exAddr));
    }
    if (verbose) {
        DumpParts("jill ", addr::Player);
        DumpParts("ghost", block);
        DumpBlock("ghost", block, kCloneSize);
    }
    InterlockedExchange(&g_mirrorPose, 1);
    Log("[spawn] Spawned ghost in R%X%02X on game thread %lu at block 0x%08X, list slot %d "
        "(room heap 0x%08X -> 0x%08X)\n",
        Read<int16_t>(addr::Stage) + 1, Read<int16_t>(addr::Room), GetCurrentThreadId(),
        static_cast<unsigned>(block), used, static_cast<unsigned>(heapBefore),
        Read<uint32_t>(addr::RoomHeap));
    return true;
}

// Is the ghost in the current character list? Called on the game thread,
// which is the thread that rebuilds the list, so the list can't change
// while we read it. The type check catches a new room's character that
// happens to be allocated at the old ghost's address.
static bool GhostInList() {
    uintptr_t ghost = g_ghostBlock;
    if (!ghost) return false;
    uintptr_t end = Read<uint32_t>(addr::CharListEnd);
    for (uintptr_t a = addr::CharList; a < end && a < addr::CharList + kMaxSlots * 4; a += 4)
        if (Read<uint32_t>(a) == ghost) return Read<uint8_t>(ghost + off::Type) == 0x00;
    return false;
}

// ---- Game-thread hook ------------------------------------------------------
// FrameHook replaces the game's 'call 0x00426730' at 0x0042B8EA, so the game
// calls it once per gameplay frame on its own thread. It first does what the
// original call did, then our work. MSVC's cdecl keeps ebx/esi/edi/ebp intact,
// and the game reloads eax/ecx/edx after this call, so it's safe to swap in.
static bool g_hookInstalled = false;

// After a room change, wait this many gameplay frames (~1 s at the game's
// 30 updates per second) before re-spawning, so the new room's own setup
// has finished and its enemies get their list slots first.
constexpr int kRespawnDelayFrames = 30;
static int g_ghostMissingFrames = 0; // game thread only

static void __cdecl FrameHook() {
    reinterpret_cast<void(__cdecl*)()>(addr::FrameHookTarget)();
    if (InterlockedIncrement(&g_hookFrames) == 1)
        Log("[hook] Frame hook running on game thread %lu\n", GetCurrentThreadId());

    if (g_spawnPending && InterlockedExchange(&g_spawnPending, 0)) {
        if (DoSpawnOnGameThread(true)) {
            InterlockedExchange(&g_ghostWanted, 1);
            Log("[spawn] The ghost now follows you into every room.\n");
        }
        return;
    }
    if (!g_ghostWanted) return;
    if (GhostInList()) { g_ghostMissingFrames = 0; return; }
    if (++g_ghostMissingFrames < kRespawnDelayFrames) return;
    g_ghostMissingFrames = 0;
    g_ghostBlock = 0;
    if (!DoSpawnOnGameThread(false)) {
        // Don't retry every second if spawning fails; F10 tries again.
        InterlockedExchange(&g_ghostWanted, 0);
        Log("[spawn] Re-spawn failed. The ghost stays away until you press F10.\n");
    }
}

// Points the 5-byte call at `site` (E8 + 4-byte offset from the next
// instruction) at `to`, but only if it currently calls `from`. The call lies
// inside one aligned 8-byte block, so a single locked 8-byte compare-exchange
// swaps it: the game thread never sees a half-written offset.
static bool RetargetCall(uintptr_t site, uintptr_t from, uintptr_t to) {
    uintptr_t blockAddr = site & ~static_cast<uintptr_t>(7);
    size_t at = site - blockAddr;
    if (at + 5 > 8) { Log("[hook] Call at 0x%08X crosses an 8-byte boundary.\n", site); return false; }
    auto p = reinterpret_cast<volatile LONG64*>(blockAddr);

    LONG64 oldValue = *p;
    uint8_t bytes[8];
    memcpy(bytes, &oldValue, 8);
    int32_t rel;
    memcpy(&rel, bytes + at + 1, 4);
    uintptr_t current = site + 5 + rel;
    if (bytes[at] != 0xE8 || current != from) {
        Log("[hook] 0x%08X is not 'call 0x%08X' (opcode 0x%02X, target 0x%08X). Not patching.\n",
            static_cast<unsigned>(site), static_cast<unsigned>(from), bytes[at],
            static_cast<unsigned>(current));
        return false;
    }
    int32_t newRel = static_cast<int32_t>(to - (site + 5));
    memcpy(bytes + at + 1, &newRel, 4);
    LONG64 newValue;
    memcpy(&newValue, bytes, 8);

    DWORD protect = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(blockAddr), 8, PAGE_EXECUTE_READWRITE, &protect)) {
        Log("[hook] VirtualProtect failed (%lu).\n", GetLastError());
        return false;
    }
    LONG64 seen = InterlockedCompareExchange64(p, newValue, oldValue);
    VirtualProtect(reinterpret_cast<void*>(blockAddr), 8, protect, &protect);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(blockAddr), 8);
    return seen == oldValue;
}

static void RequestSpawn() {
    if (!g_hookInstalled) { Log("[spawn] The frame hook isn't installed (see the start of the log).\n"); return; }
    if (g_ghostWanted) { Log("[spawn] The ghost is already on. It re-spawns by itself in each new room.\n"); return; }
    if (g_spawnPending) { Log("[spawn] Spawn already pending, waiting for the game.\n"); return; }

    auto table = reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable);
    if (table[0] && table[0] != reinterpret_cast<uintptr_t>(&GhostUpdate)) {
        Log("[spawn] Type 0x00 already has an update function. Not spawning.\n");
        return;
    }

    InterlockedExchange(&g_spawnPending, 1);
    Log("[spawn] Spawn requested. The ghost appears on the next gameplay frame.\n");
}

// F8: record memory 0xA58000-0xA64000 every 33 ms for 8 s into build\angle_rec.bin.
// Used offline to find the value that tracks Jill's facing (computed from her
// root matrix at block + 0x20). File: "RE3R" magic, u32 start, u32 size,
// u32 samples, then samples * size raw bytes.
static void RecordRegion(HMODULE module) {
    constexpr uintptr_t kStart = 0x00A58000, kSize = 0xC000;
    constexpr int kSamples = 240;
    char path[MAX_PATH];
    GetModuleFileNameA(module, path, MAX_PATH);
    char* slash = strrchr(path, '\\');
    if (slash) strcpy_s(slash + 1, path + MAX_PATH - (slash + 1), "angle_rec.bin");
    FILE* f = nullptr;
    fopen_s(&f, path, "wb");
    if (!f) { Log("[F8] Could not open %s\n", path); return; }
    uint32_t header[4] = { 0x52335245u /* "ER3R" */, kStart, kSize, kSamples };
    fwrite(header, sizeof(header), 1, f);
    static uint8_t buf[kSize];
    Log("[F8] Recording for 8 seconds: turn LEFT slowly, then RIGHT slowly.\n");
    for (int i = 0; i < kSamples; ++i) {
        __try { memcpy(buf, reinterpret_cast<const void*>(kStart), kSize); }
        __except (EXCEPTION_EXECUTE_HANDLER) { memset(buf, 0, kSize); }
        fwrite(buf, kSize, 1, f);
        Sleep(33);
    }
    fclose(f);
    Log("[F8] Done. Saved %s\n", path);
}

static DWORD WINAPI MainThread(LPVOID module) {
    OpenLog(static_cast<HMODULE>(module));
    g_vehHandle = AddVectoredExceptionHandler(1, CrashReporter);
    AllocConsole();
    FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    SetConsoleTitleA("RE3 Co-op - state reader (END to unload)");
    Log("re3coop loaded. Printing game state every second. Press END to unload.\n");
    Log("Do NOT close this window with the X - that closes the game too.\n");
    g_hookInstalled = RetargetCall(addr::FrameHookSite, addr::FrameHookTarget,
                                   reinterpret_cast<uintptr_t>(&FrameHook));
    Log(g_hookInstalled ? "[hook] Game-thread hook installed at 0x%08X.\n"
                        : "[hook] Could not install the game-thread hook at 0x%08X. F10 won't work.\n",
        static_cast<unsigned>(addr::FrameHookSite));
    Log("F10 = spawn the ghost Player 2 (any room; it then follows you into every room). "
        "F7 = log Jill vs ghost. F8 = record memory for 8 s.\n");

    // Check the END key every 50 ms; print the state once per second.
    int tick = 0;
    while (!(GetAsyncKeyState(VK_END) & 0x8000)) {
        static bool f10WasDown = false;
        bool f10Down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        if (f10Down && !f10WasDown) RequestSpawn();
        f10WasDown = f10Down;
        static bool f7WasDown = false;
        bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if (f7Down && !f7WasDown) DumpCompare();
        f7WasDown = f7Down;
        static bool f8WasDown = false;
        bool f8Down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (f8Down && !f8WasDown) RecordRegion(static_cast<HMODULE>(module));
        f8WasDown = f8Down;
        if (tick % 20 == 0) PrintState();
        ++tick;
        Sleep(50);
    }

    Log("Unloading...\n");
    if (g_vehHandle) RemoveVectoredExceptionHandler(g_vehHandle);
    InterlockedExchange(&g_spawnPending, 0);
    InterlockedExchange(&g_ghostWanted, 0);
    // If the game's call can't be restored, it still points into this DLL:
    // freeing the DLL would make the next frame jump into unloaded memory.
    bool safeToFree = true;
    if (g_hookInstalled) {
        if (RetargetCall(addr::FrameHookSite, reinterpret_cast<uintptr_t>(&FrameHook), addr::FrameHookTarget)) {
            Log("Game-thread hook removed (original call restored).\n");
        } else {
            safeToFree = false;
            Log("WARNING: could not restore the call at 0x%08X. The DLL stays loaded so the game keeps running.\n",
                static_cast<unsigned>(addr::FrameHookSite));
        }
    }
    InterlockedExchange(&g_mirrorPose, 0);
    if (g_ghostType >= 0) {
        // Leave a room with the ghost before unloading: until the room is
        // reloaded, the ghost still exists and would have no update function.
        // Never set this to 0: if the ghost is still in the room, the game
        // calls this entry next frame. Point it at a 'ret' in the game instead.
        reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable)[g_ghostType] = addr::GameRet;
        Log("Ghost update replaced with a no-op (ghost freezes until the room changes).\n");
    }
    Sleep(200); // let any in-progress call to our code finish before unloading
    FILE* log = g_log;
    g_log = nullptr;
    if (log) fclose(log);
    if (f) fclose(f);
    FreeConsole();
    if (!safeToFree) ExitThread(0);
    FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        HANDLE t = CreateThread(nullptr, 0, MainThread, module, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
