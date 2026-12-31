#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cstdlib>

struct AudioFixConfig {
    unsigned int dspBufferLen = 1024;
    int dspNumBuffers = 4;
    int wasapiBufferMs = 80;
    int fixChannelMask = 1;
    int enableMmcss = 1;
    DWORD waitTimeoutMs = 1000;
    int filterCaptureNotifications = 1;
    int enableLog = 1;
};

static AudioFixConfig g_cfg;
static wchar_t g_modDir[MAX_PATH] = {};
static CRITICAL_SECTION g_logCs;
static HANDLE g_logFile = INVALID_HANDLE_VALUE;
static LARGE_INTEGER g_qpcFreq = {};
static LARGE_INTEGER g_qpcStart = {};

static double GetElapsedMs() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_qpcFreq.QuadPart == 0) return 0.0;
    return (double)(now.QuadPart - g_qpcStart.QuadPart) * 1000.0 / (double)g_qpcFreq.QuadPart;
}

static void InitModDir(HMODULE hSelf) {
    DWORD len = GetModuleFileNameW(hSelf, g_modDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        g_modDir[0] = 0;
        return;
    }
    for (int i = (int)len - 1; i >= 0; --i) {
        if (g_modDir[i] == L'\\' || g_modDir[i] == L'/') {
            g_modDir[i + 1] = 0;
            break;
        }
    }
}

static void LogMsg(const char* fmt, ...) {
    if (!g_cfg.enableLog) return;
    EnterCriticalSection(&g_logCs);
    if (g_logFile == INVALID_HANDLE_VALUE && g_modDir[0] != 0) {
        wchar_t path[MAX_PATH];
        _snwprintf(path, MAX_PATH, L"%smcbe_leaudio_fix.log", g_modDir);
        path[MAX_PATH - 1] = 0;
        g_logFile = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (g_logFile != INVALID_HANDLE_VALUE) {
        char buf[1024];
        int pfx = _snprintf(buf, sizeof(buf), "[%10.2f ms][TID %5lu] ",
                            GetElapsedMs(), GetCurrentThreadId());
        if (pfx < 0) pfx = 0;
        va_list ap;
        va_start(ap, fmt);
        int body = _vsnprintf(buf + pfx, sizeof(buf) - pfx - 2, fmt, ap);
        va_end(ap);
        int total = (body > 0) ? (pfx + body) : pfx;
        if (total > (int)sizeof(buf) - 2) total = (int)sizeof(buf) - 2;
        buf[total++] = '\r';
        buf[total++] = '\n';
        DWORD written = 0;
        WriteFile(g_logFile, buf, (DWORD)total, &written, nullptr);
    }
    LeaveCriticalSection(&g_logCs);
}

static void LoadIniConfig() {
    if (g_modDir[0] == 0) return;
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%smcbe_leaudio_fix.ini", g_modDir);
    path[MAX_PATH - 1] = 0;

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    char data[4096];
    DWORD readBytes = 0;
    BOOL ok = ReadFile(h, data, sizeof(data) - 1, &readBytes, nullptr);
    CloseHandle(h);
    if (!ok || readBytes == 0) return;
    data[readBytes] = 0;

    char* p = data;
    while (*p) {
        char* lineEnd = p;
        while (*lineEnd && *lineEnd != '\r' && *lineEnd != '\n') ++lineEnd;
        char saved = *lineEnd;
        *lineEnd = 0;

        while (*p == ' ' || *p == '\t') ++p;
        if (*p && *p != ';' && *p != '#' && *p != '[') {
            char* eq = strchr(p, '=');
            if (eq) {
                *eq = 0;
                char* key = p;
                char* val = eq + 1;
                while (*val == ' ' || *val == '\t') ++val;
                int iv = atoi(val);
                if (_stricmp(key, "DspBufferLength") == 0 && iv >= 256 && iv <= 8192)
                    g_cfg.dspBufferLen = (unsigned int)iv;
                else if (_stricmp(key, "DspNumBuffers") == 0 && iv >= 2 && iv <= 16)
                    g_cfg.dspNumBuffers = iv;
                else if (_stricmp(key, "WasapiBufferMs") == 0 && iv >= 0 && iv <= 500)
                    g_cfg.wasapiBufferMs = iv;
                else if (_stricmp(key, "FixChannelMask") == 0)
                    g_cfg.fixChannelMask = iv ? 1 : 0;
                else if (_stricmp(key, "EnableMmcss") == 0)
                    g_cfg.enableMmcss = iv ? 1 : 0;
                else if (_stricmp(key, "WaitTimeoutMs") == 0 && iv >= 100 && iv <= 10000)
                    g_cfg.waitTimeoutMs = (DWORD)iv;
                else if (_stricmp(key, "FilterCaptureNotifications") == 0)
                    g_cfg.filterCaptureNotifications = iv ? 1 : 0;
                else if (_stricmp(key, "EnableLog") == 0)
                    g_cfg.enableLog = iv ? 1 : 0;
            }
        }
        p = saved ? (lineEnd + 1) : lineEnd;
    }
}

static bool GetModuleRange(HMODULE mod, uintptr_t& base, size_t& size) {
    base = 0;
    size = 0;
    if (!mod) return false;
    auto dos = (const IMAGE_DOS_HEADER*)mod;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto nt = (const IMAGE_NT_HEADERS64*)((const BYTE*)mod + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    base = (uintptr_t)mod;
    size = nt->OptionalHeader.SizeOfImage;
    return true;
}

static inline bool IsInRange(void* addr, uintptr_t base, size_t size) {
    uintptr_t a = (uintptr_t)addr;
    return base != 0 && a >= base && a < (base + size);
}

static bool HookModuleIAT(HMODULE mod, const char* targetDll, const char* targetFunc,
                          void* newFunc, void** outOrig) {
    if (!mod) return false;
    auto base = (BYTE*)mod;
    auto dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress || !dir.Size) return false;

    auto desc = (const IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* dllName = (const char*)(base + desc->Name);
        if (targetDll && _stricmp(dllName, targetDll) != 0) continue;

        auto origThunk = (const IMAGE_THUNK_DATA64*)(base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto iatThunk  = (IMAGE_THUNK_DATA64*)(base + desc->FirstThunk);
        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++iatThunk) {
            if (IMAGE_SNAP_BY_ORDINAL64(origThunk->u1.Ordinal)) continue;
            auto ibn = (const IMAGE_IMPORT_BY_NAME*)(base + origThunk->u1.AddressOfData);
            if (strcmp((const char*)ibn->Name, targetFunc) == 0) {
                DWORD oldProt = 0;
                if (!VirtualProtect(&iatThunk->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt))
                    return false;
                void* prev = InterlockedExchangePointer((volatile PVOID*)&iatThunk->u1.Function, newFunc);
                VirtualProtect(&iatThunk->u1.Function, sizeof(void*), oldProt, &oldProt);
                if (outOrig) *outOrig = prev;
                return true;
            }
        }
    }
    return false;
}

static bool PatchVtableSlot(void** vtable, size_t index, void* newFunc, void** outOrig) {
    if (!vtable || vtable[index] == newFunc) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(&vtable[index], sizeof(void*), PAGE_READWRITE, &oldProt))
        return false;
    void* prev = InterlockedExchangePointer((volatile PVOID*)&vtable[index], newFunc);
    VirtualProtect(&vtable[index], sizeof(void*), oldProt, &oldProt);
    if (outOrig && *outOrig == nullptr) *outOrig = prev;
    return true;
}
