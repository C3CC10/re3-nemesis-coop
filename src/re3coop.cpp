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
    // A single 'ret' (0xC3) inside the game's code. Used as a do-nothing
    // update function on unload, so a leftover ghost just freezes in place.
    constexpr uintptr_t GameRet         = 0x004637A5;
}

// ---- Offsets inside a character block (same for Jill and enemies) ----------
namespace off {
    constexpr uintptr_t X      = 0x34; // int32
    constexpr uintptr_t Y      = 0x38; // int32, negative is up
    constexpr uintptr_t Z      = 0x3C; // int32
    constexpr uintptr_t Type   = 0x4A; // uint8
    constexpr uintptr_t Facing = 0x6E; // int16, Y angle, 4096 = one turn (X at 0x6C, Z at 0x70)
    constexpr uintptr_t Health = 0xCC; // int16, below 0 = dead
}

constexpr int kFirstEnemySlot = 2;
constexpr int kMaxSlots       = 42;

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
    Log("Characters after Jill's slots: %d\n", count);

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

// ---- Crash reporter: logs access violations on ANY thread after F9 -------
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

// Copies Jill's current pose into the ghost's own body parts, every frame.
// Parts are 0xBC bytes; pointers inside them that point into Jill's part
// table or Jill's block are rewritten to the ghost's, so the ghost's parts
// stay self-contained (sharing parts made the game apply the pose twice).
static volatile LONG g_mirrorPose = 0;
static volatile bool g_borrowingPartsFlag = false;

// Mirror modes (F12 cycles). A part is 0xBC bytes:
//   +0x14 local matrix: rotation (9 shorts) at +0x14..+0x25, translation at +0x28..+0x33
//   +0x40 combined matrix (parent x local), used as the parent of child parts
//   +0x74..+0x7F rotation angles (shorts)
static volatile LONG g_mirrorMode = 5;
static uint8_t g_ghostPartsSnapshot[32 * 0xBC];
static unsigned g_ghostPartsSnapshotCount = 0;
static volatile LONG g_restoreParts = 0; // set on mode change, done in GhostUpdate
static const char* kMirrorModeNames[] = {
    "0: full part copy (stretched)",
    "1: local rotation only (+0x14)",
    "2: combined rotation only (+0x40)",
    "3: rotation angles only (+0x74)",
    "4: local rotation + angles",
    "5: all except translation (+0x28..+0x3B) and combined matrix (+0x40..+0x5F)",
    "6: all except combined matrix (+0x40..+0x5F)",
    "7: all except translation (+0x28..+0x3B)",
};
constexpr int kMirrorModes = 8;

static void CopyPartRange(uintptr_t jp, uintptr_t jEnd, uintptr_t jb,
                          uintptr_t gp, uintptr_t gEnd, uintptr_t ghost,
                          unsigned i, unsigned from, unsigned to) {
    for (unsigned k = from; k < to; k += 4) {
        uint32_t v = Read<uint32_t>(jp + i * 0xBC + k);
        if (v >= jp && v < jEnd) {
            uint32_t r = static_cast<uint32_t>(v - jp + gp);
            if (r >= gEnd) continue;
            v = r;
        } else if (v >= jb && v < jb + 0x1FC) {
            v = static_cast<uint32_t>(v - jb + ghost);
        }
        *reinterpret_cast<volatile uint32_t*>(gp + i * 0xBC + k) = v;
    }
}

static void MirrorJillPose(uintptr_t ghost) {
    __try {
        if (InterlockedExchange(&g_restoreParts, 0) && g_ghostPartsSnapshotCount) {
            uintptr_t gp0 = Read<uint32_t>(ghost + 0x108);
            memcpy(reinterpret_cast<void*>(gp0), g_ghostPartsSnapshot, g_ghostPartsSnapshotCount * 0xBC);
        }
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
        uintptr_t jEnd = jp + jc * 0xBC, gEnd = gp + gc * 0xBC;
        int mode = g_mirrorMode;
        for (unsigned i = 0; i < n; ++i) {
            switch (mode) {
            case 0: CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x00, 0xBC); break;
            case 1: CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x14, 0x28); break;
            case 2: CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x40, 0x54); break;
            case 3: CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x74, 0x80); break;
            case 4: CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x14, 0x28);
                    CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x74, 0x80); break;
            case 5: CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x00, 0x28);
                    CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x3C, 0x40);
                    CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x60, 0xBC); break;
            case 6: CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x00, 0x40);
                    CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x60, 0xBC); break;
            case 7: CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x00, 0x28);
                    CopyPartRange(jp, jEnd, jb, gp, gEnd, ghost, i, 0x3C, 0xBC); break;
            }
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
    Log("[F7] ---- compare, mirror mode %s ----\n", kMirrorModeNames[g_mirrorMode]);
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

static void CycleMirrorMode() {
    LONG m = (g_mirrorMode + 1) % kMirrorModes;
    InterlockedExchange(&g_restoreParts, 1); // undo the previous mode's writes first
    InterlockedExchange(&g_mirrorMode, m);
    Log("[F6] Mirror mode %s\n", kMirrorModeNames[m]);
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
    if (g_mirrorPose && !g_borrowingPartsFlag) MirrorJillPose(block);
}

// EXPERIMENT (milestone 3): clone Jill's block to spawn a second Jill.
// Runs on our own thread for now. On an exception, logs where it happened
// and rolls back the list so the game doesn't trip over a half-built clone.
static DWORD g_exCode = 0;
static uintptr_t g_exAddr = 0;

static int RecordException(EXCEPTION_POINTERS* ep) {
    g_exCode = ep->ExceptionRecord->ExceptionCode;
    g_exAddr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_EXECUTE_HANDLER;
}

// The spawn runs on the GAME thread: F9 wraps the first enemy's update
// function; on the next frame the wrapper spawns the ghost (the same place
// self-duplicating enemies clone themselves), then unwraps itself.
using UpdateFn = void(__cdecl*)(uintptr_t block);
static volatile LONG g_spawnPending = 0;
static volatile LONG g_spawnJillModel = 0; // F10: give the ghost Jill's mesh + skeleton
static uint8_t   g_wrappedType = 0;
static uintptr_t g_wrappedOriginal = 0;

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
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("[parts] %s: unreadable\n", label);
    }
}

// F11: let the ghost borrow the real Jill's body parts (toggle).
static uint32_t g_ghostOwnParts = 0;
static bool g_borrowingParts = false;

static void ToggleBorrowParts() {
    if (!g_ghostBlock) { Log("[F11] No ghost yet. Spawn one with F10 first.\n"); return; }
    auto parts = reinterpret_cast<volatile uint32_t*>(g_ghostBlock + 0x108);
    auto count = reinterpret_cast<volatile uint8_t*>(g_ghostBlock + 0x08);
    static uint8_t ownCount = 0;
    if (!g_borrowingParts) {
        g_ghostOwnParts = *parts;
        ownCount = *count;
        *count = Read<uint8_t>(addr::Player + 0x08);
        *parts = Read<uint32_t>(addr::Player + 0x108);
        g_borrowingParts = true;
        g_borrowingPartsFlag = true;
        Log("[F11] Ghost now uses Jill's parts (0x%08X, %u parts).\n", *parts, *count);
    } else {
        *parts = g_ghostOwnParts;
        *count = ownCount;
        g_borrowingParts = false;
        g_borrowingPartsFlag = false;
        Log("[F11] Ghost back to its own parts (0x%08X).\n", *parts);
    }
}

static void DoSpawnOnGameThread(uintptr_t enemy) {
    using CloneFn = uintptr_t(__cdecl*)(uintptr_t source);
    using CollisionFn = void(__cdecl*)(uintptr_t, int, uint32_t, int, uintptr_t);
    using RegisterFn = void(__cdecl*)(uintptr_t, int);
    auto clone        = reinterpret_cast<CloneFn>(addr::CloneCharacter);
    auto setupCollide = reinterpret_cast<CollisionFn>(addr::SetupCollision);
    auto registerSub  = reinterpret_cast<RegisterFn>(addr::RegisterSubObj);

    const uint8_t ghostType = 0x00;
    auto table = reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable);
    table[ghostType] = reinterpret_cast<uintptr_t>(&GhostUpdate);
    g_ghostType = ghostType;

    static uint8_t source[0x1FC];
    memcpy(source, reinterpret_cast<const void*>(enemy), sizeof(source));
    source[off::Type] = ghostType;

    if (g_spawnJillModel) {
        // The clone builds the body parts from the mesh at +0x14 (part count
        // in the byte before it) and the skeleton header at +0x10C. Jill keeps
        // her skeleton header at +0xE8 instead.
        uint32_t jillMesh = Read<uint32_t>(addr::Player + 0x14);
        uint32_t jillSkel = Read<uint32_t>(addr::Player + 0xE8);
        uint32_t zMesh = *reinterpret_cast<uint32_t*>(source + 0x14);
        Log("[F10] Zombie mesh 0x%08X (%u parts), skeleton 0x%08X\n",
            zMesh, Read<uint8_t>(zMesh - 4), *reinterpret_cast<uint32_t*>(source + 0x10C));
        Log("[F10] Jill   mesh 0x%08X (%u parts), skeleton 0x%08X\n",
            jillMesh, Read<uint8_t>(jillMesh - 4), jillSkel);
        if (!jillMesh || !jillSkel) { Log("[F10] Jill's model pointers are null. Aborting.\n"); return; }
        *reinterpret_cast<uint32_t*>(source + 0x14)  = jillMesh;
        *reinterpret_cast<uint32_t*>(source + 0x10C) = jillSkel;
    }

    uintptr_t block = 0;
    __try {
        block = clone(reinterpret_cast<uintptr_t>(source));
        if (!block) { Log("[F9] Clone returned null.\n"); return; }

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
        Log("[F9] CRASH during spawn: exception 0x%08X at 0x%08X\n",
            g_exCode, static_cast<unsigned>(g_exAddr));
        return;
    }

    g_ghostBlock = block;
    g_borrowingParts = false;
    InterlockedExchange(&g_watchCrashes, 1);
    if (g_spawnJillModel) {
        DumpParts("jill ", addr::Player);
        DumpParts("ghost", block);
        g_ghostPartsSnapshotCount = Read<uint8_t>(block + 0x08);
        if (g_ghostPartsSnapshotCount > 32) g_ghostPartsSnapshotCount = 32;
        memcpy(g_ghostPartsSnapshot, reinterpret_cast<const void*>(Read<uint32_t>(block + 0x108)),
               g_ghostPartsSnapshotCount * 0xBC);
        InterlockedExchange(&g_mirrorPose, 1);
        Log("[mirror] Ghost now copies Jill's pose every frame. Mode %s (F6 to change, F7 to compare)\n",
            kMirrorModeNames[g_mirrorMode]);
    } else {
        InterlockedExchange(&g_mirrorPose, 0);
    }
    Log("[spawn] Spawned ghost on game thread %lu at block 0x%08X (template 0x%08X)\n",
        GetCurrentThreadId(), static_cast<unsigned>(block), static_cast<unsigned>(enemy));
}

static void __cdecl SpawnWrapper(uintptr_t block) {
    auto table = reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable);
    // Unwrap first, so this runs exactly once.
    table[g_wrappedType] = g_wrappedOriginal;
    if (InterlockedExchange(&g_spawnPending, 0)) DoSpawnOnGameThread(block);
    reinterpret_cast<UpdateFn>(g_wrappedOriginal)(block);
}

static void RequestSpawn(bool jillModel) {
    if (g_ghostBlock) {
        // Is the old ghost still in the character list?
        bool present = false;
        uintptr_t endNow = Read<uint32_t>(addr::CharListEnd);
        for (uintptr_t a = addr::CharList; a < endNow && a < addr::CharList + kMaxSlots * 4; a += 4)
            if (Read<uint32_t>(a) == g_ghostBlock) { present = true; break; }
        if (present) { Log("[F9] Ghost already exists in this room.\n"); return; }
        g_ghostBlock = 0; // room changed, the old ghost is gone
    }
    if (g_spawnPending) { Log("[F9] Spawn already pending, waiting for the game.\n"); return; }

    uintptr_t end   = Read<uint32_t>(addr::CharListEnd);
    uintptr_t first = addr::CharList + kFirstEnemySlot * 4;
    int count = (end >= first) ? static_cast<int>((end - first) / 4) : 0;
    if (count <= 0) { Log("[F9] No enemy in this room. Go to a room with a zombie.\n"); return; }
    if (count >= kMaxSlots - kFirstEnemySlot - 1) { Log("[F9] Character list full.\n"); return; }
    if (count > 32) count = 32;

    // Find an enemy the game is actively updating: alive and moving.
    // Dormant enemies (e.g. zombies lying on the floor) never run their
    // update function, so a trigger placed on them never fires.
    uintptr_t blocks[32] = {};
    Character before[32] = {};
    for (int i = 0; i < count; ++i) {
        blocks[i] = Read<uint32_t>(first + i * 4);
        if (blocks[i]) ReadCharacter(blocks[i], before[i]);
    }
    Sleep(300);
    int pick = -1;
    for (int i = 0; i < count && pick < 0; ++i) {
        Character now{};
        if (!blocks[i] || !ReadCharacter(blocks[i], now)) continue;
        bool moved = now.x != before[i].x || now.z != before[i].z;
        if (now.health > 0 && moved) pick = i;
    }
    if (pick < 0) {
        Log("[F9] No moving enemy found. Get a zombie to walk toward you, then press F9.\n");
        return;
    }

    auto table = reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable);
    if (table[0] && table[0] != reinterpret_cast<uintptr_t>(&GhostUpdate)) {
        Log("[F9] Type 0x00 already has an update function. Not spawning.\n");
        return;
    }
    uintptr_t enemy = blocks[pick];
    g_wrappedType = Read<uint8_t>(enemy + off::Type);
    g_wrappedOriginal = table[g_wrappedType];
    if (!g_wrappedOriginal || g_wrappedOriginal == reinterpret_cast<uintptr_t>(&SpawnWrapper)) {
        Log("[F9] Unexpected update function for type 0x%02X. Not spawning.\n", g_wrappedType);
        return;
    }

    InterlockedExchange(&g_spawnJillModel, jillModel ? 1 : 0);
    InterlockedExchange(&g_spawnPending, 1);
    table[g_wrappedType] = reinterpret_cast<uintptr_t>(&SpawnWrapper);
    Log("[F9] Spawn requested: slot %d (type 0x%02X, HP %d) is moving. Wrapped its update (0x%08X).\n",
        kFirstEnemySlot + pick, g_wrappedType, Read<int16_t>(enemy + off::Health),
        static_cast<unsigned>(g_wrappedOriginal));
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
    Log("F9 = zombie ghost. F10 = ghost with Jill's model. F11 = ghost borrows Jill's body parts (toggle).\n");

    // Check the END key every 50 ms; print the state once per second.
    int tick = 0;
    while (!(GetAsyncKeyState(VK_END) & 0x8000)) {
        static bool f9WasDown = false, f10WasDown = false;
        bool f9Down  = (GetAsyncKeyState(VK_F9)  & 0x8000) != 0;
        bool f10Down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        if (f9Down  && !f9WasDown)  RequestSpawn(false);
        if (f10Down && !f10WasDown) RequestSpawn(true);
        f9WasDown = f9Down; f10WasDown = f10Down;
        static bool f11WasDown = false;
        bool f11Down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
        if (f11Down && !f11WasDown) ToggleBorrowParts();
        f11WasDown = f11Down;
        static bool f6WasDown = false, f7WasDown = false;
        bool f6Down = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
        bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if (f6Down && !f6WasDown) CycleMirrorMode();
        if (f7Down && !f7WasDown) DumpCompare();
        f6WasDown = f6Down; f7WasDown = f7Down;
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
    if (InterlockedExchange(&g_spawnPending, 0) && g_wrappedOriginal) {
        reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable)[g_wrappedType] = g_wrappedOriginal;
        Log("Removed pending spawn wrapper.\n");
    }
    InterlockedExchange(&g_mirrorPose, 0);
    if (g_borrowingParts && g_ghostBlock) {
        *reinterpret_cast<volatile uint32_t*>(g_ghostBlock + 0x108) = g_ghostOwnParts;
        g_borrowingParts = false;
    }
    if (g_ghostType >= 0) {
        // Leave a room with the ghost before unloading: until the room is
        // reloaded, the ghost still exists and would have no update function.
        // Never set this to 0: if the ghost is still in the room, the game
        // calls this entry next frame. Point it at a 'ret' in the game instead.
        reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable)[g_ghostType] = addr::GameRet;
        Log("Ghost update replaced with a no-op (ghost freezes until the room changes).\n");
        Sleep(200); // let any in-progress call to our code finish before unloading
    }
    if (g_log) fclose(g_log);
    if (f) fclose(f);
    FreeConsole();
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
