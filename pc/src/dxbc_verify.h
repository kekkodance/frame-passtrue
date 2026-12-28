#ifndef PASSTRUE_DXBC_VERIFY_H
#define PASSTRUE_DXBC_VERIFY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PT_PC_SHADER_NONE = 0,
    /* vrcompositor.exe */
    PT_PC_SHADER_STREAM_VIEW_INSET = 1,
    PT_PC_SHADER_RESOLVE_4X = 2,
    PT_PC_SHADER_RESAMPLE_LANCZOS3_Y = 3,
    /* vrserver.exe (driver_vrlink.dll) */
    PT_PC_SHADER_COPY_VIEW = 4,
    PT_PC_SHADER_COPY_VIEW_CAS = 5,
    PT_PC_SHADER_ENCODE_CHROMA = 6,
    PT_PC_SHADER_ENCODE_Y = 7,
    PT_PC_SHADER_ENCODE_LEGACY_CHROMA = 8,
    PT_PC_SHADER_ENCODE_LEGACY_Y = 9,
} pt_pc_shader_id_t;

typedef enum {
    PT_PROC_OTHER = 0,
    PT_PROC_VRCOMPOSITOR = 1,
    PT_PROC_VRSERVER = 2,
} pt_proc_role_t;

typedef enum {
    PT_VERIFY_NO_MATCH = 0,      /* Unrelated shader -> pass stock through */
    PT_VERIFY_MATCH = 1,         /* Structurally verified target shader */
    PT_VERIFY_ABI_MISMATCH = -1, /* Target shader detected by name/binding, but layout/offset changed -> fail open! */
} pt_verify_status_t;

/*
 * Structurally identifies and ABI-verifies a DXBC pixel shader bytecode
 * buffer by parsing its RDEF (cbuffer variable names, byte offsets, sizes,
 * USED flags, texture bindings), ISGN/OSGN, and shader model (ps_5_0).
 *
 * Scoped by process role so vrcompositor never matches vrlink shaders and
 * vice versa.
 */
pt_verify_status_t pt_verify_dxbc_shader(
    pt_proc_role_t role,
    const uint8_t *bytecode,
    size_t bytecode_len,
    pt_pc_shader_id_t *out_id,
    char *reason_buf,
    size_t reason_buf_size
);

const char *pt_pc_shader_name(pt_pc_shader_id_t id);

#ifdef __cplusplus
}
#endif

#endif /* PASSTRUE_DXBC_VERIFY_H */
