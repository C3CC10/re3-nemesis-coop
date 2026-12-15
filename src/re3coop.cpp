// re3coop.cpp - RE3 online co-op: state reader, ghost Player 2, network link.
// Target: GOG ResidentEvil3.exe (SHA-256 f6ab367f...123ec), 32-bit.
// Build as a 32-bit DLL (see build.bat). Inject with Cheat Engine:
// Memory View -> Tools -> Inject DLL. Press END in-game to unload.

// Winsock headers must come before windows.h (windows.h pulls in the old
// winsock.h otherwise, and the two clash).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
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
    // The loop's 7-byte 'call [esi+edx*4+0x3DA8]' (esi = 0x00A5A760, so the
    // table above). Starts 8-byte aligned; the byte after it begins 'add esp,8'.
    constexpr uintptr_t CharUpdateCall  = 0x0042B978;
    constexpr uintptr_t Placeholder     = 0x00A5CE70; // empty list slots point here
    // Bit 31: zombies may target list slot 1 (the story partner) instead of
    // Jill, see the zombie update 0x004CA520.
    constexpr uintptr_t PartnerFlags    = 0x00A61F5C;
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
    // Enemy AI/animation (from the code, being checked by the logging below):
    constexpr uintptr_t State  = 0x04;  // 4 bytes: main state, sub-states
    constexpr uintptr_t Parts  = 0x08;  // uint8 part count (array at +0x108)
    constexpr uintptr_t Anim   = 0xC8;  // uint8 animation number
    constexpr uintptr_t Frame  = 0xC9;  // uint8 frame in that animation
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
    uintptr_t slot1 = Read<uint32_t>(addr::CharList + 4);
    bool partnerFlag = (Read<uint32_t>(addr::PartnerFlags) & 0x80000000u) != 0;
    if (slot1 == addr::Placeholder || !slot1)
        Log("Characters after Jill's slots: %d | frame hook calls: %ld | slot 1 empty%s\n",
            count, g_hookFrames, partnerFlag ? ", partner flag ON" : "");
    else
        Log("Characters after Jill's slots: %d | frame hook calls: %ld | slot 1 = type 0x%02X at 0x%08X%s\n",
            count, g_hookFrames, Read<uint8_t>(slot1 + off::Type), static_cast<unsigned>(slot1),
            partnerFlag ? ", partner flag ON" : "");

    for (int i = 0; i < count; ++i) {
        int slot = kFirstEnemySlot + i;
        uintptr_t block = Read<uint32_t>(addr::CharList + slot * 4);
        Character c{};
        if (block && ReadCharacter(block, c)) {
            // Flags bit 4 = hidden (see kFlagHidden).
            bool hidden = (Read<uint32_t>(block) & 0x10) != 0;
            // State bytes, animation:frame and part count, for the shared
            // world work (which fields drive an enemy's animation).
            uint32_t st = Read<uint32_t>(block + off::State);
            Log("  slot %2d  type 0x%02X  HP %5d  pos (%d, %d, %d)  state %02X.%02X.%02X.%02X  anim %3u:%-3u  parts %2u%s%s\n",
                   slot, c.type, c.health, c.x, c.y, c.z,
                   st & 0xFF, (st >> 8) & 0xFF, (st >> 16) & 0xFF, st >> 24,
                   Read<uint8_t>(block + off::Anim), Read<uint8_t>(block + off::Frame),
                   Read<uint8_t>(block + off::Parts),
                   c.health < 0 ? "  [dead]" : "", hidden ? "  [hidden]" : "");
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
        // Hip offset (part #0's translation): animated too, see 0x00436570.
        if (n) for (unsigned k = 0x28; k < 0x34; k += 4)
            *reinterpret_cast<volatile uint32_t*>(gp + k) = Read<uint32_t>(jp + k);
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

// ---- Network (milestone 4): Jill's state to and from the other PC ----------
// Every gameplay frame (game thread, from FrameHook) we send one UDP packet
// with local Jill's state to the peer and read every packet that arrived; the
// ghost shows the newest. UDP suits this: each packet replaces the one before,
// so a lost or late packet is simply skipped instead of holding up the rest.
// Everything runs on the game thread, so the game's memory can't change under
// us while we read or write it. Settings: re3coop.ini next to the DLL.
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

constexpr uint32_t kPacketMagic   = 0x4F433352; // bytes "R3CO"
// 2: header with a kind byte; lobby packets. 3: host/client roles and enemy
// packets (shared-world branch). 4: the whole pose (hip offset, visible parts,
// pose flags) and a frame number that ties enemies to the host's Jill. Builds
// with another version can't talk to this one (each side drops the other's
// packets and says so once).
constexpr uint16_t kPacketVersion = 4;
constexpr uint8_t  kKindState     = 0;    // gameplay: Jill's state, every frame
constexpr uint8_t  kKindLobby     = 1;    // outside gameplay: heartbeat + ready flag
constexpr uint8_t  kKindEnemies   = 2;    // host, gameplay: its room's enemies, every frame
constexpr uint8_t  kFlagFromHost  = 0x80; // header flags, any kind: the sender is the host
constexpr uint8_t  kLobbyReady    = 0x01; // lobby flags
constexpr int  kNetParts          = 24;   // Jill has 23 parts
constexpr int  kPartPoseSize      = 0x14; // part +0x14..+0x27: local rotation
// Ghost rules, in milliseconds (GetTickCount, so they also run while our own
// game is paused):
constexpr DWORD kPeerStaleMs   = 2000;  // no state for 2 s: freeze the ghost
constexpr DWORD kPeerGoneMs    = 10000; // no packets at all for 10 s: other game closed, hide
constexpr DWORD kPeerIdleMs    = 60000; // heartbeats but no gameplay for 60 s (title, long pause): hide
constexpr DWORD kPartnerLostMs = 3000;  // lobby: partner counts as disconnected
constexpr int  kDefaultPort       = 27300;
// Our own packets coming back (loopback test) are shown this far to the
// side, so the ghost doesn't stand inside Jill.
constexpr int32_t kLoopbackOffsetX = 1500;
// Character flags (block +0x00) bit 4: the game's own "hidden" bit. The draw
// function 0x004357D0 returns at once, the shadow update 0x00457130 switches
// the shadow off (flags & 0x30), and 0x0045C450 leaves the character out of
// the active sub-object (contact) list. The update loop doesn't check it, so
// a hidden ghost still gets its update call and can show itself again.
constexpr uint32_t kFlagHidden = 0x10;

#pragma pack(push, 1)
struct PacketHeader {
    uint32_t magic;          // kPacketMagic
    uint16_t version;        // kPacketVersion
    uint8_t  kind;           // kKindState or kKindLobby
    uint8_t  flags;          // lobby: kLobbyReady
    uint32_t session;        // random per DLL load, tells our own echo apart
    uint32_t seq;            // +1 per packet of either kind, to skip late ones
};
struct StatePacket {
    PacketHeader h;
    uint8_t  partCount;      // valid entries in parts[]
    uint8_t  weapon;         // block +0x46, the equipped weapon (0 from builds before ghost-gun)
    int16_t  stage, room;
    int32_t  x, y, z;        // block +0x34 / +0x38 / +0x3C
    int16_t  floor;          // block +0x122
    int16_t  angles[3];      // block +0x6C / +0x6E / +0x70
    uint32_t frame;          // the sender's gameplay frame; its enemy packets carry the same one
    int32_t  root[3];        // part #0 +0x28..+0x33: hip offset, animated (low when kneeling or lying)
    uint8_t  parts[kNetParts][kPartPoseSize];
};
struct LobbyPacket {
    PacketHeader h;
};
// Enemies, host -> client, every gameplay frame while the client is in the
// host's room. One frame's enemies are split over as many packets as needed
// to keep each under ~1200 bytes (no IP fragmentation). Each packet: this
// head, then `records` EnemyRecords, each followed by partCount * 0x14 bytes
// of part rotations.
struct EnemyPacketHead {
    PacketHeader h;
    int16_t  stage, room;
    uint32_t hostFrame;      // same number as the host's state packet of this frame
    uint8_t  total;          // enemies the host has in this room
    uint8_t  records;        // records in this packet
};
// "index" = the enemy's place among the room's characters in list slots 2+,
// leaving out the ghost. Both PCs spawn a room's enemies in the same order,
// but the ghost can land between them at a different place on each PC.
struct EnemyRecord {
    uint8_t  index, type, partCount;
    uint8_t  anim, frame;    // +0xC8 / +0xC9
    uint8_t  state[4];       // +0x04..+0x07
    uint8_t  unused;
    uint32_t flags;          // +0x00, only the kPoseFlags bits
    uint32_t partsShown;     // bit i = part i's flag bit 0 (drawn), e.g. a lost head is off
    int16_t  hp;             // +0xCC
    int16_t  floor;          // +0x122
    int16_t  angles[3];      // +0x6C / +0x6E / +0x70
    int16_t  tilt[2];        // +0x1BC / +0x1BE, used with the tilt flags
    int16_t  scaleY;         // +0xD0, used with the scale flag
    int32_t  x, y, z;
    int32_t  root[3];        // part #0 +0x28..+0x33: hip offset, animated
};
#pragma pack(pop)
static_assert(sizeof(EnemyRecord) == 58 && sizeof(EnemyPacketHead) == 26, "packet layout changed: bump kPacketVersion");
constexpr int kMaxEnemies      = 40;   // list slots 2..41
// Character flags the matrix builder 0x00435580 reads: hidden (0x10), tilt
// (0x40000, 0x80000: +0x1BC/+0x1BE) and vertical scale (0x100000: +0xD0).
constexpr uint32_t kPoseFlags  = 0x001C0010;
constexpr int kMaxEnemyParts   = 24;
constexpr int kMaxDatagram     = 1200; // our packets stay under this
constexpr int kRecvBufferSize  = 1500;

static SOCKET      g_sock = INVALID_SOCKET;
static sockaddr_in g_peerAddr = {};
static uint32_t    g_session = 0;
static volatile LONG g_sendSeq = 0;
static volatile LONG g_netSent = 0, g_netReceived = 0, g_netDropped = 0;
// Smoothness, measured before writing any smoothing: for each of our gameplay
// frames, how many new partner states arrived since the frame before. Both
// games run at 30 frames a second, so ideally every frame gets exactly 1. A
// frame with 0 followed by one with 2 is a late packet: the ghost stands still
// for a frame, then jumps. Pauses (doors, menus) aren't counted.
static volatile LONG g_framesByNew[4] = {}; // frames with 0 / 1 / 2 / 3+ new states
static volatile LONG g_longestWait = 0;     // most frames in a row with none
static int g_statesSinceFrame = 0;          // under g_netLock

// The socket is used by two threads: the game thread during gameplay (frame
// hook), and our main thread when the hook isn't running (title screen,
// loading, doors, menus). This lock keeps them from overlapping. Everything
// below about the peer is written while holding it.
static CRITICAL_SECTION g_netLock;
static uint32_t    g_peerSession = 0;
static uint32_t    g_peerSeq = 0;
static bool        g_peerKnown = false;     // any packet received
static DWORD       g_peerSeenTick = 0;      // GetTickCount of the last packet, any kind
static bool        g_peerInGame = false;    // their last packet was a state packet
static uint8_t     g_peerLobbyFlags = 0;    // flags of their last lobby packet
static StatePacket g_peer = {};             // their newest state packet
// Roles (shared world). The host's game is the world; the client's enemies
// copy the host's. Set with role=host in re3coop.ini; default client.
static bool        g_isHost = false;
static bool        g_peerIsHost = false;        // their packets carry kFlagFromHost
// The host's enemies, one entry per host frame, under g_netLock (written by
// NetReceive). The ghost plays the host's frames through the smoothing queue,
// a few frames late; the enemies of a frame are shown together with the
// host's Jill of that same frame, so a zombie and the Jill it bites stay in
// step and late packets are smoothed for both.
struct EnemyMirror {
    EnemyRecord r;
    uint8_t     parts[kMaxEnemyParts][0x14];
    uint32_t    frame;       // host frame it came from
    bool        have;
};
struct EnemyFrame {
    bool        used;
    uint32_t    frame;
    int16_t     stage, room;
    int         total;
    EnemyMirror e[kMaxEnemies];
};
constexpr int      kEnemyFrames = 16;           // as many as the state queue
static EnemyFrame  g_enemyFrames[kEnemyFrames]; // entry = host frame % 16
static DWORD       g_enemyInTick = 0;
static bool        g_enemyRestart = false;      // new session: forget the shown enemies' frame numbers
static uint32_t    g_sendFrame = 0;             // our own gameplay frame, game thread
// For the per-second log: host side sent, client side copied/frozen.
static volatile LONG g_enemyPacketsSent = 0, g_enemiesSent = 0;
static volatile LONG g_mirroredCount = 0, g_unmatchedCount = 0, g_mirrorAge = 0;
static bool        g_havePeer = false;      // have a state packet (this session)
static DWORD       g_peerStateTick = 0;     // GetTickCount when it arrived

// Smoothing (jitter buffer). Every state packet also goes into this queue,
// and the ghost takes one per frame (ApplyPeerState), keeping a reserve. So it
// plays the partner's frames in order, a few frames behind the newest: when
// packets are late, the reserve fills the gap instead of the ghost standing
// still and then jumping; when one is early, it waits in the reserve instead
// of being skipped.
// The reserve adapts (g_reserveTarget, set in CountNewStates): a wait of N
// frames between packets needs N states in reserve to bridge it, so the
// target rises to the longest recent wait (max 6), and after 5 s without
// such a wait it drops by one every 2 s. Measured: on a calm link (first
// two-PC data, 2026-12-13) nearly every hiccup is one late packet, target 1;
// in a zombie fight on the second test, packets came in clumps of 3-6 with
// waits of 3-4 frames, which a fixed reserve of 1-2 couldn't bridge.
// F6 turns smoothing off to compare (then the ghost shows the newest state).
constexpr int kStateQueueLen = 16;
constexpr int kMaxReserve    = 6;
static volatile LONG g_reserveTarget = 1;        // game thread writes
static StatePacket g_stateQueue[kStateQueueLen]; // under g_netLock
static int         g_queueHead = 0, g_queueCount = 0;
static volatile LONG g_smoothing = 1;
// What the ghost did, counted like the arrivals (pauses left out): frames it
// had no new state to show and stood still, and states it skipped to stay
// one frame behind (when more arrived than it plays).
static volatile LONG g_ghostStill = 0, g_ghostSkipped = 0;

static bool NetReady() { return g_sock != INVALID_SOCKET; }

// Status line for the once-per-second state print (main thread; the peer
// fields may be mid-update, which is fine for a display).
static void PrintNetStatus() {
    if (!NetReady()) return;
    DWORD ago = GetTickCount() - g_peerSeenTick;
    if (g_havePeer)
        Log("Net: sent %ld, received %ld, dropped %ld | peer in R%X%02X%s, last packet %lu ms ago\n",
            g_netSent, g_netReceived, g_netDropped, g_peer.stage + 1, g_peer.room,
            g_peerInGame ? "" : " (not in gameplay right now)", ago);
    else if (g_peerKnown)
        Log("Net: sent %ld, received %ld, dropped %ld | partner connected, not in gameplay yet, last packet %lu ms ago\n",
            g_netSent, g_netReceived, g_netDropped, ago);
    else
        Log("Net: sent %ld, received %ld, dropped %ld | nothing from the peer yet\n",
            g_netSent, g_netReceived, g_netDropped);
    LONG f0 = InterlockedExchange(&g_framesByNew[0], 0), f1 = InterlockedExchange(&g_framesByNew[1], 0);
    LONG f2 = InterlockedExchange(&g_framesByNew[2], 0), f3 = InterlockedExchange(&g_framesByNew[3], 0);
    LONG wait = InterlockedExchange(&g_longestWait, 0);
    LONG still = InterlockedExchange(&g_ghostStill, 0), skipped = InterlockedExchange(&g_ghostSkipped, 0);
    if (f0 + f1 + f2 + f3)
        Log("Smooth: frames with 0/1/2/3+ new partner states: %ld/%ld/%ld/%ld, longest wait %ld frame%s | "
            "ghost (smoothing %s, reserve %ld): stood still %ld, skipped %ld\n",
            f0, f1, f2, f3, wait, wait == 1 ? "" : "s", g_smoothing ? "on" : "OFF",
            g_reserveTarget, still, skipped);
    LONG packets = InterlockedExchange(&g_enemyPacketsSent, 0), sentEnemies = InterlockedExchange(&g_enemiesSent, 0);
    LONG mirrored = InterlockedExchange(&g_mirroredCount, 0), unmatched = InterlockedExchange(&g_unmatchedCount, 0);
    if (packets)
        Log("Enemies: sent the client %ld enemy states in %ld packets\n", sentEnemies, packets);
    if (mirrored || unmatched)
        Log("Enemies: copied the host's %ld times, %ld frozen without a match | host data %ld ms old\n",
            mirrored, unmatched, g_mirrorAge);
}

// Reads re3coop.ini (creates it with loopback defaults the first time),
// opens a non-blocking UDP socket on the local port and sets the peer address.
static void NetInit(HMODULE module) {
    InitializeCriticalSection(&g_netLock);
    char ini[MAX_PATH];
    GetModuleFileNameA(module, ini, MAX_PATH);
    char* dot = strrchr(ini, '.');
    if (dot) strcpy_s(dot, ini + MAX_PATH - dot, ".ini");
    if (GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = nullptr;
        fopen_s(&f, ini, "w");
        if (f) {
            fprintf(f,
                "; re3coop settings. Edit, then restart the game (or inject the DLL again).\n"
                "[loader]\n"
                "; 1 = dsound.dll in the game folder loads re3coop.dll when the game starts.\n"
                "; 0 = off: the game runs normally (the files can stay).\n"
                "enabled=1\n"
                "[net]\n"
                "; UDP port this PC listens on.\n"
                "port=%d\n"
                "; The other PC as IP:port. 127.0.0.1 with this PC's own port is the\n"
                "; loopback test: the ghost shows your own movement, %d units to the side.\n"
                "peer=127.0.0.1:%d\n"
                "; host = this PC's game is the shared world (its enemies are sent to the\n"
                "; other PC); client = the other PC is the host. Exactly one PC is host.\n"
                "role=client\n", kDefaultPort, kLoopbackOffsetX, kDefaultPort);
            fclose(f);
            Log("[net] Created %s with loopback settings.\n", ini);
        }
    }
    int localPort = static_cast<int>(GetPrivateProfileIntA("net", "port", kDefaultPort, ini));
    char role[16] = {};
    GetPrivateProfileStringA("net", "role", "client", role, sizeof(role), ini);
    g_isHost = _stricmp(role, "host") == 0;
    Log("[net] This PC is the %s (role=%s in re3coop.ini).\n", g_isHost ? "HOST: its world is the shared one"
                                                                      : "CLIENT: its enemies copy the host's", role);
    char peer[128] = {};
    GetPrivateProfileStringA("net", "peer", "127.0.0.1:27300", peer, sizeof(peer), ini);

    char* colon = strrchr(peer, ':');
    int peerPort = colon ? atoi(colon + 1) : 0;
    if (colon) *colon = '\0';
    g_peerAddr.sin_family = AF_INET;
    g_peerAddr.sin_port = htons(static_cast<u_short>(peerPort));
    if (!colon || peerPort <= 0 || peerPort > 65535 || localPort <= 0 || localPort > 65535 ||
        inet_pton(AF_INET, peer, &g_peerAddr.sin_addr) != 1) {
        Log("[net] Bad settings in %s (port=%d, peer=%s). Network off.\n", ini, localPort, peer);
        return;
    }

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { Log("[net] WSAStartup failed. Network off.\n"); return; }
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        Log("[net] socket() failed (%d). Network off.\n", WSAGetLastError());
        WSACleanup();
        return;
    }
    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY); // any network card, so the other PC can reach us
    local.sin_port = htons(static_cast<u_short>(localPort));
    if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
        Log("[net] Can't use UDP port %d (error %d; is the DLL already injected?). Network off.\n",
            localPort, WSAGetLastError());
        closesocket(s);
        WSACleanup();
        return;
    }
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking); // recvfrom returns at once when nothing arrived
    // Windows quirk: after sending to a port nobody listens on (the other PC
    // isn't running yet), the next recvfrom fails with WSAECONNRESET. Turn
    // that off; for UDP it means nothing.
    BOOL reportReset = FALSE;
    DWORD bytes = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &reportReset, sizeof(reportReset), nullptr, 0, &bytes, nullptr, nullptr);

    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    g_session = t.LowPart ^ (GetCurrentProcessId() << 16) ^ GetTickCount();
    g_sock = s;
    bool loopback = g_peerAddr.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && peerPort == localPort;
    Log("[net] UDP port %d open, sending to %s:%d, session %08X.%s\n", localPort, peer, peerPort,
        g_session, loopback ? " Loopback test: the ghost shows your own movement." : "");
}

// Called only once nothing can use the network any more (hook removed).
static void NetShutdown() {
    if (g_sock == INVALID_SOCKET) return;
    SOCKET s = g_sock;
    g_sock = INVALID_SOCKET;
    closesocket(s);
    WSACleanup();
    DeleteCriticalSection(&g_netLock);
}

static void FillHeader(PacketHeader& h, uint8_t kind, uint8_t flags) {
    h.magic   = kPacketMagic;
    h.version = kPacketVersion;
    h.kind    = kind;
    h.flags   = static_cast<uint8_t>(flags | (g_isHost ? kFlagFromHost : 0));
    h.session = g_session;
    h.seq     = static_cast<uint32_t>(InterlockedIncrement(&g_sendSeq));
}

static void SendPacket(const void* p, int size) {
    int r = sendto(g_sock, static_cast<const char*>(p), size, 0,
                   reinterpret_cast<const sockaddr*>(&g_peerAddr), sizeof(g_peerAddr));
    if (r == size) InterlockedIncrement(&g_netSent);
}

// Main thread, outside gameplay: heartbeat with our ready flag.
static void NetSendLobby(uint8_t flags) {
    LobbyPacket p = {};
    FillHeader(p.h, kKindLobby, flags);
    SendPacket(&p, sizeof(p));
}

// Game thread: one packet with local Jill's current state.
static void NetSendLocalState() {
    StatePacket p = {};
    FillHeader(p.h, kKindState, 0);
    __try {
        uintptr_t jb = addr::Player;
        p.stage = Read<int16_t>(addr::Stage);
        p.room  = Read<int16_t>(addr::Room);
        p.x = Read<int32_t>(jb + off::X);
        p.y = Read<int32_t>(jb + off::Y);
        p.z = Read<int32_t>(jb + off::Z);
        p.floor = Read<int16_t>(jb + off::Floor);
        p.weapon = Read<uint8_t>(jb + 0x46);
        for (int k = 0; k < 3; ++k) p.angles[k] = Read<int16_t>(jb + 0x6C + k * 2);
        p.frame = ++g_sendFrame;
        uintptr_t parts = Read<uint32_t>(jb + 0x108);
        unsigned  n     = Read<uint8_t>(jb + 0x08);
        if (!parts || n > 32) n = 0;
        if (n) for (int k = 0; k < 3; ++k) p.root[k] = Read<int32_t>(parts + 0x28 + k * 4);
        if (n > kNetParts) n = kNetParts;
        p.partCount = static_cast<uint8_t>(n);
        for (unsigned i = 0; i < n; ++i)
            memcpy(p.parts[i], reinterpret_cast<const void*>(parts + i * 0xBC + 0x14), kPartPoseSize);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return; // Jill's block unreadable this frame (shouldn't happen)
    }
    SendPacket(&p, sizeof(p));
}

// ---- Enemies, host -> client (shared world, step 1) -------------------------
// The host's game is the world. While the client is in the host's room, the
// host sends every enemy's state each frame; the client's enemies skip their
// own AI and copy it (MirrorEnemy, called from CharUpdateDispatch).

// Visits the room's enemies in list order, leaving out the ghost: fn(index, block).
template <typename F> static void ForEachEnemy(F fn) {
    uintptr_t end = Read<uint32_t>(addr::CharListEnd);
    uintptr_t first = addr::CharList + kFirstEnemySlot * 4;
    if (end < first || end > addr::CharList + kMaxSlots * 4) return;
    int index = 0;
    for (uintptr_t at = first; at < end && index < kMaxEnemies; at += 4) {
        uintptr_t block = Read<uint32_t>(at);
        if (!block || block == g_ghostBlock || block == addr::Placeholder) continue;
        fn(index++, block);
    }
}

// Game thread (host): send our room's enemies. ~250 bytes per zombie, so a
// room with 12 enemies is 3-4 packets per frame (~100 KB/s).
static void NetSendEnemies() {
    alignas(4) uint8_t buf[kMaxDatagram + 64];
    auto* head = reinterpret_cast<EnemyPacketHead*>(buf);
    size_t used = sizeof(EnemyPacketHead);
    int total = 0;
    ForEachEnemy([&](int, uintptr_t) { ++total; });
    auto startPacket = [&]() {
        memset(head, 0, sizeof(*head));
        head->stage = Read<int16_t>(addr::Stage);
        head->room  = Read<int16_t>(addr::Room);
        head->hostFrame = g_sendFrame; // set by NetSendLocalState just before
        head->total = static_cast<uint8_t>(total);
        used = sizeof(EnemyPacketHead);
    };
    auto flush = [&]() {
        FillHeader(head->h, kKindEnemies, 0);
        SendPacket(buf, static_cast<int>(used));
        InterlockedIncrement(&g_enemyPacketsSent);
    };
    startPacket();
    __try {
        ForEachEnemy([&](int index, uintptr_t block) {
            unsigned n = Read<uint8_t>(block + off::Parts);
            uintptr_t parts = Read<uint32_t>(block + 0x108);
            if (!parts || n > kMaxEnemyParts) n = 0;
            size_t size = sizeof(EnemyRecord) + n * kPartPoseSize;
            if (used + size > kMaxDatagram) { flush(); startPacket(); }
            auto* rec = reinterpret_cast<EnemyRecord*>(buf + used);
            rec->index = static_cast<uint8_t>(index);
            rec->type = Read<uint8_t>(block + off::Type);
            rec->partCount = static_cast<uint8_t>(n);
            rec->anim = Read<uint8_t>(block + off::Anim);
            rec->frame = Read<uint8_t>(block + off::Frame);
            for (int k = 0; k < 4; ++k) rec->state[k] = Read<uint8_t>(block + off::State + k);
            rec->unused = 0;
            rec->flags = Read<uint32_t>(block) & kPoseFlags;
            rec->partsShown = 0;
            for (unsigned i = 0; i < n; ++i)
                if (Read<uint32_t>(parts + i * 0xBC) & 1) rec->partsShown |= 1u << i;
            for (int k = 0; k < 2; ++k) rec->tilt[k] = Read<int16_t>(block + 0x1BC + k * 2);
            rec->scaleY = Read<int16_t>(block + 0xD0);
            for (int k = 0; k < 3; ++k) rec->root[k] = n ? Read<int32_t>(parts + 0x28 + k * 4) : 0;
            rec->hp = Read<int16_t>(block + off::Health);
            rec->floor = Read<int16_t>(block + off::Floor);
            for (int k = 0; k < 3; ++k) rec->angles[k] = Read<int16_t>(block + 0x6C + k * 2);
            rec->x = Read<int32_t>(block + off::X);
            rec->y = Read<int32_t>(block + off::Y);
            rec->z = Read<int32_t>(block + off::Z);
            for (unsigned i = 0; i < n; ++i)
                memcpy(buf + used + sizeof(EnemyRecord) + i * kPartPoseSize,
                       reinterpret_cast<const void*>(parts + i * 0xBC + 0x14), kPartPoseSize);
            used += size;
            ++head->records;
            InterlockedIncrement(&g_enemiesSent);
        });
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static bool logged = false;
        if (!logged) { logged = true; Log("[enemy] Exception while reading our enemies to send.\n"); }
        return;
    }
    if (head->records > 0 || total == 0) flush();
}

// With g_netLock held: one enemy packet from the host.
static void ReceiveEnemies(const uint8_t* data, int size) {
    if (g_isHost || !g_peerIsHost) return;
    auto* head = reinterpret_cast<const EnemyPacketHead*>(data);
    EnemyFrame& f = g_enemyFrames[head->hostFrame % kEnemyFrames];
    if (!f.used || f.frame != head->hostFrame) {
        f.used = true;
        f.frame = head->hostFrame;
        f.stage = head->stage;
        f.room = head->room;
        f.total = head->total < kMaxEnemies ? head->total : kMaxEnemies;
        for (auto& e : f.e) e.have = false;
    }
    size_t at = sizeof(EnemyPacketHead);
    for (int k = 0; k < head->records; ++k) {
        if (at + sizeof(EnemyRecord) > static_cast<size_t>(size)) break;
        EnemyRecord rec;
        memcpy(&rec, data + at, sizeof(rec));
        size_t partBytes = static_cast<size_t>(rec.partCount) * kPartPoseSize;
        if (rec.partCount > kMaxEnemyParts || at + sizeof(rec) + partBytes > static_cast<size_t>(size)) break;
        if (rec.index < kMaxEnemies) {
            EnemyMirror& e = f.e[rec.index];
            e.r = rec;
            memcpy(e.parts, data + at + sizeof(rec), partBytes);
            e.frame = head->hostFrame;
            e.have = true;
        }
        at += sizeof(rec) + partBytes;
    }
    g_enemyInTick = GetTickCount();
}

// Reads every packet waiting in the socket and keeps the newest state. Call
// with g_netLock held (game thread in gameplay, main thread otherwise).
static void NetReceive() {
    for (int i = 0; i < 256; ++i) { // the host sends a few enemy packets per frame
        union {
            StatePacket state;  // a lobby packet fills just the header
            uint8_t     raw[kRecvBufferSize];
        } buf;
        StatePacket& p = buf.state;
        sockaddr_in from = {};
        int fromLen = sizeof(from);
        int r = recvfrom(g_sock, reinterpret_cast<char*>(buf.raw), sizeof(buf.raw), 0,
                         reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (r == SOCKET_ERROR) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break; // nothing more right now
            if (e == WSAEMSGSIZE || e == WSAECONNRESET) { InterlockedIncrement(&g_netDropped); continue; }
            static bool logged = false;
            if (!logged) { logged = true; Log("[net] recvfrom error %d.\n", e); }
            break;
        }
        char ip[32] = "?";
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        if (r < static_cast<int>(sizeof(PacketHeader)) || p.h.magic != kPacketMagic) {
            InterlockedIncrement(&g_netDropped); // not ours
            continue;
        }
        if (p.h.version != kPacketVersion) {
            InterlockedIncrement(&g_netDropped);
            static bool logged = false;
            if (!logged) {
                logged = true;
                Log("[net] %s sends packet version %u, this build uses %u: the two PCs run different "
                    "re3coop builds. Update both (git pull + build, or copy the DLLs).\n",
                    ip, p.h.version, kPacketVersion);
            }
            continue;
        }
        bool isState = p.h.kind == kKindState && r == sizeof(StatePacket) && p.partCount <= kNetParts;
        bool isLobby = p.h.kind == kKindLobby && r == sizeof(LobbyPacket);
        bool isEnemies = p.h.kind == kKindEnemies && r >= static_cast<int>(sizeof(EnemyPacketHead));
        if (!isState && !isLobby && !isEnemies) { InterlockedIncrement(&g_netDropped); continue; }

        bool sameSender = g_peerKnown && p.h.session == g_peerSession;
        if (sameSender && static_cast<int32_t>(p.h.seq - g_peerSeq) <= 0) {
            InterlockedIncrement(&g_netDropped); // older than what we have: arrived late
            continue;
        }
        if (!sameSender) {
            // A new session: the other game started (or restarted) its DLL.
            // Its old state means nothing any more.
            Log("[net] Receiving from %s:%u, session %08X%s\n", ip, ntohs(from.sin_port), p.h.session,
                p.h.session == g_session ? " (our own packets: loopback test)" : "");
            g_peerSession = p.h.session;
            g_havePeer = false;
            g_queueCount = 0;
            for (auto& f : g_enemyFrames) f.used = false; // their frame numbers restart
            g_enemyRestart = true;
        }
        g_peerKnown = true;
        g_peerSeq = p.h.seq;
        g_peerSeenTick = GetTickCount();
        bool peerHost = (p.h.flags & kFlagFromHost) != 0 && p.h.session != g_session;
        if ((peerHost != g_peerIsHost || !sameSender) && p.h.session != g_session) {
            g_peerIsHost = peerHost;
            if (peerHost && g_isHost)
                Log("[net] Both PCs are set to role=host in re3coop.ini. Set one to client. No enemy sharing until then.\n");
            else if (!peerHost && !g_isHost && p.h.session != g_session)
                Log("[net] Neither PC is the host (role=host in re3coop.ini on one of them). No enemy sharing until then.\n");
            else if (peerHost)
                Log("[net] The partner is the host: enemies in their room copy theirs.\n");
            else
                Log("[net] The partner is the client: we send them our enemies.\n");
        }
        if (isEnemies) {
            ReceiveEnemies(buf.raw, r);
        } else if (isState) {
            g_peer = p;
            g_havePeer = true;
            ++g_statesSinceFrame;
            // Into the smoothing queue; when it's full, the oldest goes.
            g_stateQueue[(g_queueHead + g_queueCount) % kStateQueueLen] = p;
            if (g_queueCount < kStateQueueLen) ++g_queueCount;
            else g_queueHead = (g_queueHead + 1) % kStateQueueLen;
            g_peerStateTick = g_peerSeenTick;
            g_peerInGame = true;
        } else if (isLobby) {
            g_peerLobbyFlags = p.h.flags & ~kFlagFromHost;
            g_peerInGame = false;
        }
        InterlockedIncrement(&g_netReceived);
    }
}

// ---- The ghost's gun ---------------------------------------------------------
// How the game arms Jill (weapon loader 0x00447EA0): it loads the file for her
// weapon number (block +0x46), appends the file's parts to her body (21 parts
// -> 23 with a handgun), and puts the file's first mesh, a hand holding the
// gun, on part 4, her right hand. Then a per-weapon function from the table at
// 0x00529CF0 hangs part 22, the gun, off part 4 with a weapon-specific offset.
// The ghost is built from her body mesh alone: 21 parts and an empty hand.
// We copy her weapon parts onto it. Only her weapon's model is loaded, so the
// ghost holds it only while the partner has the same weapon equipped, and
// keeps a bare hand otherwise (a wrong gun would be more misleading).
constexpr unsigned kHandPart       = 4;
constexpr unsigned kMaxWeaponParts = 4; // the loader leaves room for 4 parts
static unsigned g_ghostBaseParts  = 0; // parts the clone built (21); game thread
static unsigned g_ghostSpareParts = 0; // part slots reserved after those
static int      g_gunLogged       = -1; // what the last [gun] line said; -1 at spawn

// Game thread, every frame, whatever the ghost's status: when we change
// weapons, the game loads the new model over the old one, so the ghost's
// copied mesh pointers must follow before its next draw. `quiet` skips the
// log line (used while the ghost is hidden).
static void SyncGhostWeapon(uintptr_t ghost, uint8_t partnerWeapon, bool quiet = false) {
    __try {
        uintptr_t jb = addr::Player;
        uintptr_t jp = Read<uint32_t>(jb + 0x108), gp = Read<uint32_t>(ghost + 0x108);
        unsigned  jc = Read<uint8_t>(jb + 0x08);
        unsigned  base = g_ghostBaseParts;
        if (!jp || !gp || base <= kHandPart || jc > 32) return;
        uintptr_t gMesh = Read<uint32_t>(ghost + 0x14);
        uint8_t   ours  = Read<uint8_t>(jb + 0x46);
        bool sameBody = Read<uint32_t>(jb + 0x14) == gMesh;
        bool gun = sameBody && partnerWeapon == ours && jc > base && jc - base <= g_ghostSpareParts;
        if (gun) {
            // Her weapon parts, with pointers into her parts or block moved
            // over to the ghost's (the gun's parent is part 4 and its link is
            // part 4's matrix, both inside her parts array).
            const uintptr_t jEnd = jp + jc * 0xBC, bEnd = jb + (addr::CharList - addr::Player);
            for (unsigned i = base; i < jc; ++i) {
                for (unsigned k = 0; k < 0xBC; k += 4) {
                    uint32_t v = Read<uint32_t>(jp + i * 0xBC + k);
                    if (v >= jp && v < jEnd)      v = static_cast<uint32_t>(v - jp + gp);
                    else if (v >= jb && v < bEnd) v = static_cast<uint32_t>(v - jb + ghost);
                    *reinterpret_cast<volatile uint32_t*>(gp + i * 0xBC + k) = v;
                }
            }
            *reinterpret_cast<volatile uint32_t*>(gp + kHandPart * 0xBC + 0x08) =
                Read<uint32_t>(jp + kHandPart * 0xBC + 0x08);
            *reinterpret_cast<volatile uint8_t*>(ghost + 0x08) = static_cast<uint8_t>(jc);
        } else {
            // Bare hand: entry 4 of the body's mesh table (0x18 bytes each),
            // which is what the clone put on part 4.
            *reinterpret_cast<volatile uint32_t*>(gp + kHandPart * 0xBC + 0x08) =
                static_cast<uint32_t>(gMesh + kHandPart * 0x18);
            *reinterpret_cast<volatile uint8_t*>(ghost + 0x08) = static_cast<uint8_t>(base);
        }
        int shown = gun ? 1000 + ours : partnerWeapon;
        if (!quiet && shown != g_gunLogged) {
            g_gunLogged = shown;
            if (gun)
                Log("[gun] Ghost holds weapon %u (%u parts, like Jill).\n", ours, jc);
            else if (!sameBody)
                Log("[gun] Ghost has a bare hand: its body model isn't Jill's current one.\n");
            else if (partnerWeapon != ours)
                Log("[gun] Ghost has a bare hand: partner's weapon is %u, yours is %u, and only "
                    "yours is loaded.\n", partnerWeapon, ours);
            else
                Log("[gun] Ghost has a bare hand: Jill has %u parts, the ghost has room for %u.\n",
                    jc, base + g_ghostSpareParts);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static bool logged = false;
        if (!logged) { logged = true; Log("[gun] Exception while copying the weapon parts.\n"); }
    }
}

// Sets or clears the hidden bit. Game thread only: the game also rewrites
// these flags, but never while our update is running.
static void SetGhostHidden(uintptr_t ghost, bool hidden) {
    __try {
        volatile uint32_t* flags = reinterpret_cast<volatile uint32_t*>(ghost);
        uint32_t f = *flags;
        uint32_t want = hidden ? (f | kFlagHidden) : (f & ~kFlagHidden);
        if (want != f) *flags = want;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// The partner state shown this frame, for the ghost and (on the client) the
// host's enemies. Game thread.
static StatePacket g_shown = {};
static bool        g_haveShown = false;

// Game thread, with g_netLock held, once per gameplay frame after NetReceive:
// takes the state to show this frame out of the smoothing queue.
static void PlayNextPeerState(DWORD now) {
    static int   stillRun = 0;         // frames in a row with nothing to show
    static DWORD lastPlay = 0;
    bool resumed = now - lastPlay > 500; // our game was paused (door, menu)
    lastPlay = now;

    // Smoothing on: play one state per frame and keep the rest in reserve,
    // up to the target + 1 (room for one early packet). More than that means
    // a backlog after our own pause, or the other PC running slightly faster:
    // skip ahead. A reserve above the target for 2 s is trimmed by skipping
    // one state, so the ghost stays only as far behind as the network needs
    // (this is also how it catches up after the target drops). Off: jump to
    // the newest.
    static int deepFrames = 0;
    int q = g_queueCount;
    int take = q;
    if (g_smoothing && q > 0) {
        int target = g_reserveTarget;
        int keep = target + 1;
        take = q > keep + 1 ? q - keep : 1;
        if (q - take > target) { if (++deepFrames >= 60) { ++take; deepFrames = 0; } }
        else deepFrames = 0;
    }
    if (take > 0) {
        g_shown = g_stateQueue[(g_queueHead + take - 1) % kStateQueueLen];
        g_haveShown = true;
        g_queueHead = (g_queueHead + take) % kStateQueueLen;
        g_queueCount -= take;
    }
    if (!g_havePeer) g_haveShown = false; // new session: the old state means nothing

    // Count what the ghost did. A wait of 15+ frames is the partner pausing.
    if (resumed) stillRun = 0;
    else if (take == 0) { if (g_haveShown) ++stillRun; }
    else {
        if (stillRun > 0 && stillRun < 15) InterlockedExchangeAdd(&g_ghostStill, stillRun);
        stillRun = 0;
        if (take > 1) InterlockedExchangeAdd(&g_ghostSkipped, take - 1);
    }
}

// Ghost update with the network on:
// - peer in our room, state packets arriving: visible, shows the newest state;
// - no state for 2 s while the peer was in our room (a door animation or a
//   menu on the other PC, where its frame hook doesn't run): visible, frozen;
// - hidden when: nothing received yet; the peer is in another room; no
//   packets at all for 10 s (other game closed); or only heartbeats and no
//   gameplay for 60 s (they're at the title screen or paused for long).
// The hidden bit is set every frame, not only on a status change, because a
// respawned ghost starts hidden (see DoSpawnOnGameThread).
static void ApplyPeerState(uintptr_t ghost) {
    // PlayNextPeerState picked this frame's state already; the ticks come
    // under the lock, our main thread may be receiving right now.
    const StatePacket& peer = g_shown;
    DWORD now = GetTickCount();
    EnterCriticalSection(&g_netLock);
    bool  have      = g_havePeer;
    bool  haveShown = g_haveShown;
    DWORD seenTick  = g_peerSeenTick;
    DWORD stateTick = g_peerStateTick;
    LeaveCriticalSection(&g_netLock);

    enum { kShowing, kNoData, kGone, kOtherRoom, kIdle, kStale };
    static int lastStatus = -1;
    int status = kShowing;
    if (!have || !haveShown) status = kNoData;
    else if (now - seenTick > kPeerGoneMs) status = kGone;
    else if (peer.stage != Read<int16_t>(addr::Stage) || peer.room != Read<int16_t>(addr::Room))
        status = kOtherRoom;
    else if (now - stateTick > kPeerIdleMs) status = kIdle;
    else if (now - stateTick > kPeerStaleMs) status = kStale;
    if (status != lastStatus) {
        lastStatus = status;
        switch (status) {
        case kShowing:   Log("[net] Ghost shows the peer.\n"); break;
        case kNoData:    Log("[net] Ghost hidden: no gameplay data from the peer yet.\n"); break;
        case kGone:      Log("[net] Ghost hidden: no packets for %lu s (other game closed?).\n", kPeerGoneMs / 1000); break;
        case kOtherRoom: Log("[net] Ghost hidden: the peer is in R%X%02X.\n", peer.stage + 1, peer.room); break;
        case kIdle:      Log("[net] Ghost hidden: the peer has been out of gameplay for %lu s (title screen or paused).\n", kPeerIdleMs / 1000); break;
        case kStale:     Log("[net] Ghost frozen: the peer is in a door, menu or pause.\n"); break;
        }
    }
    bool visible = status == kShowing || status == kStale;
    SetGhostHidden(ghost, !visible);
    SyncGhostWeapon(ghost, peer.weapon, !visible); // may change the part count
    if (status != kShowing) return;

    __try {
        int32_t dx = (peer.h.session == g_session) ? kLoopbackOffsetX : 0;
        *reinterpret_cast<volatile int32_t*>(ghost + off::X) = peer.x + dx;
        *reinterpret_cast<volatile int32_t*>(ghost + off::Y) = peer.y;
        *reinterpret_cast<volatile int32_t*>(ghost + off::Z) = peer.z;
        *reinterpret_cast<volatile int16_t*>(ghost + off::Floor) = peer.floor;
        for (int k = 0; k < 3; ++k)
            *reinterpret_cast<volatile int16_t*>(ghost + 0x6C + k * 2) = peer.angles[k];
        uintptr_t gp = Read<uint32_t>(ghost + 0x108);
        unsigned  gc = Read<uint8_t>(ghost + 0x08);
        if (!gp || gc > 32) return;
        unsigned n = peer.partCount < gc ? peer.partCount : gc;
        if (n) for (int k = 0; k < 3; ++k)
            *reinterpret_cast<volatile int32_t*>(gp + 0x28 + k * 4) = peer.root[k];
        for (unsigned i = 0; i < n; ++i)
            memcpy(reinterpret_cast<void*>(gp + i * 0xBC + 0x14), peer.parts[i], kPartPoseSize);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static bool logged = false;
        if (!logged) { logged = true; Log("[net] Exception while applying the peer's state.\n"); }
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
    if (NetReady()) { ApplyPeerState(block); return; }

    // Network off: follow local Jill, 1500 units to her side (milestone 3 test).
    auto pos = [](uintptr_t b, uintptr_t o) {
        return reinterpret_cast<volatile int32_t*>(b + o);
    };
    *pos(block, off::X) = *pos(addr::Player, off::X) + 1500;
    *pos(block, off::Y) = *pos(addr::Player, off::Y);
    *pos(block, off::Z) = *pos(addr::Player, off::Z);
    // Jill's update keeps her floor height current; nothing does it for the
    // ghost, so without this its shadow stays at the height where it spawned.
    *reinterpret_cast<volatile int16_t*>(block + off::Floor) = Read<int16_t>(addr::Player + off::Floor);
    SyncGhostWeapon(block, Read<uint8_t>(addr::Player + 0x46)); // Jill's own weapon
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
    // With the network on, start hidden: ApplyPeerState shows the ghost on
    // its first update if the peer is in this room. Without this it would
    // flash at Jill's spot for a frame after every room change.
    if (NetReady()) *reinterpret_cast<uint32_t*>(source) |= kFlagHidden;
    else            *reinterpret_cast<uint32_t*>(source) &= ~kFlagHidden;
    // +0x47 bit 6: Jill's aim and weapon hit checks (0x00452930 and others
    // test +0x47 & 0xC0) skip characters with it set. Enemies set it on
    // themselves while they can't be hit. The update loop only checks bit 7.
    source[0x47] = static_cast<uint8_t>((source[0x47] & 0x7F) | 0x40);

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

        // Room for weapon parts (SyncGhostWeapon). The room heap is a plain
        // bump allocator and the clone just put our parts at its end, so we
        // take the next few part slots the same way. Unused slots stay zero;
        // the game only looks at the first +0x08 parts.
        unsigned base = Read<uint8_t>(block + 0x08);
        uintptr_t heap = Read<uint32_t>(addr::RoomHeap);
        g_ghostBaseParts = base;
        g_ghostSpareParts = 0;
        g_gunLogged = -1;
        if (heap == parts + base * 0xBC) {
            memset(reinterpret_cast<void*>(heap), 0, kMaxWeaponParts * 0xBC);
            w32(addr::RoomHeap, static_cast<uint32_t>(heap + kMaxWeaponParts * 0xBC));
            g_ghostSpareParts = kMaxWeaponParts;
        } else {
            Log("[gun] The room heap (0x%08X) isn't right after the ghost's parts (0x%08X); "
                "no room for a gun.\n", static_cast<unsigned>(heap),
                static_cast<unsigned>(parts + base * 0xBC));
        }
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

// Gameplay frames since the hook last resumed after a pause. Doors, menus and
// loading screens all stop the hook, so this tells us how long the current
// room has been running. Game thread only.
static DWORD g_lastHookTick = 0;
static int   g_runFrames = 0;
// With the network on, the ghost spawns by itself the first time the
// partner's state says they're in our room (once per DLL load; F10 is still
// the manual way).
static bool  g_autoSpawnDone = false;

// Game thread, with g_netLock held, once per gameplay frame after NetReceive.
// Counts arrivals for the Smooth: line and sets the smoothing reserve target.
static int g_emptyRun = 0;   // frames in a row without a new state
static int g_calmFrames = 0; // frames since a wait as long as the target
static void CountNewStates() {
    int n = g_statesSinceFrame;
    g_statesSinceFrame = 0;
    // First frame after a pause: whatever piled up meanwhile isn't jitter.
    if (g_runFrames <= 1) { g_emptyRun = 0; return; }
    if (++g_calmFrames >= 150) {   // 5 s without needing the whole reserve
        if (g_reserveTarget > 1) InterlockedDecrement(&g_reserveTarget);
        g_calmFrames = 90;         // the next step down comes 2 s later
    }
    if (n == 0) { ++g_emptyRun; return; }
    int wait = g_emptyRun;
    g_emptyRun = 0;
    // A wait of half a second or more is the partner pausing, not the network.
    if (wait > 0 && wait < 15) {
        InterlockedExchangeAdd(&g_framesByNew[0], wait);
        if (wait > g_longestWait) InterlockedExchange(&g_longestWait, wait);
        if (wait >= g_reserveTarget) {
            g_calmFrames = 0;
            if (wait > g_reserveTarget)
                InterlockedExchange(&g_reserveTarget, wait < kMaxReserve ? wait : kMaxReserve);
        }
    }
    InterlockedIncrement(&g_framesByNew[n < 3 ? n : 3]);
}

static bool GhostUpdateSlotFree() {
    auto table = reinterpret_cast<volatile uintptr_t*>(addr::TypeUpdateTable);
    return !table[0] || table[0] == reinterpret_cast<uintptr_t>(&GhostUpdate);
}

// ---- Client: our enemies copy the host's ----------------------------------
// Game thread only. Once the host's enemy data for our room arrives, every
// enemy in the room skips its own AI for as long as we stay in the room:
// each frame it copies the host's position, angles, health, state,
// animation and part rotations (like the ghost copies the partner's Jill).
// It never goes back to its own AI in that room, not even when the host's
// data stops (host paused or gone): its AI would resume from the host's
// state, which its own setup never prepared. A new room starts fresh.
static EnemyMirror g_enemyMirror[kMaxEnemies]; // each enemy as shown this frame
static int      g_mirrorTotal = 0;             // enemies the host has in this room
static uint32_t g_mirrorTotalFrame = 0;        // host frame that count is from
static bool    g_mirrorOn = false;             // mirroring in the current room
static int16_t g_mirrorStage = -1, g_mirrorRoom = -1;
// What we last wrote into each enemy. If its health or state differs next
// frame, our own game changed it in between: that's the client hitting it.
struct EnemyWritten { bool valid; int16_t hp; uint8_t state[4]; };
static EnemyWritten g_written[kMaxEnemies];
static bool g_mismatchLogged[kMaxEnemies];

// With g_netLock held, once per gameplay frame after NetReceive.
static void UpdateEnemyMirror(DWORD now) {
    int16_t st = Read<int16_t>(addr::Stage), rm = Read<int16_t>(addr::Room);
    if (st != g_mirrorStage || rm != g_mirrorRoom) {
        g_mirrorOn = false;
        g_mirrorStage = st;
        g_mirrorRoom = rm;
        g_mirrorTotal = 0;
        g_mirrorTotalFrame = 0;
        for (auto& e : g_enemyMirror) e.have = false;
        memset(g_written, 0, sizeof(g_written));
        memset(g_mismatchLogged, 0, sizeof(g_mismatchLogged));
    }
    if (g_enemyRestart) {
        // The host's game restarted and counts its frames from 1 again.
        g_enemyRestart = false;
        g_mirrorTotalFrame = 0;
        for (auto& e : g_enemyMirror) e.have = false;
    }
    if (g_isHost || !g_peerIsHost || !g_haveShown) return;
    // Everything up to the host frame the ghost shows now, oldest first. An
    // enemy whose packet got lost keeps its last data.
    bool any = false;
    for (uint32_t k = kEnemyFrames; k-- > 0;) {
        uint32_t frame = g_shown.frame - k;
        const EnemyFrame& f = g_enemyFrames[frame % kEnemyFrames];
        if (!f.used || f.frame != frame || f.stage != st || f.room != rm) continue;
        any = true;
        if (g_mirrorTotalFrame == 0 || static_cast<int32_t>(frame - g_mirrorTotalFrame) > 0) {
            g_mirrorTotal = f.total;
            g_mirrorTotalFrame = frame;
        }
        for (int i = 0; i < kMaxEnemies; ++i) {
            EnemyMirror& m = g_enemyMirror[i];
            if (f.e[i].have && (!m.have || static_cast<int32_t>(frame - m.frame) > 0)) m = f.e[i];
        }
    }
    if (!any) return;
    InterlockedExchange(&g_mirrorAge, static_cast<LONG>(now - g_enemyInTick));
    if (!g_mirrorOn && now - g_enemyInTick < 500) {
        g_mirrorOn = true;
        Log("[enemy] The host's enemies for R%X%02X arrived: ours stop their own AI and copy the host's "
            "until we leave this room (host has %d).\n", st + 1, rm, g_mirrorTotal);
    }
}

// Called from CharUpdateDispatch for an enemy (not the ghost or slot 1).
// Returns true when it took the place of the enemy's own update.
static bool MirrorEnemy(uintptr_t block) {
    if (!g_mirrorOn) return false;
    // Let a new enemy run its own setup (main state 0) first, so its fields
    // are prepared like any enemy's.
    if (Read<uint8_t>(block + off::State) == 0) return false;
    int idx = -1;
    ForEachEnemy([&](int i, uintptr_t b) { if (b == block) idx = i; });
    if (idx < 0) return false;
    uint8_t type = Read<uint8_t>(block + off::Type);
    const EnemyMirror& e = g_enemyMirror[idx];
    if (idx >= g_mirrorTotal || !e.have) {
        // The host has no enemy here: ours just stands still.
        if (!g_mismatchLogged[idx]) {
            g_mismatchLogged[idx] = true;
            Log("[enemy] Our enemy #%d (type 0x%02X) has no match on the host (it has %d): frozen.\n",
                idx, type, g_mirrorTotal);
        }
        InterlockedIncrement(&g_unmatchedCount);
        return true;
    }
    if (e.r.type != type) {
        if (!g_mismatchLogged[idx]) {
            g_mismatchLogged[idx] = true;
            Log("[enemy] Enemy #%d is type 0x%02X here but 0x%02X on the host: the rooms spawned different "
                "enemies. Ours is frozen.\n", idx, type, e.r.type);
        }
        InterlockedIncrement(&g_unmatchedCount);
        return true;
    }
    __try {
        EnemyWritten& w = g_written[idx];
        int16_t hp = Read<int16_t>(block + off::Health);
        uint8_t st[4];
        for (int k = 0; k < 4; ++k) st[k] = Read<uint8_t>(block + off::State + k);
        if (w.valid && (hp != w.hp || memcmp(st, w.state, 4) != 0))
            Log("[hit] Our game changed enemy #%d (type 0x%02X) since our last copy: HP %d -> %d, state "
                "%02X.%02X.%02X.%02X -> %02X.%02X.%02X.%02X\n", idx, type, w.hp, hp,
                w.state[0], w.state[1], w.state[2], w.state[3], st[0], st[1], st[2], st[3]);

        auto w32 = [&](uintptr_t o, int32_t v) { *reinterpret_cast<volatile int32_t*>(block + o) = v; };
        auto w16 = [&](uintptr_t o, int16_t v) { *reinterpret_cast<volatile int16_t*>(block + o) = v; };
        auto w8  = [&](uintptr_t o, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(block + o) = v; };
        w32(off::X, e.r.x); w32(off::Y, e.r.y); w32(off::Z, e.r.z);
        w16(off::Floor, e.r.floor);
        for (int k = 0; k < 3; ++k) w16(0x6C + k * 2, e.r.angles[k]);
        w16(off::Health, e.r.hp);
        if (e.r.state[0] != 0)
            for (int k = 0; k < 4; ++k) w8(off::State + k, e.r.state[k]);
        w8(off::Anim, e.r.anim);
        w8(off::Frame, e.r.frame);
        // Pose flags: hidden, tilt (lying on a slope), vertical scale.
        uint32_t flags = Read<uint32_t>(block);
        uint32_t want = (flags & ~kPoseFlags) | (e.r.flags & kPoseFlags);
        if (want != flags) w32(0, static_cast<int32_t>(want));
        for (int k = 0; k < 2; ++k) w16(0x1BC + k * 2, e.r.tilt[k]);
        w16(0xD0, e.r.scaleY);
        uintptr_t parts = Read<uint32_t>(block + 0x108);
        unsigned n = Read<uint8_t>(block + off::Parts);
        if (parts && n <= kMaxEnemyParts) {
            if (e.r.partCount < n) n = e.r.partCount;
            if (n) for (int k = 0; k < 3; ++k)
                *reinterpret_cast<volatile int32_t*>(parts + 0x28 + k * 4) = e.r.root[k];
            for (unsigned i = 0; i < n; ++i) {
                uintptr_t part = parts + i * 0xBC;
                memcpy(reinterpret_cast<void*>(part + 0x14), e.parts[i], kPartPoseSize);
                uint32_t pf = Read<uint32_t>(part);
                uint32_t pw = (pf & ~1u) | ((e.r.partsShown >> i) & 1u);
                if (pw != pf) *reinterpret_cast<volatile uint32_t*>(part) = pw;
            }
        }
        w.valid = true;
        w.hp = Read<int16_t>(block + off::Health);
        for (int k = 0; k < 4; ++k) w.state[k] = Read<uint8_t>(block + off::State + k);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static bool logged = false;
        if (!logged) { logged = true; Log("[enemy] Exception while copying the host's enemy.\n"); }
    }
    InterlockedIncrement(&g_mirroredCount);
    return true;
}

static void __cdecl FrameHook() {
    reinterpret_cast<void(__cdecl*)()>(addr::FrameHookTarget)();
    if (InterlockedIncrement(&g_hookFrames) == 1)
        Log("[hook] Frame hook running on game thread %lu\n", GetCurrentThreadId());
    DWORD now = GetTickCount();
    if (now - g_lastHookTick > 500) g_runFrames = 0; // the hook was paused
    g_lastHookTick = now;
    ++g_runFrames;

    bool peerHere = false;
    if (NetReady()) {
        EnterCriticalSection(&g_netLock);
        NetReceive();
        NetSendLocalState();
        CountNewStates();
        PlayNextPeerState(now);
        peerHere = g_havePeer && now - g_peerStateTick < kPeerStaleMs &&
                   g_peer.stage == Read<int16_t>(addr::Stage) && g_peer.room == Read<int16_t>(addr::Room);
        // Host: the client is in our room, so send it our enemies.
        if (g_isHost && !g_peerIsHost && peerHere && g_peer.h.session != g_session) NetSendEnemies();
        UpdateEnemyMirror(now);
        LeaveCriticalSection(&g_netLock);
    }

    // Auto-spawn: the partner is in our room and the room has run for ~1 s.
    if (!g_autoSpawnDone && peerHere && !g_ghostWanted && !g_spawnPending &&
        g_runFrames >= kRespawnDelayFrames) {
        g_autoSpawnDone = true;
        if (!GhostUpdateSlotFree()) {
            Log("[spawn] Partner is here, but type 0x00 already has an update function. Not spawning.\n");
        } else if (DoSpawnOnGameThread(true)) {
            InterlockedExchange(&g_ghostWanted, 1);
            Log("[spawn] Your partner is in this room: ghost spawned automatically. It comes along into "
                "every room you enter and shows only while they're in yours.\n");
        }
        return;
    }

    if (g_spawnPending && InterlockedExchange(&g_spawnPending, 0)) {
        if (DoSpawnOnGameThread(true)) {
            InterlockedExchange(&g_ghostWanted, 1);
            Log(NetReady() ? "[spawn] The ghost comes along into every room you enter and shows only while the peer is in yours.\n"
                           : "[spawn] The ghost now follows you into every room.\n");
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

// ---- Character update dispatcher -------------------------------------------
// The game updates every list character (slots 1+) with
// 'call [0x00A5E508 + type*4](block)' at 0x0042B978. We swap that 7-byte
// instruction for 'call CharUpdateDispatch' + 2 nops, so every enemy update
// goes through us first. Today it only does what the game did, unless F5 has
// frozen the enemies; later the client's mirrored enemies will run their
// own update here instead of the AI.
static volatile LONG g_freezeEnemies = 0;   // F5
static volatile LONG g_frozenThisFrame = 0; // for the log
static void __cdecl CharUpdateDispatch(uintptr_t block) {
    bool enemy = block != g_ghostBlock && block != Read<uint32_t>(addr::CharList + 4);
    if (enemy && g_freezeEnemies) {
        // Skip the whole update (AI, animation, timers, sounds): the enemy
        // keeps its last pose, like a mirrored enemy with no host data yet.
        InterlockedIncrement(&g_frozenThisFrame);
        return;
    }
    // Client in the host's room: copy the host's enemy instead of thinking.
    if (enemy && MirrorEnemy(block)) return;
    uint8_t type = Read<uint8_t>(block + off::Type);
    uintptr_t fn = Read<uint32_t>(addr::TypeUpdateTable + type * 4);
    if (fn) reinterpret_cast<void(__cdecl*)(uintptr_t)>(fn)(block);
}

static const uint8_t kCharUpdateOrig[7] = { 0xFF, 0x94, 0x96, 0xA8, 0x3D, 0x00, 0x00 };
static bool g_dispatchInstalled = false;

// Swaps the code at an 8-byte aligned site from `from` to `to` (len <= 8
// bytes; the rest of the 8-byte block is kept) with one locked
// compare-exchange, so the game thread never runs a half-written instruction.
static bool SwapCode8(uintptr_t site, const uint8_t* from, const uint8_t* to, size_t len) {
    if ((site & 7) || len > 8) return false;
    auto p = reinterpret_cast<volatile LONG64*>(site);
    LONG64 oldValue = *p;
    uint8_t bytes[8];
    memcpy(bytes, &oldValue, 8);
    if (memcmp(bytes, from, len) != 0) return false;
    memcpy(bytes, to, len);
    LONG64 newValue;
    memcpy(&newValue, bytes, 8);
    DWORD protect = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(site), 8, PAGE_EXECUTE_READWRITE, &protect)) return false;
    LONG64 seen = InterlockedCompareExchange64(p, newValue, oldValue);
    VirtualProtect(reinterpret_cast<void*>(site), 8, protect, &protect);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site), 8);
    return seen == oldValue;
}

static void DispatchCallBytes(uint8_t out[7]) {
    out[0] = 0xE8;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&CharUpdateDispatch) - (addr::CharUpdateCall + 5));
    memcpy(out + 1, &rel, 4);
    out[5] = out[6] = 0x90;
}

static void RequestSpawn() {
    if (!g_hookInstalled) { Log("[spawn] The frame hook isn't installed (see the start of the log).\n"); return; }
    if (g_ghostWanted) { Log("[spawn] The ghost is already on. It re-spawns by itself in each new room.\n"); return; }
    if (g_spawnPending) { Log("[spawn] Spawn already pending, waiting for the game.\n"); return; }

    if (!GhostUpdateSlotFree()) {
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

// One copy per game. With the dsound.dll loader, re3coop.dll already runs
// from the game folder; a Cheat Engine inject of build\re3coop.dll would load
// a second copy (a different path counts as a different DLL), whose hook and
// UDP port would clash with the first. The mutex name includes the process id,
// so it only covers this game.
static HANDLE g_instanceMutex = nullptr;

static bool ClaimInstance() {
    char name[64];
    sprintf_s(name, "Local\\re3coop_%lu", GetCurrentProcessId());
    g_instanceMutex = CreateMutexA(nullptr, FALSE, name);
    if (g_instanceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_instanceMutex);
        g_instanceMutex = nullptr;
        return false;
    }
    return true;
}

// True if the game-folder dsound.dll stand-in loaded us: then that
// dsound.dll sits in the same folder as this DLL.
static bool LoadedByDsoundLoader(HMODULE self) {
    char me[MAX_PATH], ds[MAX_PATH];
    HMODULE d = GetModuleHandleA("dsound.dll");
    if (!d || !GetModuleFileNameA(self, me, MAX_PATH) || !GetModuleFileNameA(d, ds, MAX_PATH))
        return false;
    char* a = strrchr(me, '\\');
    char* b = strrchr(ds, '\\');
    if (!a || !b) return false;
    *a = '\0';
    *b = '\0';
    return _stricmp(me, ds) == 0;
}

// ---- Lobby (main thread) ---------------------------------------------------
// Outside gameplay the frame hook doesn't run, so the main thread does the
// networking: every 50 ms it reads packets and sends a lobby packet (a
// heartbeat with our flags). F9 = ready. When both PCs are ready, both count
// down 3-2-1-GO with beeps, and on GO both players press New Game (or load
// the same save). Each PC starts its countdown when it sees both flags, so
// the two are apart by about one packet trip plus one 50 ms tick.
constexpr uint8_t kLobbyGoing = 0x02;   // lobby flag: our countdown runs, or GO was < 3 s ago
static bool  g_ready = false;
static DWORD g_countdownStart = 0;      // GetTickCount when it started; 0 = none
static int   g_countdownShown = -1;
static DWORD g_goTick = 0;              // GetTickCount of our last GO; 0 = none

static void SetTitle(const char* text) {
    static char last[128] = "";
    if (strcmp(last, text) == 0) return;
    strcpy_s(last, text);
    char full[192];
    sprintf_s(full, "RE3 Co-op - %s (END to unload)", text);
    SetConsoleTitleA(full);
}

static void LobbyTick(bool inGameplay, bool f9Pressed) {
    if (!NetReady()) return;
    DWORD now = GetTickCount();

    if (f9Pressed) {
        if (inGameplay) {
            Log("[lobby] F9 is for the title screen: ready-up before New Game.\n");
        } else {
            g_ready = !g_ready;
            if (!g_ready && g_countdownStart) { g_countdownStart = 0; Log("[lobby] Countdown cancelled.\n"); }
            Log(g_ready ? "[lobby] You're READY. Waiting for your partner (F9 again = not ready).\n"
                        : "[lobby] Not ready.\n");
        }
    }
    if (inGameplay) { g_ready = false; g_countdownStart = 0; }

    bool going = g_countdownStart != 0 || (g_goTick && now - g_goTick < 3000);
    // Network only while the game thread isn't doing it. TryEnter: if the
    // game thread just resumed and holds the lock, skip this tick.
    if (!inGameplay && TryEnterCriticalSection(&g_netLock)) {
        NetReceive();
        NetSendLobby(static_cast<uint8_t>((g_ready ? kLobbyReady : 0) | (going ? kLobbyGoing : 0)));
        LeaveCriticalSection(&g_netLock);
    }

    bool connected = g_peerKnown && now - g_peerSeenTick < kPartnerLostMs;
    bool peerLobby = connected && !g_peerInGame;
    bool peerReady = peerLobby && (g_peerLobbyFlags & kLobbyReady);
    bool peerGoing = peerLobby && (g_peerLobbyFlags & kLobbyGoing);

    static bool wasConnected = false, wasPeerReady = false;
    if (connected != wasConnected) {
        wasConnected = connected;
        if (connected) Log("[lobby] Partner connected.%s\n", inGameplay ? "" : " Press F9 when you're both ready.");
        else           Log("[lobby] Partner lost: nothing received for %lu s.\n", kPartnerLostMs / 1000);
    }
    if (peerReady != wasPeerReady && !inGameplay) {
        wasPeerReady = peerReady;
        // Dropping ready at GO isn't news: their "going" flag is still set.
        if (peerReady)       Log("[lobby] Partner is READY.\n");
        else if (!peerGoing) Log("[lobby] Partner is not ready.\n");
    }

    if (!inGameplay && g_ready && peerReady && !g_countdownStart) {
        g_countdownStart = now ? now : 1;
        g_countdownShown = -1;
        Log("[lobby] Both ready! New Game on GO.\n");
    }
    // The partner may reach GO a moment before us and drop its ready flag;
    // its "going" flag keeps our countdown alive through that.
    if (g_countdownStart && !peerReady && !peerGoing) {
        g_countdownStart = 0;
        Log("[lobby] Countdown cancelled: your partner isn't ready any more (or disconnected).\n");
    }
    if (g_countdownStart) {
        int step = static_cast<int>((now - g_countdownStart) / 1000); // 0,1,2 = 3,2,1; 3 = GO
        if (step != g_countdownShown) {
            g_countdownShown = step;
            if (step < 3) {
                Log("[lobby] %d...\n", 3 - step);
                Beep(880, 120);
            } else {
                Log("[lobby] GO! Press New Game now (or Load Game and pick the same save).\n");
                g_ready = false;
                g_countdownStart = 0;
                g_goTick = now ? now : 1;
                Beep(1320, 400);
            }
        }
    }

    // The console title shows the lobby state, also in the taskbar.
    char title[64];
    if (inGameplay)                               strcpy_s(title, g_ghostWanted ? "in game, ghost on" : "in game");
    else if (g_countdownStart)                    sprintf_s(title, "%d...", 3 - (g_countdownShown < 0 ? 0 : g_countdownShown));
    else if (g_goTick && now - g_goTick < 10000)  strcpy_s(title, "GO! Press New Game");
    else if (!connected)                          strcpy_s(title, "waiting for partner");
    else if (g_ready)                             strcpy_s(title, "READY, waiting for partner's F9");
    else if (peerReady)                           strcpy_s(title, "partner is READY: press F9");
    else                                          strcpy_s(title, "partner connected: F9 = ready");
    SetTitle(title);
}

static DWORD WINAPI MainThread(LPVOID module) {
    if (!ClaimInstance()) {
        // Nothing is set up yet (no console, log or hook), so leave quietly.
        MessageBoxA(nullptr,
            "re3coop is already running in this game (dsound.dll loaded it at startup).\n"
            "No need to inject it; this copy unloads again.",
            "re3coop", MB_OK | MB_ICONINFORMATION);
        FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
    }
    OpenLog(static_cast<HMODULE>(module));
    g_vehHandle = AddVectoredExceptionHandler(1, CrashReporter);
    AllocConsole();
    FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    // A click into a console with QuickEdit on ("select text") makes every
    // write to it wait until you press a key. The game thread writes to it
    // too, and the main thread can hold the network lock while it writes, so
    // one stray click could freeze the game. Turn QuickEdit off; everything
    // is in re3coop.log anyway.
    HANDLE conIn = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
    if (conIn != INVALID_HANDLE_VALUE) {
        DWORD mode = 0;
        if (GetConsoleMode(conIn, &mode))
            SetConsoleMode(conIn, (mode & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);
        CloseHandle(conIn);
    }
    SetConsoleTitleA("RE3 Co-op - state reader (END to unload)");
    Log("re3coop loaded. Printing game state every second. Press END to unload.\n");
    Log("Do NOT close this window with the X - that closes the game too.\n");
    Log(LoadedByDsoundLoader(static_cast<HMODULE>(module))
            ? "Loaded by dsound.dll at game start.\n"
            : "Injected (not loaded by the dsound.dll loader).\n");
    NetInit(static_cast<HMODULE>(module)); // before the hook, which uses the socket
    g_hookInstalled = RetargetCall(addr::FrameHookSite, addr::FrameHookTarget,
                                   reinterpret_cast<uintptr_t>(&FrameHook));
    Log(g_hookInstalled ? "[hook] Game-thread hook installed at 0x%08X.\n"
                        : "[hook] Could not install the game-thread hook at 0x%08X. F10 won't work.\n",
        static_cast<unsigned>(addr::FrameHookSite));
    {
        uint8_t call[7];
        DispatchCallBytes(call);
        g_dispatchInstalled = SwapCode8(addr::CharUpdateCall, kCharUpdateOrig, call, 7);
        Log(g_dispatchInstalled ? "[hook] Character updates now go through the DLL (0x%08X).\n"
                                : "[hook] Could not hook the character updates at 0x%08X (unexpected bytes). F5 won't work.\n",
            static_cast<unsigned>(addr::CharUpdateCall));
    }
    Log("F9 = ready (lobby, at the title screen: both ready -> countdown -> New Game on GO). "
        "The ghost spawns by itself when your partner is in your room.\n"
        "F10 = spawn the ghost by hand. F6 = smoothing on/off (to compare). F5 = freeze enemies on/off (test). "
        "F7 = log Jill vs ghost. F8 = record memory for 8 s.\n");

    // Check the keys every 50 ms; print the state once per second.
    int tick = 0;
    LONG  lastFrames = 0;
    DWORD lastFrameTick = 0;
    while (!(GetAsyncKeyState(VK_END) & 0x8000)) {
        // In gameplay = the frame hook ran in the last half second.
        LONG  frames = g_hookFrames;
        DWORD nowTick = GetTickCount();
        if (frames != lastFrames) { lastFrames = frames; lastFrameTick = nowTick; }
        bool inGameplay = frames > 0 && nowTick - lastFrameTick < 500;
        static bool f9WasDown = false;
        bool f9Down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        LobbyTick(inGameplay, f9Down && !f9WasDown);
        f9WasDown = f9Down;
        static bool f10WasDown = false;
        bool f10Down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        if (f10Down && !f10WasDown) RequestSpawn();
        f10WasDown = f10Down;
        static bool f6WasDown = false;
        bool f6Down = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
        if (f6Down && !f6WasDown) {
            LONG on = !g_smoothing;
            InterlockedExchange(&g_smoothing, on);
            Log(on ? "[smooth] Smoothing ON: the ghost plays your partner's frames in order, a few frames behind (more when the link is choppy).\n"
                   : "[smooth] Smoothing OFF: the ghost jumps to the newest state (the old way).\n");
        }
        f6WasDown = f6Down;
        static bool f5WasDown = false;
        bool f5Down = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
        if (f5Down && !f5WasDown) {
            if (!g_dispatchInstalled) Log("[freeze] The character-update hook isn't installed.\n");
            else {
                LONG on = !g_freezeEnemies;
                InterlockedExchange(&g_freezeEnemies, on);
                Log(on ? "[freeze] Enemies FROZEN: their update (AI + animation) is skipped. F5 again to release.\n"
                       : "[freeze] Enemies released.\n");
            }
        }
        f5WasDown = f5Down;
        static bool f7WasDown = false;
        bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if (f7Down && !f7WasDown) DumpCompare();
        f7WasDown = f7Down;
        static bool f8WasDown = false;
        bool f8Down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (f8Down && !f8WasDown) RecordRegion(static_cast<HMODULE>(module));
        f8WasDown = f8Down;
        if (tick % 20 == 0) {
            PrintState(); PrintNetStatus();
            LONG frozen = InterlockedExchange(&g_frozenThisFrame, 0);
            if (g_freezeEnemies) Log("[freeze] %ld enemy updates skipped in the last second.\n", frozen);
        }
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
    InterlockedExchange(&g_freezeEnemies, 0);
    if (g_dispatchInstalled) {
        uint8_t call[7];
        DispatchCallBytes(call);
        if (SwapCode8(addr::CharUpdateCall, call, kCharUpdateOrig, 7)) {
            Log("Character-update hook removed.\n");
        } else {
            safeToFree = false;
            Log("WARNING: could not restore the character updates at 0x%08X. The DLL stays loaded.\n",
                static_cast<unsigned>(addr::CharUpdateCall));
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
    // The game thread no longer calls us, so the socket can go (unless the
    // hook couldn't be removed: then FrameHook still runs and uses it).
    if (safeToFree) {
        NetShutdown();
        Log("Network closed.\n");
        // Let a later inject load a fresh copy. (If the hook couldn't be
        // removed, this copy stays loaded and keeps the mutex.)
        if (g_instanceMutex) { CloseHandle(g_instanceMutex); g_instanceMutex = nullptr; }
    }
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
