// re3coop.cpp - Milestone 2: read RE3 game state from inside the game.
// Target: GOG ResidentEvil3.exe (SHA-256 f6ab367f...123ec), 32-bit.
// Build as a 32-bit DLL (see build.bat). Inject with Cheat Engine:
// Memory View -> Tools -> Inject DLL. Press END in-game to unload.

#include <windows.h>
#include <cstdio>
#include <cstdint>

// ---- Addresses (see docs/memory-map.md) ------------------------------------
namespace addr {
    constexpr uintptr_t Player      = 0x00A5CBF4; // Jill's character block
    constexpr uintptr_t CharList    = 0x00A5CDC4; // array of character pointers
    constexpr uintptr_t CharListEnd = 0x00A5CE6C; // pointer to end of the list
    constexpr uintptr_t Stage       = 0x00A61FA6; // int16, 0-based
    constexpr uintptr_t Room        = 0x00A61FA8; // int16
}

// ---- Offsets inside a character block (same for Jill and enemies) ----------
namespace off {
    constexpr uintptr_t X      = 0x34; // int32
    constexpr uintptr_t Y      = 0x38; // int32, negative is up
    constexpr uintptr_t Z      = 0x3C; // int32
    constexpr uintptr_t Type   = 0x4A; // uint8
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

    printf("\n=== Room R%X%02X | Jill HP %d | pos (%d, %d, %d) ===\n",
           stage + 1, room, jill.health, jill.x, jill.y, jill.z);
    printf("Characters after Jill's slots: %d\n", count);

    for (int i = 0; i < count; ++i) {
        int slot = kFirstEnemySlot + i;
        uintptr_t block = Read<uint32_t>(addr::CharList + slot * 4);
        Character c{};
        if (block && ReadCharacter(block, c)) {
            printf("  slot %2d  type 0x%02X  HP %5d  pos (%d, %d, %d)%s\n",
                   slot, c.type, c.health, c.x, c.y, c.z,
                   c.health < 0 ? "  [dead]" : "");
        } else {
            printf("  slot %2d  (unreadable)\n", slot);
        }
    }
}

static DWORD WINAPI MainThread(LPVOID module) {
    AllocConsole();
    FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    SetConsoleTitleA("RE3 Co-op - state reader (END to unload)");
    printf("re3coop loaded. Printing game state every second. Press END to unload.\n");
    printf("Do NOT close this window with the X - that closes the game too.\n");

    // Check the END key every 50 ms; print the state once per second.
    int tick = 0;
    while (!(GetAsyncKeyState(VK_END) & 0x8000)) {
        if (tick % 20 == 0) PrintState();
        ++tick;
        Sleep(50);
    }

    printf("Unloading...\n");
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
