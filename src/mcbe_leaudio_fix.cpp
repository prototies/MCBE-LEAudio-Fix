#include "config_log.hpp"
#include <objbase.h>
#include <mmreg.h>
#include <ksmedia.h>
#include <audioclient.h>
#include <mmdeviceapi.h>

#if defined(__GNUC__) || defined(__clang__)
#define NOINLINE_HOOK __attribute__((noinline))
#else
#define NOINLINE_HOOK __declspec(noinline)
#endif

static const GUID kCLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
static const GUID kIID_IAudioClient         = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}};
static const GUID kIID_IAudioClient3        = {0x7ED4EE07, 0x8E67, 0x4CD4, {0x8C,0x1A,0x2B,0x7A,0x59,0x87,0xAD,0x42}};

static uintptr_t g_fmodBase = 0;
static size_t    g_fmodSize = 0;
static HMODULE   g_hFmod    = nullptr;
static CRITICAL_SECTION g_hookCs;

// --- Function pointer typedefs ---
using FnFmodSystemInit         = int (*)(void*, int, unsigned int, void*);
using FnFmodSetDSPBufferSize   = int (*)(void*, unsigned int, int);
using FnFmodSystemUpdate       = int (*)(void*);
using FnFmodGetDriverInfo      = int (*)(void*, int, char*, int, void*, int*, int*, int*);
using FnCoCreateInstance       = HRESULT (WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
using FnWaitForMultipleObjects = DWORD (WINAPI*)(DWORD, const HANDLE*, BOOL, DWORD);

using FnGetDevice              = HRESULT (STDMETHODCALLTYPE*)(IMMDeviceEnumerator*, LPCWSTR, IMMDevice**);
using FnRegNotify              = HRESULT (STDMETHODCALLTYPE*)(IMMDeviceEnumerator*, IMMNotificationClient*);
using FnActivate               = HRESULT (STDMETHODCALLTYPE*)(IMMDevice*, REFIID, DWORD, PROPVARIANT*, void**);
using FnAudioInit              = HRESULT (STDMETHODCALLTYPE*)(IAudioClient*, AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX*, LPCGUID);
using FnGetCurrentPadding      = HRESULT (STDMETHODCALLTYPE*)(IAudioClient*, UINT32*);

using FnOnStateChanged         = HRESULT (STDMETHODCALLTYPE*)(IMMNotificationClient*, LPCWSTR, DWORD);
using FnOnAdded                = HRESULT (STDMETHODCALLTYPE*)(IMMNotificationClient*, LPCWSTR);
using FnOnRemoved              = HRESULT (STDMETHODCALLTYPE*)(IMMNotificationClient*, LPCWSTR);
using FnOnDefaultChanged       = HRESULT (STDMETHODCALLTYPE*)(IMMNotificationClient*, EDataFlow, ERole, LPCWSTR);

static FnFmodSystemInit         g_origFmodInit   = nullptr;
static FnFmodSetDSPBufferSize   g_fmodSetDspBuf  = nullptr;
static FnFmodSystemUpdate       g_origFmodUpdate = nullptr;
static FnFmodGetDriverInfo      g_fmodGetDrvInfo = nullptr;
static FnCoCreateInstance       g_origCoCreate   = nullptr;
static FnWaitForMultipleObjects g_origWFMO       = nullptr;

static FnGetDevice              g_origGetDevice  = nullptr;
static FnRegNotify              g_origRegNotify  = nullptr;
static FnActivate               g_origActivate   = nullptr;
static FnAudioInit              g_origAudioInit  = nullptr;
static FnGetCurrentPadding      g_origGetPadding = nullptr;

// Track up to 4 distinct IMMNotificationClient vtables inside fmod.dll
struct NotifyVtableEntry {
    void** vtable;
    FnOnStateChanged   origState;
    FnOnAdded          origAdded;
    FnOnRemoved        origRemoved;
    FnOnDefaultChanged origDefault;
};
static NotifyVtableEntry g_notifyVtables[4] = {};
static int g_notifyVtableCount = 0;

static NotifyVtableEntry* FindNotifyEntry(void* obj) {
    if (!obj) return nullptr;
    void** vt = *(void***)obj;
    for (int i = 0; i < g_notifyVtableCount; ++i) {
        if (g_notifyVtables[i].vtable == vt) return &g_notifyVtables[i];
    }
    return nullptr;
}

static bool IsCaptureDeviceId(LPCWSTR id) {
    return id != nullptr && wcsncmp(id, L"{0.0.1.", 7) == 0;
}

// --- IMMNotificationClient Hooks ---
static HRESULT STDMETHODCALLTYPE Hook_OnDeviceStateChanged(IMMNotificationClient* This, LPCWSTR pwstrId, DWORD dwNewState) {
    bool isCap = IsCaptureDeviceId(pwstrId);
    LogMsg("[NOTIFY] OnDeviceStateChanged state=0x%lX cap=%d id=%ls%s",
           dwNewState, isCap ? 1 : 0, pwstrId ? pwstrId : L"(null)",
           (isCap && g_cfg.filterCaptureNotifications) ? " -> IGNORED" : "");
    if (isCap && g_cfg.filterCaptureNotifications) return S_OK;
    auto* e = FindNotifyEntry(This);
    return (e && e->origState) ? e->origState(This, pwstrId, dwNewState) : S_OK;
}

static HRESULT STDMETHODCALLTYPE Hook_OnDeviceAdded(IMMNotificationClient* This, LPCWSTR pwstrId) {
    bool isCap = IsCaptureDeviceId(pwstrId);
    LogMsg("[NOTIFY] OnDeviceAdded cap=%d id=%ls%s",
           isCap ? 1 : 0, pwstrId ? pwstrId : L"(null)",
           (isCap && g_cfg.filterCaptureNotifications) ? " -> IGNORED" : "");
    if (isCap && g_cfg.filterCaptureNotifications) return S_OK;
    auto* e = FindNotifyEntry(This);
    return (e && e->origAdded) ? e->origAdded(This, pwstrId) : S_OK;
}

static HRESULT STDMETHODCALLTYPE Hook_OnDeviceRemoved(IMMNotificationClient* This, LPCWSTR pwstrId) {
    bool isCap = IsCaptureDeviceId(pwstrId);
    LogMsg("[NOTIFY] OnDeviceRemoved cap=%d id=%ls%s",
           isCap ? 1 : 0, pwstrId ? pwstrId : L"(null)",
           (isCap && g_cfg.filterCaptureNotifications) ? " -> IGNORED" : "");
    if (isCap && g_cfg.filterCaptureNotifications) return S_OK;
    auto* e = FindNotifyEntry(This);
    return (e && e->origRemoved) ? e->origRemoved(This, pwstrId) : S_OK;
}

static HRESULT STDMETHODCALLTYPE Hook_OnDefaultDeviceChanged(IMMNotificationClient* This, EDataFlow flow, ERole role, LPCWSTR pwstrId) {
    bool isCap = (flow != eRender);
    LogMsg("[NOTIFY] OnDefaultDeviceChanged flow=%d role=%d id=%ls%s",
           (int)flow, (int)role, pwstrId ? pwstrId : L"(null)",
           (isCap && g_cfg.filterCaptureNotifications) ? " -> IGNORED" : "");
    if (isCap && g_cfg.filterCaptureNotifications) return S_OK;
    auto* e = FindNotifyEntry(This);
    return (e && e->origDefault) ? e->origDefault(This, flow, role, pwstrId) : S_OK;
}

// --- IAudioClient Hooks ---
static NOINLINE_HOOK HRESULT STDMETHODCALLTYPE Hook_IAudioClient_Initialize(
    IAudioClient* This, AUDCLNT_SHAREMODE ShareMode, DWORD StreamFlags,
    REFERENCE_TIME hnsBufferDuration, REFERENCE_TIME hnsPeriodicity,
    const WAVEFORMATEX* pFormat, LPCGUID AudioSessionGuid)
{
    void* retAddr = __builtin_return_address(0);
    if (!IsInRange(retAddr, g_fmodBase, g_fmodSize)) {
        return g_origAudioInit(This, ShareMode, StreamFlags, hnsBufferDuration, hnsPeriodicity, pFormat, AudioSessionGuid);
    }

    REFERENCE_TIME defPeriod = 0, minPeriod = 0;
    This->GetDevicePeriod(&defPeriod, &minPeriod);

    WAVEFORMATEXTENSIBLE fmtCopy = {};
    const WAVEFORMATEX* useFmt = pFormat;
    DWORD origMask = 0, newMask = 0;

    if (pFormat && pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE && pFormat->cbSize >= 22) {
        memcpy(&fmtCopy, pFormat, sizeof(WAVEFORMATEXTENSIBLE));
        origMask = fmtCopy.dwChannelMask;
        newMask = origMask;
        if (g_cfg.fixChannelMask && origMask == 0) {
            WAVEFORMATEX* mixFmt = nullptr;
            if (SUCCEEDED(This->GetMixFormat(&mixFmt)) && mixFmt) {
                if (mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22 &&
                    mixFmt->nChannels == fmtCopy.Format.nChannels) {
                    newMask = ((WAVEFORMATEXTENSIBLE*)mixFmt)->dwChannelMask;
                }
                CoTaskMemFree(mixFmt);
            }
            if (newMask == 0) {
                if (fmtCopy.Format.nChannels == 2)      newMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
                else if (fmtCopy.Format.nChannels == 6) newMask = 0x3F;
                else if (fmtCopy.Format.nChannels == 8) newMask = 0x63F;
            }
            if (newMask != 0) {
                fmtCopy.dwChannelMask = newMask;
                useFmt = (const WAVEFORMATEX*)&fmtCopy;
            }
        }
    }

    REFERENCE_TIME reqDur = hnsBufferDuration;
    bool patched = false;
    if (ShareMode == AUDCLNT_SHAREMODE_SHARED &&
        (StreamFlags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) &&
        hnsBufferDuration == 0 && hnsPeriodicity == 0 && g_cfg.wasapiBufferMs > 0) {
        reqDur = (REFERENCE_TIME)g_cfg.wasapiBufferMs * 10000LL;
        patched = true;
    }

    HRESULT hr = g_origAudioInit(This, ShareMode, StreamFlags, reqDur, hnsPeriodicity, useFmt, AudioSessionGuid);
    if (FAILED(hr) && (patched || useFmt != pFormat)) {
        LogMsg("[WARN] Patched IAudioClient::Initialize failed (hr=0x%08lX), falling back to original params", hr);
        reqDur = hnsBufferDuration;
        useFmt = pFormat;
        patched = false;
        hr = g_origAudioInit(This, ShareMode, StreamFlags, hnsBufferDuration, hnsPeriodicity, pFormat, AudioSessionGuid);
    }

    UINT32 bufFrames = 0;
    if (SUCCEEDED(hr)) This->GetBufferSize(&bufFrames);
    DWORD rate = pFormat ? pFormat->nSamplesPerSec : 0;
    WORD ch    = pFormat ? pFormat->nChannels : 0;
    double bufMs = (rate > 0) ? ((double)bufFrames * 1000.0 / (double)rate) : 0.0;

    LogMsg("[WASAPI] Initialize hr=0x%08lX patched=%d reqBuf=%.1fms -> actual=%u frames (%.2fms) | period def=%.2fms min=%.2fms | %luHz %uch mask 0x%lX->0x%lX",
           hr, patched ? 1 : 0, (double)reqDur / 10000.0, bufFrames, bufMs,
           (double)defPeriod / 10000.0, (double)minPeriod / 10000.0, rate, ch, origMask, newMask);
    return hr;
}

static NOINLINE_HOOK HRESULT STDMETHODCALLTYPE Hook_IAudioClient_GetCurrentPadding(IAudioClient* This, UINT32* pNumPaddingFrames) {
    HRESULT hr = g_origGetPadding(This, pNumPaddingFrames);
    if (FAILED(hr) && IsInRange(__builtin_return_address(0), g_fmodBase, g_fmodSize)) {
        LogMsg("[WASAPI] GetCurrentPadding FAILED hr=0x%08lX%s",
               hr, (hr == (HRESULT)0x88890004) ? " (AUDCLNT_E_DEVICE_INVALIDATED -> triggers FMOD reset!)" : "");
    }
    return hr;
}

// --- IMMDevice / IMMDeviceEnumerator Hooks ---
static NOINLINE_HOOK HRESULT STDMETHODCALLTYPE Hook_IMMDevice_Activate(
    IMMDevice* This, REFIID iid, DWORD dwClsCtx, PROPVARIANT* pActivationParams, void** ppInterface)
{
    HRESULT hr = g_origActivate(This, iid, dwClsCtx, pActivationParams, ppInterface);
    if (SUCCEEDED(hr) && ppInterface && *ppInterface &&
        (IsEqualGUID(iid, kIID_IAudioClient) || IsEqualGUID(iid, kIID_IAudioClient3)) &&
        IsInRange(__builtin_return_address(0), g_fmodBase, g_fmodSize))
    {
        EnterCriticalSection(&g_hookCs);
        void** vt = *(void***)(*ppInterface);
        if (PatchVtableSlot(vt, 3, (void*)Hook_IAudioClient_Initialize, (void**)&g_origAudioInit))
            LogMsg("[HOOK] Hooked IAudioClient::Initialize (vtable=%p)", (void*)vt);
        if (PatchVtableSlot(vt, 6, (void*)Hook_IAudioClient_GetCurrentPadding, (void**)&g_origGetPadding))
            LogMsg("[HOOK] Hooked IAudioClient::GetCurrentPadding (vtable=%p)", (void*)vt);
        LeaveCriticalSection(&g_hookCs);
    }
    return hr;
}

static NOINLINE_HOOK HRESULT STDMETHODCALLTYPE Hook_IMMDeviceEnumerator_GetDevice(
    IMMDeviceEnumerator* This, LPCWSTR pwstrId, IMMDevice** ppDevice)
{
    HRESULT hr = g_origGetDevice(This, pwstrId, ppDevice);
    if (SUCCEEDED(hr) && ppDevice && *ppDevice &&
        IsInRange(__builtin_return_address(0), g_fmodBase, g_fmodSize))
    {
        LogMsg("[WASAPI] IMMDeviceEnumerator::GetDevice id=%ls", pwstrId ? pwstrId : L"(null)");
        EnterCriticalSection(&g_hookCs);
        void** vt = *(void***)(*ppDevice);
        if (PatchVtableSlot(vt, 3, (void*)Hook_IMMDevice_Activate, (void**)&g_origActivate))
            LogMsg("[HOOK] Hooked IMMDevice::Activate (vtable=%p)", (void*)vt);
        LeaveCriticalSection(&g_hookCs);
    }
    return hr;
}

static NOINLINE_HOOK HRESULT STDMETHODCALLTYPE Hook_RegisterEndpointNotificationCallback(
    IMMDeviceEnumerator* This, IMMNotificationClient* pClient)
{
    if (pClient && IsInRange(__builtin_return_address(0), g_fmodBase, g_fmodSize)) {
        EnterCriticalSection(&g_hookCs);
        void** vt = *(void***)pClient;
        if (!FindNotifyEntry(pClient) && g_notifyVtableCount < 4) {
            auto& e = g_notifyVtables[g_notifyVtableCount++];
            e.vtable = vt;
            PatchVtableSlot(vt, 3, (void*)Hook_OnDeviceStateChanged,   (void**)&e.origState);
            PatchVtableSlot(vt, 4, (void*)Hook_OnDeviceAdded,          (void**)&e.origAdded);
            PatchVtableSlot(vt, 5, (void*)Hook_OnDeviceRemoved,        (void**)&e.origRemoved);
            PatchVtableSlot(vt, 6, (void*)Hook_OnDefaultDeviceChanged, (void**)&e.origDefault);
            LogMsg("[HOOK] Hooked fmod IMMNotificationClient vtable=%p (slot %d)", (void*)vt, g_notifyVtableCount - 1);
        }
        LeaveCriticalSection(&g_hookCs);
    }
    return g_origRegNotify(This, pClient);
}

static HRESULT WINAPI Hook_CoCreateInstance(
    REFCLSID rclsid, LPUNKNOWN pUnkOuter, DWORD dwClsContext, REFIID riid, LPVOID* ppv)
{
    HRESULT hr = g_origCoCreate(rclsid, pUnkOuter, dwClsContext, riid, ppv);
    if (SUCCEEDED(hr) && ppv && *ppv && IsEqualGUID(rclsid, kCLSID_MMDeviceEnumerator)) {
        EnterCriticalSection(&g_hookCs);
        void** vt = *(void***)(*ppv);
        if (PatchVtableSlot(vt, 5, (void*)Hook_IMMDeviceEnumerator_GetDevice, (void**)&g_origGetDevice))
            LogMsg("[HOOK] Hooked IMMDeviceEnumerator::GetDevice (vtable=%p)", (void*)vt);
        if (PatchVtableSlot(vt, 6, (void*)Hook_RegisterEndpointNotificationCallback, (void**)&g_origRegNotify))
            LogMsg("[HOOK] Hooked IMMDeviceEnumerator::RegisterEndpointNotificationCallback (vtable=%p)", (void*)vt);
        LeaveCriticalSection(&g_hookCs);
    }
    return hr;
}

// --- MMCSS + WaitForMultipleObjects Hook (in fmod.dll IAT) ---
using FnAvSetMmThreadCharacteristicsW = HANDLE (WINAPI*)(LPCWSTR, LPDWORD);
using FnAvSetMmThreadPriority         = BOOL (WINAPI*)(HANDLE, int);

static DWORD g_mmcssTlsSlot = TLS_OUT_OF_INDEXES;

static void EnsureMmcssOnCurrentThread() {
    if (!g_cfg.enableMmcss || g_mmcssTlsSlot == TLS_OUT_OF_INDEXES) return;
    if (TlsGetValue(g_mmcssTlsSlot) != nullptr) return;
    TlsSetValue(g_mmcssTlsSlot, (LPVOID)1);
    HMODULE hAvrt = LoadLibraryW(L"avrt.dll");
    if (!hAvrt) return;
    auto fnSet = (FnAvSetMmThreadCharacteristicsW)(void*)GetProcAddress(hAvrt, "AvSetMmThreadCharacteristicsW");
    auto fnPrio = (FnAvSetMmThreadPriority)(void*)GetProcAddress(hAvrt, "AvSetMmThreadPriority");
    if (fnSet) {
        DWORD taskIdx = 0;
        HANDLE hTask = fnSet(L"Pro Audio", &taskIdx);
        if (hTask) {
            if (fnPrio) fnPrio(hTask, 1 /*AVRT_PRIORITY_HIGH*/);
            LogMsg("[MMCSS] Registered FMOD WASAPI mixer thread as 'Pro Audio' (taskIdx=%lu)", taskIdx);
        } else {
            LogMsg("[MMCSS] AvSetMmThreadCharacteristicsW failed (err=%lu)", GetLastError());
        }
    }
}

static DWORD WINAPI Hook_WaitForMultipleObjects(
    DWORD nCount, const HANDLE* lpHandles, BOOL bWaitAll, DWORD dwMilliseconds)
{
    if (dwMilliseconds == 100 && bWaitAll == TRUE && nCount >= 1 && nCount <= 2) {
        EnsureMmcssOnCurrentThread();
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        DWORD res = g_origWFMO(nCount, lpHandles, bWaitAll, g_cfg.waitTimeoutMs);
        QueryPerformanceCounter(&t1);
        double dtMs = (g_qpcFreq.QuadPart > 0) ? ((double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)g_qpcFreq.QuadPart) : 0.0;
        if (res == WAIT_TIMEOUT) {
            LogMsg("[WARN] WASAPI mixer WaitForMultipleObjects TIMED OUT after %.1f ms (limit=%lu ms) -> allowing FMOD reset",
                   dtMs, g_cfg.waitTimeoutMs);
        } else if (dtMs > 80.0) {
            LogMsg("[FIX] WASAPI mixer event delayed %.1f ms (>100ms stock limit) -> prevented FMOD Main-Thread reset!", dtMs);
        }
        return res;
    }
    return g_origWFMO(nCount, lpHandles, bWaitAll, dwMilliseconds);
}

// --- FMOD::System::init & update Hooks (in Minecraft.Windows.exe IAT) ---
static int Hook_FMOD_System_Init(void* self, int maxchannels, unsigned int flags, void* extradriverdata) {
    if (g_fmodSetDspBuf && g_cfg.dspBufferLen > 0) {
        int r = g_fmodSetDspBuf(self, g_cfg.dspBufferLen, g_cfg.dspNumBuffers);
        LogMsg("[FMOD] setDSPBufferSize(%u, %d) -> %d", g_cfg.dspBufferLen, g_cfg.dspNumBuffers, r);
    }
    int res = g_origFmodInit(self, maxchannels, flags, extradriverdata);
    LogMsg("[FMOD] System::init(maxch=%d, flags=0x%X) -> %d", maxchannels, flags, res);
    if (res == 0 && g_fmodGetDrvInfo) {
        char drvName[256] = {};
        int rate = 0, spkMode = 0, spkCh = 0;
        if (g_fmodGetDrvInfo(self, 0, drvName, sizeof(drvName), nullptr, &rate, &spkMode, &spkCh) == 0) {
            LogMsg("[FMOD] Active driver[0]: '%s' (%d Hz, %d ch, mode=%d)", drvName, rate, spkCh, spkMode);
        }
    }
    return res;
}

static int Hook_FMOD_System_Update(void* self) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    int res = g_origFmodUpdate(self);
    QueryPerformanceCounter(&t1);
    double dtMs = (g_qpcFreq.QuadPart > 0) ? ((double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)g_qpcFreq.QuadPart) : 0.0;
    if (dtMs > 12.0) {
        LogMsg("[STALL] FMOD::System::update took %.2f ms on Main Thread (res=%d)", dtMs, res);
    }
    return res;
}

static void InstallHooks() {
    HMODULE hExe = GetModuleHandleW(nullptr);
    g_hFmod = GetModuleHandleW(L"fmod.dll");
    GetModuleRange(g_hFmod, g_fmodBase, g_fmodSize);

    LogMsg("=== MCBE LE Audio Fix v1.0.0 loaded ===");
    LogMsg("Config: DspBuf=%ux%d, WasapiBuf=%dms, FixMask=%d, MMCSS=%d, WaitTimeout=%lums, FilterCap=%d",
           g_cfg.dspBufferLen, g_cfg.dspNumBuffers, g_cfg.wasapiBufferMs,
           g_cfg.fixChannelMask, g_cfg.enableMmcss, g_cfg.waitTimeoutMs, g_cfg.filterCaptureNotifications);
    LogMsg("Modules: exe=%p, fmod.dll=%p (size=0x%zX)", (void*)hExe, (void*)g_hFmod, g_fmodSize);

    if (g_hFmod) {
        g_fmodSetDspBuf = (FnFmodSetDSPBufferSize)(void*)GetProcAddress(g_hFmod, "?setDSPBufferSize@System@FMOD@@QEAA?AW4FMOD_RESULT@@IH@Z");
        if (!g_fmodSetDspBuf)
            g_fmodSetDspBuf = (FnFmodSetDSPBufferSize)(void*)GetProcAddress(g_hFmod, "FMOD_System_SetDSPBufferSize");

        g_fmodGetDrvInfo = (FnFmodGetDriverInfo)(void*)GetProcAddress(g_hFmod, "?getDriverInfo@System@FMOD@@QEAA?AW4FMOD_RESULT@@HPEADHPEAUFMOD_GUID@@PEAHPEAW4FMOD_SPEAKERMODE@@2@Z");
        if (!g_fmodGetDrvInfo)
            g_fmodGetDrvInfo = (FnFmodGetDriverInfo)(void*)GetProcAddress(g_hFmod, "FMOD_System_GetDriverInfo");

        bool h1 = HookModuleIAT(g_hFmod, nullptr, "CoCreateInstance", (void*)Hook_CoCreateInstance, (void**)&g_origCoCreate);
        bool h2 = HookModuleIAT(g_hFmod, nullptr, "WaitForMultipleObjects", (void*)Hook_WaitForMultipleObjects, (void**)&g_origWFMO);
        LogMsg("[IAT fmod.dll] CoCreateInstance=%d, WaitForMultipleObjects=%d", h1 ? 1 : 0, h2 ? 1 : 0);
    }
    if (hExe) {
        bool h3 = HookModuleIAT(hExe, "fmod.dll", "?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z", (void*)Hook_FMOD_System_Init, (void**)&g_origFmodInit);
        bool h4 = HookModuleIAT(hExe, "fmod.dll", "?update@System@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", (void*)Hook_FMOD_System_Update, (void**)&g_origFmodUpdate);
        LogMsg("[IAT Minecraft.Windows.exe] FMOD::System::init=%d, FMOD::System::update=%d", h3 ? 1 : 0, h4 ? 1 : 0);
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        QueryPerformanceFrequency(&g_qpcFreq);
        QueryPerformanceCounter(&g_qpcStart);
        InitializeCriticalSection(&g_logCs);
        InitializeCriticalSection(&g_hookCs);
        g_mmcssTlsSlot = TlsAlloc();
        InitModDir(hModule);
        LoadIniConfig();
        InstallHooks();
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_mmcssTlsSlot != TLS_OUT_OF_INDEXES) {
            TlsFree(g_mmcssTlsSlot);
            g_mmcssTlsSlot = TLS_OUT_OF_INDEXES;
        }
        if (g_logFile != INVALID_HANDLE_VALUE) {
            CloseHandle(g_logFile);
            g_logFile = INVALID_HANDLE_VALUE;
        }
    }
    return TRUE;
}
