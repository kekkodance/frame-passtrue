#ifndef PASSTRUE_SPIRV_PATCH_H
#define PASSTRUE_SPIRV_PATCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PASSTRUE_SHADER_NONE = 0,
    PASSTRUE_SHADER_DISTORT_CK = 1,
    PASSTRUE_SHADER_FSHARP_CK = 2,
} passtrue_shader_kind_t;

typedef enum {
    PASSTRUE_SPV_NO_MATCH = 0,       /* Not one of the target _ck shaders (leave stock) */
    PASSTRUE_SPV_PATCHED = 1,        /* Verified & patched successfully */
    PASSTRUE_SPV_FALLBACK_ABI = -1,  /* Looks like a _ck shader, but structure/ABI changed -> fail open */
    PASSTRUE_SPV_ERR_INVALID = -2,   /* Corrupt/invalid SPIR-V or OOM -> fail open */
} passtrue_spv_status_t;

/*
 * Inspects a SPIR-V shader module. If it structurally matches Steam Frame's
 * distort_ps_achromatic_se2_ck[_dr] or fsharp_vr_se2_ck_ps shader, emits a
 * newly malloc()'d patched SPIR-V buffer in *out_words (word count in
 * *out_word_count) that:
 *   - Samples the top-right 16x16 in-band magic block at UV (0.997, 0.0015).
 *   - If magic block is absent (stock PC or Key Content MR game): jumps into
 *     Valve's 100% unmodified stock chroma-key blocks.
 *   - If magic block is present (frame-passtrue PC active): decodes out-of-gamut
 *     YUV passthrough (V - 1.1785*U > 0.70) with opaque-only 4:2:0
 *     edge reconstruction and zero desaturation/despill on any RGB color.
 *
 * On any non-match, structural mismatch, or validation error, returns
 * non-PATCHED and leaves *out_words = NULL so the caller fails open to stock.
 */
passtrue_spv_status_t passtrue_patch_spirv(
    const uint32_t *in_words,
    size_t in_word_count,
    uint32_t **out_words,
    size_t *out_word_count,
    passtrue_shader_kind_t *out_kind,
    char *reason_buf,
    size_t reason_buf_size
);

/*
 * Same as passtrue_patch_spirv, with an optional 64-bit Vulkan
 * PhysicalStorageBuffer GPU address for runtime PC-fix presence probing.
 * When probe_gpu_addr != 0, distort_ck writes 1u to word[0] when the PC magic
 * block is detected or 1u to word[1] when chroma-key is active without it.
 */
passtrue_spv_status_t passtrue_patch_spirv_ex(
    const uint32_t *in_words,
    size_t in_word_count,
    uint64_t probe_gpu_addr,
    uint32_t **out_words,
    size_t *out_word_count,
    passtrue_shader_kind_t *out_kind,
    char *reason_buf,
    size_t reason_buf_size
);

/* Lightweight structural validator for emitted SPIR-V word stream. */
int passtrue_validate_spirv_basic(const uint32_t *words, size_t word_count);

#ifdef __cplusplus
}
#endif

#endif /* PASSTRUE_SPIRV_PATCH_H */
