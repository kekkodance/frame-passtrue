/*
 * d3d11.dll (frame-passtrue proxy) - Windows PC in-memory D3D11 shader interceptor
 *
 * Scoped strictly to SteamVR's `vrcompositor.exe` and `vrserver.exe` (driver_vrlink.dll).
 * All other processes receive pure transparent forwarding to System32\d3d11.dll.
 *
 * Hooks ID3D11Device::CreatePixelShader via vtable patching (leaving the raw ID3D11Device*
 * pointer untouched so DXGI, ID3D11Device5, and NVENC work natively).
 * Structurally verifies every target shader's DXBC RDEF before compiling and substituting
 * patched bytecode via System32\d3dcompiler_47.dll. Fails open to Valve's unmodified
 * bytecode on any ABI mismatch, compiler error, or kill-switch.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dxbc_verify.h"
#include "shader_patch.h"

#include "../../version.h"

/* Exported ownership marker read by install/status/uninstall scripts */
__declspec(dllexport)
const char frame_passtrue_marker[] = "frame-passtrue-d3d11-proxy:" PASSTRUE_BUILD_STR;

/* ---- System32 d3d11.dll forwarding table ---- */
#define NUM_FWD_EXPORTS 49

static const char *const kFwdNames[NUM_FWD_EXPORTS] = {
    "D3D11CreateDeviceForD3D12",
    "D3DKMTCloseAdapter",
    "D3DKMTDestroyAllocation",
    "D3DKMTDestroyContext",
    "D3DKMTDestroyDevice",
    "D3DKMTDestroySynchronizationObject",
    "D3DKMTPresent",
    "D3DKMTQueryAdapterInfo",
    "D3DKMTSetDisplayPrivateDriverFormat",
    "D3DKMTSignalSynchronizationObject",
    "D3DKMTUnlock",
    "D3DKMTWaitForSynchronizationObject",
    "EnableFeatureLevelUpgrade",
    "OpenAdapter10",
    "OpenAdapter10_2",
    "CreateDirect3D11DeviceFromDXGIDevice",
    "CreateDirect3D11SurfaceFromDXGISurface",
    "D3D11CoreCreateDevice",
    "D3D11CoreCreateLayeredDevice",
    "D3D11CoreGetLayeredDeviceSize",
    "D3D11CoreRegisterLayers",
    "D3D11On12CreateDevice",
    "D3DKMTCreateAllocation",
    "D3DKMTCreateContext",
    "D3DKMTCreateDevice",
    "D3DKMTCreateSynchronizationObject",
    "D3DKMTEscape",
    "D3DKMTGetContextSchedulingPriority",
    "D3DKMTGetDeviceState",
    "D3DKMTGetDisplayModeList",
    "D3DKMTGetMultisampleMethodList",
    "D3DKMTGetRuntimeData",
    "D3DKMTGetSharedPrimaryHandle",
    "D3DKMTLock",
    "D3DKMTOpenAdapterFromHdc",
    "D3DKMTOpenResource",
    "D3DKMTQueryAllocationResidency",
    "D3DKMTQueryResourceInfo",
    "D3DKMTRender",
    "D3DKMTSetAllocationPriority",
    "D3DKMTSetContextSchedulingPriority",
    "D3DKMTSetDisplayMode",
    "D3DKMTSetGammaRamp",
    "D3DKMTSetVidPnSourceOwner",
    "D3DKMTWaitForVerticalBlankEvent",
    "D3DPerformance_BeginEvent",
    "D3DPerformance_EndEvent",
    "D3DPerformance_GetStatus",
    "D3DPerformance_SetMarker",
};

void *g_d3d11_procs[NUM_FWD_EXPORTS] = {0};

static INIT_ONCE g_real_d3d11_once = INIT_ONCE_STATIC_INIT;
static HMODULE g_real_d3d11 = NULL;
static PFN_D3D11_CREATE_DEVICE g_real_create_device = NULL;
static PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN g_real_create_device_sc = NULL;

static BOOL CALLBACK init_real_d3d11_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    wchar_t sys_dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (n == 0 || n + 12 >= MAX_PATH) return TRUE;
    wchar_t path[MAX_PATH];
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\d3d11.dll", sys_dir);
    g_real_d3d11 = LoadLibraryW(path);
    if (g_real_d3d11) {
        g_real_create_device = (PFN_D3D11_CREATE_DEVICE)GetProcAddress(g_real_d3d11, "D3D11CreateDevice");
        g_real_create_device_sc = (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(g_real_d3d11, "D3D11CreateDeviceAndSwapChain");
        for (int i = 0; i < NUM_FWD_EXPORTS; i++) {
            g_d3d11_procs[i] = (void *)GetProcAddress(g_real_d3d11, kFwdNames[i]);
        }
    }
    return TRUE;
}

static void ensure_real_d3d11(void) {
    InitOnceExecuteOnce(&g_real_d3d11_once, init_real_d3d11_cb, NULL, NULL);
}

/* Called from d3d11_thunks.asm slow path */
void *pt_resolve_d3d11_export(uint32_t idx) {
    ensure_real_d3d11();
    if (idx >= NUM_FWD_EXPORTS) return NULL;
    return g_d3d11_procs[idx];
}

/* ---- Process role, kill-switch config, and runtime state reporting ---- */
static INIT_ONCE g_role_once = INIT_ONCE_STATIC_INIT;
static pt_proc_role_t g_role = PT_PROC_OTHER;
static int g_enabled = 1;
static wchar_t g_state_dir[MAX_PATH] = {0};
static wchar_t g_steamvr_root[MAX_PATH] = {0};
/* Both processes keep the same manual-reset event alive for the VR session.
 * The OS releases it when the last process exits. */
static HANDLE g_stop_patching;

static HANDLE open_session_event(void) {
    /* Scope the signal to this SteamVR directory, including for isolated tests. */
    wchar_t name[MAX_PATH];
    static const wchar_t prefix[] = L"Local\\frame-passtrue-stop:";
    if (!g_steamvr_root[0] ||
        _snwprintf_s(name, MAX_PATH, _TRUNCATE, L"%ls%ls", prefix, g_steamvr_root) < 0)
        return NULL;
    wchar_t *root = name + wcslen(prefix);
    for (wchar_t *p = root; *p; ++p) if (*p == L'\\') *p = L'/';
    _wcslwr_s(root, MAX_PATH - wcslen(prefix));
    return CreateEventW(NULL, TRUE, FALSE, name);
}

static int read_config_enabled(const wchar_t *dir) {
    wchar_t env_val[16];
    DWORD en = GetEnvironmentVariableW(L"DISABLE_FRAME_PASSTRUE", env_val, 16);
    if (en >= 16 || (en > 0 && wcscmp(env_val, L"0") != 0)) return 0;

    wchar_t cfg_path[MAX_PATH];
    _snwprintf_s(cfg_path, MAX_PATH, _TRUNCATE, L"%s\\config.ini", dir);
    FILE *f = NULL;
    if (_wfopen_s(&f, cfg_path, L"r") != 0 || !f) return 1;
    char line[128];
    int enabled = 1;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "enabled=", 8) == 0) {
            enabled = (line[8] != '0');
        }
    }
    fclose(f);
    return enabled;
}

static BOOL CALLBACK init_role_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    wchar_t exe_path[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        const wchar_t *base = wcsrchr(exe_path, L'\\');
        base = base ? (base + 1) : exe_path;
        if (_wcsicmp(base, L"vrcompositor.exe") == 0) {
            g_role = PT_PROC_VRCOMPOSITOR;
        } else if (_wcsicmp(base, L"vrserver.exe") == 0) {
            g_role = PT_PROC_VRSERVER;
        }
    }

    if (g_role != PT_PROC_OTHER) {
        wchar_t *end = exe_path + len;
        for (int i = 0; i < 3 && end; ++i) {
            end = wcsrchr(exe_path, L'\\');
            if (end) *end = 0;
        }
        if (end) wcscpy_s(g_steamvr_root, MAX_PATH, exe_path);
        g_stop_patching = open_session_event();
        wchar_t local_app[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
        if (n > 0 && n + 48 < MAX_PATH) {
            _snwprintf_s(g_state_dir, MAX_PATH, _TRUNCATE, L"%s\\frame-passtrue", local_app);
            CreateDirectoryW(g_state_dir, NULL);
            g_enabled = read_config_enabled(g_state_dir);
        } else g_enabled = 0;
        if (!g_stop_patching) g_enabled = 0;
        if (!g_enabled && g_stop_patching) SetEvent(g_stop_patching);
    }
    return TRUE;
}

static void ensure_role(void) {
    InitOnceExecuteOnce(&g_role_once, init_role_cb, NULL, NULL);
}

/* ---- Runtime telemetry state ---- */
static SRWLOCK g_state_lock = SRWLOCK_INIT;
static uint32_t g_patched_mask = 0;
static uint32_t g_patched_count = 0;
static uint32_t g_fallback_count = 0;
static volatile LONG g_abi_failed = 0;
static char g_last_note[192] = "loaded";

static void write_state_locked(void) {
    if (g_state_dir[0] == L'\0' || g_role == PT_PROC_OTHER) return;
    const wchar_t *fname = (g_role == PT_PROC_VRCOMPOSITOR) ? L"vrcompositor.state" : L"vrserver.state";
    wchar_t tmp_path[MAX_PATH];
    wchar_t dst_path[MAX_PATH];
    _snwprintf_s(tmp_path, MAX_PATH, _TRUNCATE, L"%s\\%s.%lu.tmp", g_state_dir, fname, (unsigned long)GetCurrentProcessId());
    _snwprintf_s(dst_path, MAX_PATH, _TRUNCATE, L"%s\\%s", g_state_dir, fname);

    FILE *f = NULL;
    if (_wfopen_s(&f, tmp_path, L"w") != 0 || !f) return;
    fprintf(f,
            "version=%s\n"
            "role=%s\n"
            "pid=%lu\n"
            "enabled=%d\n"
            "abi_failed=%d\n"
            "updated=%lld\n"
            "patched_count=%u\n"
            "patched_mask=0x%03x\n"
            "fallback_count=%u\n"
            "last_note=%s\n",
            PASSTRUE_BUILD_STR,
            (g_role == PT_PROC_VRCOMPOSITOR) ? "vrcompositor" : "vrserver",
            (unsigned long)GetCurrentProcessId(),
            g_enabled,
            (int)InterlockedCompareExchange(&g_abi_failed, 0, 0),
            (long long)time(NULL),
            g_patched_count,
            g_patched_mask,
            g_fallback_count,
            g_last_note);
    fclose(f);
    MoveFileExW(tmp_path, dst_path, MOVEFILE_REPLACE_EXISTING);
}

static void stop_patching_locked(void) {
    InterlockedExchange(&g_abi_failed, 1);
    if (g_stop_patching) SetEvent(g_stop_patching);
    g_fallback_count++;
}

static int matching_proxy_files(void) {
    wchar_t path[MAX_PATH + 64];
    FILE *a = NULL, *b = NULL;
    _snwprintf_s(path, MAX_PATH + 64, _TRUNCATE, L"%ls\\bin\\win64\\d3d11.dll", g_steamvr_root);
    if (_wfopen_s(&a, path, L"rb") != 0) return 0;
    _snwprintf_s(path, MAX_PATH + 64, _TRUNCATE, L"%ls\\drivers\\vrlink\\bin\\win64\\d3d11.dll", g_steamvr_root);
    int same = 0;
    if (_wfopen_s(&b, path, L"rb") == 0) {
        unsigned char left[4096], right[4096];
        for (;;) {
            size_t n = fread(left, 1, sizeof(left), a);
            if (fread(right, 1, sizeof(right), b) != n || memcmp(left, right, n)) break;
            if (!n) { same = feof(a) && feof(b); break; }
        }
        fclose(b);
    }
    fclose(a);
    return same;
}

static INIT_ONCE g_prepare_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK prepare_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    char reason[160] = "missing or mismatched SteamVR proxy DLLs";
    if (!g_steamvr_root[0] || !matching_proxy_files() ||
        !pt_prepare_shader_set(g_steamvr_root, reason, sizeof(reason))) {
        AcquireSRWLockExclusive(&g_state_lock);
        stop_patching_locked();
        snprintf(g_last_note, sizeof(g_last_note), "preflight failed: %s", reason);
        write_state_locked();
        ReleaseSRWLockExclusive(&g_state_lock);
    }
    return TRUE;
}

/* ---- ID3D11Device::CreatePixelShader vtable hook ---- */
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreatePixelShader)(
    ID3D11Device *This,
    const void *pShaderBytecode,
    SIZE_T BytecodeLength,
    ID3D11ClassLinkage *pClassLinkage,
    ID3D11PixelShader **ppPixelShader
);

/* Track up to 8 distinct ID3D11Device vtables (D3D11 runtime typically uses 1-2) */
typedef struct {
    void **vtable;
    PFN_CreatePixelShader orig_fn;
} vtable_hook_t;

#define MAX_VTABLE_HOOKS 8
static SRWLOCK g_hook_lock = SRWLOCK_INIT;
static vtable_hook_t g_vtable_hooks[MAX_VTABLE_HOOKS];

/* Verify CreatePixelShader slot offset at compile time against Windows SDK d3d11.h */
#define CREATE_PS_SLOT (offsetof(ID3D11DeviceVtbl, CreatePixelShader) / sizeof(void *))

static PFN_CreatePixelShader lookup_orig_create_ps(ID3D11Device *dev) {
    void **vtbl = *(void ***)dev;
    PFN_CreatePixelShader fn = NULL;
    AcquireSRWLockShared(&g_hook_lock);
    for (int i = 0; i < MAX_VTABLE_HOOKS; i++) {
        if (g_vtable_hooks[i].vtable == vtbl) {
            fn = g_vtable_hooks[i].orig_fn;
            break;
        }
    }
    ReleaseSRWLockShared(&g_hook_lock);
    return fn;
}

static HRESULT STDMETHODCALLTYPE hooked_CreatePixelShader(
    ID3D11Device *This,
    const void *pShaderBytecode,
    SIZE_T BytecodeLength,
    ID3D11ClassLinkage *pClassLinkage,
    ID3D11PixelShader **ppPixelShader
) {
    PFN_CreatePixelShader orig = lookup_orig_create_ps(This);
    if (!orig) return E_FAIL;

    if (!g_enabled || InterlockedCompareExchange(&g_abi_failed, 0, 0) || pClassLinkage != NULL ||
        !pShaderBytecode || BytecodeLength < 32) {
        return orig(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader);
    }

    pt_pc_shader_id_t sid = PT_PC_SHADER_NONE;
    char reason[192] = {0};
    pt_verify_status_t vst = pt_verify_dxbc_shader(
        g_role,
        (const uint8_t *)pShaderBytecode,
        (size_t)BytecodeLength,
        &sid,
        reason,
        sizeof(reason)
    );

    if (vst == PT_VERIFY_MATCH && sid != PT_PC_SHADER_NONE) {
        InitOnceExecuteOnce(&g_prepare_once, prepare_cb, NULL, NULL);
        if (WaitForSingleObject(g_stop_patching, 0) != WAIT_TIMEOUT) {
            AcquireSRWLockExclusive(&g_state_lock);
            if (!g_abi_failed) {
                stop_patching_locked();
                snprintf(g_last_note, sizeof(g_last_note), "peer disabled patching; restart SteamVR");
                write_state_locked();
            }
            ReleaseSRWLockExclusive(&g_state_lock);
            return orig(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader);
        }
        const uint8_t *patched = NULL;
        size_t patched_len = 0;
        char cerr[192] = {0};
        if (pt_get_patched_shader_dxbc(sid, &patched, &patched_len, cerr, sizeof(cerr)) &&
            patched && patched_len > 0) {
            HRESULT hr = orig(This, patched, (SIZE_T)patched_len, pClassLinkage, ppPixelShader);
            if (SUCCEEDED(hr)) {
                AcquireSRWLockExclusive(&g_state_lock);
                g_patched_mask |= (1u << (unsigned)sid);
                g_patched_count++;
                if (!g_abi_failed)
                    snprintf(g_last_note, sizeof(g_last_note), "patched %s", pt_pc_shader_name(sid));
                write_state_locked();
                ReleaseSRWLockExclusive(&g_state_lock);
                return hr;
            }
            /* D3D11 rejected patched shader -> fail open to Valve's original bytecode */
            AcquireSRWLockExclusive(&g_state_lock);
            stop_patching_locked();
            snprintf(g_last_note, sizeof(g_last_note), "D3D11 rejected %s (0x%08lx), fell back to stock",
                     pt_pc_shader_name(sid), (unsigned long)hr);
            write_state_locked();
            ReleaseSRWLockExclusive(&g_state_lock);
            return orig(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader);
        }

        /* Compiler unavailable/error -> fail open */
        AcquireSRWLockExclusive(&g_state_lock);
        stop_patching_locked();
        snprintf(g_last_note, sizeof(g_last_note), "compile fallback (%s): %.120s",
                 pt_pc_shader_name(sid), cerr);
        write_state_locked();
        ReleaseSRWLockExclusive(&g_state_lock);
        return orig(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader);
    }

    if (vst == PT_VERIFY_ABI_MISMATCH) {
        /* Target shader ABI changed in a SteamVR update -> fail open & disable patching for this session */
        AcquireSRWLockExclusive(&g_state_lock);
        stop_patching_locked();
        snprintf(g_last_note, sizeof(g_last_note), "ABI mismatch (fail-open): %.140s", reason);
        write_state_locked();
        ReleaseSRWLockExclusive(&g_state_lock);
    }

    return orig(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader);
}

static void hook_device_vtable(ID3D11Device *dev) {
    if (!dev || g_role == PT_PROC_OTHER || !g_enabled) return;
    void **vtbl = *(void ***)dev;
    if (!vtbl) return;

    AcquireSRWLockExclusive(&g_hook_lock);
    for (int i = 0; i < MAX_VTABLE_HOOKS; i++) {
        if (g_vtable_hooks[i].vtable == vtbl) {
            ReleaseSRWLockExclusive(&g_hook_lock);
            return;
        }
    }
    int slot = -1;
    for (int i = 0; i < MAX_VTABLE_HOOKS; i++) {
        if (g_vtable_hooks[i].vtable == NULL) {
            slot = i;
            break;
        }
    }
    int installed = 0;
    if (slot >= 0) {
        void **entry = &vtbl[CREATE_PS_SLOT];
        if (*entry != (void *)hooked_CreatePixelShader) {
            DWORD old_prot = 0;
            if (VirtualProtect(entry, sizeof(void *), PAGE_READWRITE, &old_prot)) {
                g_vtable_hooks[slot].vtable = vtbl;
                g_vtable_hooks[slot].orig_fn = (PFN_CreatePixelShader)(*entry);
                InterlockedExchangePointer(entry, (void *)hooked_CreatePixelShader);
                VirtualProtect(entry, sizeof(void *), old_prot, &old_prot);
                installed = 1;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_hook_lock);

    AcquireSRWLockExclusive(&g_state_lock);
    if (!installed) {
        stop_patching_locked();
        snprintf(g_last_note, sizeof(g_last_note), "device hook unavailable; restart SteamVR");
    } else if (!g_abi_failed) {
        snprintf(g_last_note, sizeof(g_last_note), "hooked ID3D11Device::CreatePixelShader");
    }
    write_state_locked();
    ReleaseSRWLockExclusive(&g_state_lock);
}

/* ---- Hooked D3D11 entry points ---- */

HRESULT WINAPI pt_D3D11CreateDevice(
    IDXGIAdapter *pAdapter,
    D3D_DRIVER_TYPE DriverType,
    HMODULE Software,
    UINT Flags,
    const D3D_FEATURE_LEVEL *pFeatureLevels,
    UINT FeatureLevels,
    UINT SDKVersion,
    ID3D11Device **ppDevice,
    D3D_FEATURE_LEVEL *pFeatureLevel,
    ID3D11DeviceContext **ppImmediateContext
) {
    ensure_real_d3d11();
    ensure_role();
    if (!g_real_create_device) return E_FAIL;

    HRESULT hr = g_real_create_device(
        pAdapter, DriverType, Software, Flags,
        pFeatureLevels, FeatureLevels, SDKVersion,
        ppDevice, pFeatureLevel, ppImmediateContext
    );
    if (SUCCEEDED(hr) && ppDevice && *ppDevice) {
        hook_device_vtable(*ppDevice);
    }
    return hr;
}

HRESULT WINAPI pt_D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter *pAdapter,
    D3D_DRIVER_TYPE DriverType,
    HMODULE Software,
    UINT Flags,
    const D3D_FEATURE_LEVEL *pFeatureLevels,
    UINT FeatureLevels,
    UINT SDKVersion,
    const DXGI_SWAP_CHAIN_DESC *pSwapChainDesc,
    IDXGISwapChain **ppSwapChain,
    ID3D11Device **ppDevice,
    D3D_FEATURE_LEVEL *pFeatureLevel,
    ID3D11DeviceContext **ppImmediateContext
) {
    ensure_real_d3d11();
    ensure_role();
    if (!g_real_create_device_sc) return E_FAIL;

    HRESULT hr = g_real_create_device_sc(
        pAdapter, DriverType, Software, Flags,
        pFeatureLevels, FeatureLevels, SDKVersion,
        pSwapChainDesc, ppSwapChain,
        ppDevice, pFeatureLevel, ppImmediateContext
    );
    if (SUCCEEDED(hr) && ppDevice && *ppDevice) {
        hook_device_vtable(*ppDevice);
    }
    return hr;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}
