; d3d11_thunks.asm - Loader-lock-safe x64 tail-jump forwarders for all non-hooked d3d11.dll exports.
; Fast path: if g_d3d11_procs[idx] != NULL, immediate indirect tail jump (zero registers modified).
; Slow path: preserves all volatile argument registers (rcx, rdx, r8, r9, xmm0-xmm3), resolves via
; pt_resolve_d3d11_export(idx), restores all argument registers, and tail-jumps to the real export.

EXTERN g_d3d11_procs:QWORD
EXTERN pt_resolve_d3d11_export:PROC

.code

; Common slow-path resolver: expects export index in r10, returns real function address in rax
; with all argument registers (rcx, rdx, r8, r9, xmm0-xmm3) preserved intact.
pt_thunk_slow PROC FRAME
    sub rsp, 88h              ; 16-byte aligned (entry rsp was 8 mod 16 -> now 0 mod 16): 20h shadow + 68h save
    .allocstack 88h
    .endprolog
    mov [rsp + 20h], rcx
    mov [rsp + 28h], rdx
    mov [rsp + 30h], r8
    mov [rsp + 38h], r9
    movaps [rsp + 40h], xmm0
    movaps [rsp + 50h], xmm1
    movaps [rsp + 60h], xmm2
    movaps [rsp + 70h], xmm3

    mov rcx, r10
    call pt_resolve_d3d11_export

    movaps xmm3, [rsp + 70h]
    movaps xmm2, [rsp + 60h]
    movaps xmm1, [rsp + 50h]
    movaps xmm0, [rsp + 40h]
    mov r9,  [rsp + 38h]
    mov r8,  [rsp + 30h]
    mov rdx, [rsp + 28h]
    mov rcx, [rsp + 20h]
    add rsp, 88h

    test rax, rax
    jz pt_thunk_fail
    jmp rax
pt_thunk_fail:
    mov eax, 80004001h        ; E_NOTIMPL
    ret
pt_thunk_slow ENDP

MAKE_THUNK MACRO name, idx
PUBLIC name
name PROC
    lea r11, g_d3d11_procs
    mov rax, [r11 + (idx * 8)]
    test rax, rax
    jz @F
    jmp rax
@@:
    mov r10d, idx
    jmp pt_thunk_slow
name ENDP
ENDM

MAKE_THUNK pt_fwd_D3D11CreateDeviceForD3D12,            0
MAKE_THUNK pt_fwd_D3DKMTCloseAdapter,                   1
MAKE_THUNK pt_fwd_D3DKMTDestroyAllocation,              2
MAKE_THUNK pt_fwd_D3DKMTDestroyContext,                 3
MAKE_THUNK pt_fwd_D3DKMTDestroyDevice,                  4
MAKE_THUNK pt_fwd_D3DKMTDestroySynchronizationObject,   5
MAKE_THUNK pt_fwd_D3DKMTPresent,                        6
MAKE_THUNK pt_fwd_D3DKMTQueryAdapterInfo,               7
MAKE_THUNK pt_fwd_D3DKMTSetDisplayPrivateDriverFormat,  8
MAKE_THUNK pt_fwd_D3DKMTSignalSynchronizationObject,    9
MAKE_THUNK pt_fwd_D3DKMTUnlock,                         10
MAKE_THUNK pt_fwd_D3DKMTWaitForSynchronizationObject,   11
MAKE_THUNK pt_fwd_EnableFeatureLevelUpgrade,            12
MAKE_THUNK pt_fwd_OpenAdapter10,                        13
MAKE_THUNK pt_fwd_OpenAdapter10_2,                      14
MAKE_THUNK pt_fwd_CreateDirect3D11DeviceFromDXGIDevice, 15
MAKE_THUNK pt_fwd_CreateDirect3D11SurfaceFromDXGISurface, 16
MAKE_THUNK pt_fwd_D3D11CoreCreateDevice,                17
MAKE_THUNK pt_fwd_D3D11CoreCreateLayeredDevice,         18
MAKE_THUNK pt_fwd_D3D11CoreGetLayeredDeviceSize,        19
MAKE_THUNK pt_fwd_D3D11CoreRegisterLayers,              20
MAKE_THUNK pt_fwd_D3D11On12CreateDevice,                21
MAKE_THUNK pt_fwd_D3DKMTCreateAllocation,               22
MAKE_THUNK pt_fwd_D3DKMTCreateContext,                  23
MAKE_THUNK pt_fwd_D3DKMTCreateDevice,                   24
MAKE_THUNK pt_fwd_D3DKMTCreateSynchronizationObject,    25
MAKE_THUNK pt_fwd_D3DKMTEscape,                         26
MAKE_THUNK pt_fwd_D3DKMTGetContextSchedulingPriority,   27
MAKE_THUNK pt_fwd_D3DKMTGetDeviceState,                 28
MAKE_THUNK pt_fwd_D3DKMTGetDisplayModeList,             29
MAKE_THUNK pt_fwd_D3DKMTGetMultisampleMethodList,       30
MAKE_THUNK pt_fwd_D3DKMTGetRuntimeData,                 31
MAKE_THUNK pt_fwd_D3DKMTGetSharedPrimaryHandle,         32
MAKE_THUNK pt_fwd_D3DKMTLock,                           33
MAKE_THUNK pt_fwd_D3DKMTOpenAdapterFromHdc,             34
MAKE_THUNK pt_fwd_D3DKMTOpenResource,                   35
MAKE_THUNK pt_fwd_D3DKMTQueryAllocationResidency,       36
MAKE_THUNK pt_fwd_D3DKMTQueryResourceInfo,              37
MAKE_THUNK pt_fwd_D3DKMTRender,                         38
MAKE_THUNK pt_fwd_D3DKMTSetAllocationPriority,          39
MAKE_THUNK pt_fwd_D3DKMTSetContextSchedulingPriority,   40
MAKE_THUNK pt_fwd_D3DKMTSetDisplayMode,                 41
MAKE_THUNK pt_fwd_D3DKMTSetGammaRamp,                   42
MAKE_THUNK pt_fwd_D3DKMTSetVidPnSourceOwner,            43
MAKE_THUNK pt_fwd_D3DKMTWaitForVerticalBlankEvent,      44
MAKE_THUNK pt_fwd_D3DPerformance_BeginEvent,            45
MAKE_THUNK pt_fwd_D3DPerformance_EndEvent,              46
MAKE_THUNK pt_fwd_D3DPerformance_GetStatus,             47
MAKE_THUNK pt_fwd_D3DPerformance_SetMarker,             48

END
