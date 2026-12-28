#ifndef PASSTRUE_SHADER_PATCH_H
#define PASSTRUE_SHADER_PATCH_H

#include "dxbc_verify.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Returns a cached compiled DXBC pixel shader bytecode buffer for the given
 * verified shader ID (compiled dynamically via System32\d3dcompiler_47.dll).
 * Returned pointer is owned by the cache and valid for process lifetime.
 * Returns 1 on success, 0 on failure (caller must fail open to stock).
 */
int pt_get_patched_shader_dxbc(
    pt_pc_shader_id_t id,
    const uint8_t **out_bytes,
    size_t *out_len,
    char *err_buf,
    size_t err_buf_size
);

/* Verify the compositor and encoder as one set before replacing either. */
int pt_prepare_shader_set(const wchar_t *root, char *reason, size_t reason_size);

#ifdef __cplusplus
}
#endif

#endif /* PASSTRUE_SHADER_PATCH_H */
