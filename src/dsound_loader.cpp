// dsound.dll stand-in: loads re3coop.dll when the game starts, so no Cheat
// Engine inject is needed. Build: src\build.bat (-> build\dsound.dll), which
// also copies it next to ResidentEvil3.exe.
//
// Why this works: when Windows starts a program, it looks for most of the
// DLLs the program imports in the program's own folder first, and only then
// in the system folder. The exception is the KnownDLLs list (registry
// HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\KnownDLLs), which
// always come from the system folder; dsound.dll isn't on it. So a dsound.dll
// next to ResidentEvil3.exe is loaded instead of the real one.
//
// This file has two jobs:
// 1. Pass every DirectSound call on to the real dsound.dll, so sound works.
//    The game imports dsound by ordinal (1 = DirectSoundCreate,
//    2 = DirectSoundEnumerateA), not by name, so dsound_loader.def gives each
//    export the same ordinal as the real DLL. GOG's ddraw.dll wrapper also
//    imports dsound and goes through here too.
// 2. Load re3coop.dll from the same folder, unless re3coop.ini says
//    [loader] enabled=0.
#include <windows.h>
#include <stdio.h>

static HMODULE g_self = nullptr;

// ---- 1. Pass-through to the real dsound.dll --------------------------------
// The real DLL is loaded on first use instead of in DllMain: DllMain runs
// while Windows holds the loader lock, and Microsoft says not to load other
// DLLs there. The game only calls DirectSound once it's running.
static FARPROC Real(const char* name) {
    static HMODULE real = [] {
        // For a 32-bit program on 64-bit Windows this says "system32", and
        // Windows quietly redirects it to SysWOW64, where the 32-bit dsound is.
        wchar_t path[MAX_PATH];
        UINT n = GetSystemDirectoryW(path, MAX_PATH);
        if (n == 0 || n > MAX_PATH - 16) return static_cast<HMODULE>(nullptr);
        wcscat_s(path, L"\\dsound.dll");
        return LoadLibraryW(path);
    }();
    return real ? GetProcAddress(real, name) : nullptr;
}

// What DirectSound returns when there's no sound device (DSERR_NODRIVER).
// The game handles that case, so it's the safest answer if the real DLL is
// missing.
constexpr HRESULT kNoDriver = static_cast<HRESULT>(0x88780078);

// Every export is __stdcall (WINAPI) and returns HRESULT. On 32-bit Windows
// every argument here is 4 bytes, so void* stands in for the DirectSound
// pointer types; that keeps dsound.h (and its clashing declarations) out.
using Fn0  = HRESULT(WINAPI*)();
using Fn2  = HRESULT(WINAPI*)(void*, void*);
using Fn3  = HRESULT(WINAPI*)(void*, void*, void*);
using Fn10 = HRESULT(WINAPI*)(void*, void*, void*, void*, void*, DWORD, void*, void*, void*, void*);

extern "C" {

HRESULT WINAPI Proxy_DirectSoundCreate(void* guid, void* out, void* outer) {
    auto f = reinterpret_cast<Fn3>(Real("DirectSoundCreate"));
    return f ? f(guid, out, outer) : kNoDriver;
}
HRESULT WINAPI Proxy_DirectSoundEnumerateA(void* callback, void* context) {
    auto f = reinterpret_cast<Fn2>(Real("DirectSoundEnumerateA"));
    return f ? f(callback, context) : kNoDriver;
}
HRESULT WINAPI Proxy_DirectSoundEnumerateW(void* callback, void* context) {
    auto f = reinterpret_cast<Fn2>(Real("DirectSoundEnumerateW"));
    return f ? f(callback, context) : kNoDriver;
}
HRESULT WINAPI Proxy_DllCanUnloadNow() {
    auto f = reinterpret_cast<Fn0>(Real("DllCanUnloadNow"));
    return f ? f() : S_FALSE; // S_FALSE = "don't unload me"
}
HRESULT WINAPI Proxy_DllGetClassObject(void* clsid, void* iid, void* out) {
    auto f = reinterpret_cast<Fn3>(Real("DllGetClassObject"));
    return f ? f(clsid, iid, out) : CLASS_E_CLASSNOTAVAILABLE;
}
HRESULT WINAPI Proxy_DirectSoundCaptureCreate(void* guid, void* out, void* outer) {
    auto f = reinterpret_cast<Fn3>(Real("DirectSoundCaptureCreate"));
    return f ? f(guid, out, outer) : kNoDriver;
}
HRESULT WINAPI Proxy_DirectSoundCaptureEnumerateA(void* callback, void* context) {
    auto f = reinterpret_cast<Fn2>(Real("DirectSoundCaptureEnumerateA"));
    return f ? f(callback, context) : kNoDriver;
}
HRESULT WINAPI Proxy_DirectSoundCaptureEnumerateW(void* callback, void* context) {
    auto f = reinterpret_cast<Fn2>(Real("DirectSoundCaptureEnumerateW"));
    return f ? f(callback, context) : kNoDriver;
}
HRESULT WINAPI Proxy_GetDeviceID(void* src, void* dest) {
    auto f = reinterpret_cast<Fn2>(Real("GetDeviceID"));
    return f ? f(src, dest) : kNoDriver;
}
HRESULT WINAPI Proxy_DirectSoundFullDuplexCreate(void* captureGuid, void* renderGuid,
        void* captureDesc, void* renderDesc, void* window, DWORD level,
        void* duplexOut, void* captureBufOut, void* renderBufOut, void* outer) {
    auto f = reinterpret_cast<Fn10>(Real("DirectSoundFullDuplexCreate"));
    return f ? f(captureGuid, renderGuid, captureDesc, renderDesc, window, level,
                 duplexOut, captureBufOut, renderBufOut, outer)
             : kNoDriver;
}
HRESULT WINAPI Proxy_DirectSoundCreate8(void* guid, void* out, void* outer) {
    auto f = reinterpret_cast<Fn3>(Real("DirectSoundCreate8"));
    return f ? f(guid, out, outer) : kNoDriver;
}
HRESULT WINAPI Proxy_DirectSoundCaptureCreate8(void* guid, void* out, void* outer) {
    auto f = reinterpret_cast<Fn3>(Real("DirectSoundCaptureCreate8"));
    return f ? f(guid, out, outer) : kNoDriver;
}

} // extern "C"

// ---- 2. Loading re3coop.dll ------------------------------------------------
// Runs on its own thread. Windows starts a new thread only once the loader
// lock is free, i.e. after the game's DLLs have finished loading, so
// LoadLibrary is safe here.
static DWORD WINAPI LoadMod(LPVOID) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(g_self, dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return 0;
    wchar_t* slash = wcsrchr(dir, L'\\');
    if (!slash) return 0;
    slash[1] = L'\0';

    wchar_t ini[MAX_PATH], dll[MAX_PATH];
    swprintf_s(ini, L"%sre3coop.ini", dir);
    swprintf_s(dll, L"%sre3coop.dll", dir);
    // [loader] enabled=0 turns the mod off without removing any files.
    if (GetPrivateProfileIntW(L"loader", L"enabled", 1, ini) == 0) return 0;
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES) return 0; // not installed
    if (!LoadLibraryW(dll)) {
        DWORD err = GetLastError();
        wchar_t msg[MAX_PATH + 128];
        swprintf_s(msg, L"Could not load %s (error %lu).\nThe game runs without the co-op mod.", dll, err);
        MessageBoxW(nullptr, msg, L"re3coop loader", MB_OK | MB_ICONWARNING);
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = module;
        DisableThreadLibraryCalls(module);
        HANDLE t = CreateThread(nullptr, 0, LoadMod, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
