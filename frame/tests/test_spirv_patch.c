#include "../src/spirv_patch.h"

#ifdef NDEBUG
#error "These tests require assertions enabled"
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t *read_spv(const char *path, size_t *out_words) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || (sz % 4) != 0) {
        fclose(f);
        return NULL;
    }
    uint32_t *buf = (uint32_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_words = (size_t)sz / 4;
    return buf;
}

static int write_spv(const char *path, const uint32_t *words, size_t count) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t written = fwrite(words, sizeof(uint32_t), count, f);
    fclose(f);
    return written == count;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <spv_dir> <out_dir>\n", argv[0]);
        return 2;
    }
    const char *spv_dir = argv[1];
    const char *out_dir = argv[2];

    struct {
        const char *name;
        passtrue_spv_status_t expect_status;
        passtrue_shader_kind_t expect_kind;
    } cases[] = {
        { "distort_ps_achromatic_se2_ck.spv",    PASSTRUE_SPV_PATCHED,  PASSTRUE_SHADER_DISTORT_CK },
        { "distort_ps_achromatic_se2_ck_dr.spv", PASSTRUE_SPV_PATCHED,  PASSTRUE_SHADER_DISTORT_CK },
        { "fsharp_vr_se2_ck_ps.spv",             PASSTRUE_SPV_PATCHED,  PASSTRUE_SHADER_FSHARP_CK  },
        { "distort_ps_achromatic_se2.spv",       PASSTRUE_SPV_NO_MATCH, PASSTRUE_SHADER_NONE       },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char in_path[512];
        snprintf(in_path, sizeof(in_path), "%s/%s", spv_dir, cases[i].name);
        size_t wc = 0;
        uint32_t *words = read_spv(in_path, &wc);
        if (!words) {
            fprintf(stderr, "FAIL: could not read %s\n", in_path);
            return 1;
        }

        uint32_t *out = NULL;
        size_t out_wc = 0;
        passtrue_shader_kind_t kind = PASSTRUE_SHADER_NONE;
        char reason[128] = {0};

        passtrue_spv_status_t st = passtrue_patch_spirv(words, wc, &out, &out_wc, &kind, reason, sizeof(reason));
        printf("[test] %-38s -> status=%d kind=%d words=%zu->%zu (%s)\n",
               cases[i].name, (int)st, (int)kind, wc, out_wc, reason);

        assert(st == cases[i].expect_status);
        assert(kind == cases[i].expect_kind);

        if (st == PASSTRUE_SPV_PATCHED) {
            assert(out != NULL && out_wc > wc);
            assert(passtrue_validate_spirv_basic(out, out_wc) == 1);

            char out_path[512];
            snprintf(out_path, sizeof(out_path), "%s/%s", out_dir, cases[i].name);
            assert(write_spv(out_path, out, out_wc));

            /* Also test PhysicalStorageBuffer probe instrumentation for distort_ck shaders */
            if (kind == PASSTRUE_SHADER_DISTORT_CK) {
                uint32_t *pout = NULL;
                size_t pwc = 0;
                passtrue_shader_kind_t pkind = PASSTRUE_SHADER_NONE;
                passtrue_spv_status_t pst = passtrue_patch_spirv_ex(
                    words, wc, 0x0000000123456780ULL, &pout, &pwc, &pkind, reason, sizeof(reason)
                );
                printf("[probe] %-37s -> status=%d kind=%d words=%zu->%zu (%s)\n",
                       cases[i].name, (int)pst, (int)pkind, wc, pwc, reason);
                assert(pst == PASSTRUE_SPV_PATCHED && pkind == PASSTRUE_SHADER_DISTORT_CK);
                assert(pout != NULL && pwc > out_wc);
                assert(passtrue_validate_spirv_basic(pout, pwc) == 1);
                snprintf(out_path, sizeof(out_path), "%s/probe_%s", out_dir, cases[i].name);
                assert(write_spv(out_path, pout, pwc));
                free(pout);
            }

            /* Test fail-open #1: corrupt binding 6 -> binding 99 */
            uint32_t *mut = (uint32_t *)malloc(wc * sizeof(uint32_t));
            memcpy(mut, words, wc * sizeof(uint32_t));
            size_t p = 5;
            while (p < wc) {
                uint16_t inst_wc = (uint16_t)(mut[p] >> 16);
                uint16_t op = (uint16_t)(mut[p] & 0xffffu);
                if (op == 71 && inst_wc == 4 && mut[p + 2] == 33 && mut[p + 3] == 6) {
                    mut[p + 3] = 99;
                }
                p += inst_wc;
            }
            uint32_t *mut_out = NULL;
            size_t mut_wc = 0;
            passtrue_shader_kind_t mut_kind = PASSTRUE_SHADER_NONE;
            passtrue_spv_status_t mut_st = passtrue_patch_spirv(mut, wc, &mut_out, &mut_wc, &mut_kind, reason, sizeof(reason));
            printf("[mut1] %-38s (binding 6->99) -> status=%d (%s)\n", cases[i].name, (int)mut_st, reason);
            assert(mut_st == PASSTRUE_SPV_NO_MATCH && mut_out == NULL);
            free(mut);

            /* Test fail-open #2: break the expected OpDot -> must fail open */
            mut = (uint32_t *)malloc(wc * sizeof(uint32_t));
            memcpy(mut, words, wc * sizeof(uint32_t));
            p = 5;
            while (p < wc) {
                uint16_t inst_wc = (uint16_t)(mut[p] >> 16);
                uint16_t op = (uint16_t)(mut[p] & 0xffffu);
                if (op == 148) { /* OpDot -> OpFMul-like bogus mismatch */
                    mut[p] = ((uint32_t)inst_wc << 16) | 133u;
                    break;
                }
                p += inst_wc;
            }
            mut_out = NULL;
            mut_wc = 0;
            mut_st = passtrue_patch_spirv(mut, wc, &mut_out, &mut_wc, &mut_kind, reason, sizeof(reason));
            printf("[mut2] %-38s (broken OpDot)  -> status=%d (%s)\n", cases[i].name, (int)mut_st, reason);
            assert(mut_st == PASSTRUE_SPV_FALLBACK_ABI && mut_out == NULL);
            free(mut);

            free(out);
        } else {
            assert(out == NULL);
        }
        free(words);
    }

    /* Test fail-open #3: truncated / garbage input */
    uint32_t junk[4] = { 0xdeadbeefu, 1, 2, 3 };
    uint32_t *jout = NULL;
    size_t jwc = 0;
    assert(passtrue_patch_spirv(junk, 4, &jout, &jwc, NULL, NULL, 0) == PASSTRUE_SPV_ERR_INVALID);
    assert(jout == NULL);

    printf("ALL SPIR-V PATCH TESTS PASSED\n");
    return 0;
}
