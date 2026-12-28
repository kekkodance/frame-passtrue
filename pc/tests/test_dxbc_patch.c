#include "../src/dxbc_verify.h"
#include "../src/shader_patch.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static void scan_dir_fxo(const char *dir, pt_proc_role_t role, int *total, int *matched, int *mismatched) {
    char pat[512];
    snprintf(pat, sizeof(pat), "%s\\*.fxo", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char p[512];
        snprintf(p, sizeof(p), "%s\\%s", dir, fd.cFileName);
        FILE *f = NULL;
        if (fopen_s(&f, p, "rb") != 0 || !f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz > 0) {
            uint8_t *buf = (uint8_t *)malloc((size_t)sz);
            if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) {
                pt_pc_shader_id_t sid = PT_PC_SHADER_NONE;
                char reason[192] = {0};
                pt_verify_status_t st = pt_verify_dxbc_shader(role, buf, (size_t)sz, &sid, reason, sizeof(reason));
                (*total)++;
                if (st == PT_VERIFY_MATCH) {
                    (*matched)++;
                    printf("  [corpus role=%d MATCH] %s -> %s\n", (int)role, fd.cFileName, pt_pc_shader_name(sid));
                } else if (st == PT_VERIFY_ABI_MISMATCH) {
                    (*mismatched)++;
                    fprintf(stderr, "  [corpus role=%d UNEXPECTED MISMATCH] %s: %s\n", (int)role, fd.cFileName, reason);
                }
            }
            free(buf);
        }
        fclose(f);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static uint8_t *read_file(const char *path, size_t *out_sz) {
    FILE *f = NULL;
    if (fopen_s(&f, path, "rb") != 0 || !f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *out_sz = (size_t)sz;
    return buf;
}

static int test_steamvr(int argc, char **argv) {
    const char *steamvr = (argc >= 2) ? argv[1] : "C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR";
    wchar_t root[1024];
    char note[192] = {0};
    CHECK(MultiByteToWideChar(CP_ACP, 0, steamvr, -1, root, 1024) > 0);
    CHECK(pt_prepare_shader_set(root, note, sizeof(note)));

    struct {
        pt_proc_role_t role;
        const char *rel;
        pt_verify_status_t expect_st;
        pt_pc_shader_id_t expect_id;
    } cases[] = {
        /* vrcompositor target shaders */
        { PT_PROC_VRCOMPOSITOR, "resources\\shaders\\d3d11\\stream_view_inset_ps.fxo",            PT_VERIFY_MATCH,    PT_PC_SHADER_STREAM_VIEW_INSET },
        { PT_PROC_VRCOMPOSITOR, "resources\\shaders\\d3d11\\stream_multi_view_resolve_4x_ps.fxo", PT_VERIFY_MATCH,    PT_PC_SHADER_RESOLVE_4X },
        { PT_PROC_VRCOMPOSITOR, "resources\\shaders\\d3d11\\resample_lanczos3_y_ps.fxo",          PT_VERIFY_MATCH,    PT_PC_SHADER_RESAMPLE_LANCZOS3_Y },
        /* vrcompositor non-targets (MUST NOT match!) */
        { PT_PROC_VRCOMPOSITOR, "resources\\shaders\\d3d11\\resample_lanczos3_x_ps.fxo",          PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
        { PT_PROC_VRCOMPOSITOR, "resources\\shaders\\d3d11\\stream_view_combine_ps.fxo",          PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
        { PT_PROC_VRCOMPOSITOR, "resources\\shaders\\d3d11\\distort_ps_achromatic_se2_ck.fxo",    PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
        /* vrserver / driver_vrlink target shaders */
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\genforencode_ps_copy_view.fxo",          PT_VERIFY_MATCH, PT_PC_SHADER_COPY_VIEW },
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\genforencode_ps_copy_view_cas.fxo",      PT_VERIFY_MATCH, PT_PC_SHADER_COPY_VIEW_CAS },
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\encode_rgb_to_yuv_ps_chroma.fxo",        PT_VERIFY_MATCH, PT_PC_SHADER_ENCODE_CHROMA },
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\encode_rgb_to_yuv_ps_y.fxo",             PT_VERIFY_MATCH, PT_PC_SHADER_ENCODE_Y },
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\encode_rgb_to_yuv_legacy_ps_chroma.fxo", PT_VERIFY_MATCH, PT_PC_SHADER_ENCODE_LEGACY_CHROMA },
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\encode_rgb_to_yuv_legacy_ps_y.fxo",      PT_VERIFY_MATCH, PT_PC_SHADER_ENCODE_LEGACY_Y },
        /* vrserver non-targets (MUST NOT match!) */
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\encode_rgb_to_yuv_ps_uv.fxo",            PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\clock_ps_chroma.fxo",                    PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\clock_ps_luma.fxo",                      PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
        { PT_PROC_VRSERVER, "drivers\\vrlink\\resources\\shaders\\d3d11\\encode_rgb_to_yuv_cs_uv.fxo",            PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
        /* Cross-role isolation */
        { PT_PROC_VRSERVER,     "resources\\shaders\\d3d11\\stream_view_inset_ps.fxo",                            PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
        { PT_PROC_VRCOMPOSITOR, "drivers\\vrlink\\resources\\shaders\\d3d11\\encode_rgb_to_yuv_ps_chroma.fxo",    PT_VERIFY_NO_MATCH, PT_PC_SHADER_NONE },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s\\%s", steamvr, cases[i].rel);
        size_t sz = 0;
        uint8_t *buf = read_file(path, &sz);
        if (!buf) {
            fprintf(stderr, "FAIL: missing %s\n", path);
            return 1;
        }
        pt_pc_shader_id_t sid = PT_PC_SHADER_NONE;
        char reason[192] = {0};
        pt_verify_status_t st = pt_verify_dxbc_shader(cases[i].role, buf, sz, &sid, reason, sizeof(reason));
        printf("[verify] %-45s -> st=%d id=%d (%s)\n", cases[i].rel, (int)st, (int)sid, reason);
        CHECK(st == cases[i].expect_st);
        CHECK(sid == cases[i].expect_id);

        if (st == PT_VERIFY_MATCH) {
            const uint8_t *out = NULL;
            size_t out_len = 0;
            char cerr[192] = {0};
            int ok = pt_get_patched_shader_dxbc(sid, &out, &out_len, cerr, sizeof(cerr));
            if (!ok) {
                fprintf(stderr, "FAIL compile %s: %s\n", pt_pc_shader_name(sid), cerr);
                return 1;
            }
            printf("  [compile] %-34s -> OK (%zu bytes DXBC)\n", pt_pc_shader_name(sid), out_len);
            CHECK(out != NULL && out_len > 64 && memcmp(out, "DXBC", 4) == 0);
        }

        if (sid == PT_PC_SHADER_ENCODE_CHROMA) {
            /* A new filter sharing the old layout must not select legacy. */
            const float taps[4] = {-9.f, -16.f, 32.f, 122.f};
            int changed = 0;
            for (size_t k = 0; k + 64 <= sz; k += 4) {
                if (!memcmp(buf+k, taps, 4) && !memcmp(buf+k+16, taps+1, 4) &&
                    !memcmp(buf+k+32, taps+2, 4) && !memcmp(buf+k+48, taps+3, 4)) {
                    buf[k+48] ^= 1;
                    changed = 1;
                    break;
                }
            }
            CHECK(changed);
            CHECK(pt_verify_dxbc_shader(PT_PROC_VRSERVER, buf, sz, &sid, reason, sizeof(reason)) == PT_VERIFY_ABI_MISMATCH);
            CHECK(sid == PT_PC_SHADER_NONE);
        }

        /* Mutation fail-open test on stream_view_inset_ps: shift g_bProtectContent offset 40 -> 44 */
        if (sid == PT_PC_SHADER_STREAM_VIEW_INSET) {
            uint8_t *mut = (uint8_t *)malloc(sz);
            memcpy(mut, buf, sz);
            /* Find RDEF chunk and mutate the 32-bit offset 40 of g_bProtectContent */
            int mutated = 0;
            for (size_t k = 0; k + 12 < sz; k++) {
                uint32_t off_v, sz_v;
                memcpy(&off_v, mut + k, 4);
                memcpy(&sz_v, mut + k + 4, 4);
                if (off_v == 40u && sz_v == 4u) {
                    uint32_t bad = 44u;
                    memcpy(mut + k, &bad, 4);
                    mutated = 1;
                    break;
                }
            }
            CHECK(mutated == 1);
            pt_pc_shader_id_t msid = PT_PC_SHADER_NONE;
            pt_verify_status_t mst = pt_verify_dxbc_shader(PT_PROC_VRCOMPOSITOR, mut, sz, &msid, reason, sizeof(reason));
            printf("  [mut-fail-open] stream_view_inset_ps (offset 40->44) -> st=%d (%s)\n", (int)mst, reason);
            CHECK(mst == PT_VERIFY_ABI_MISMATCH && msid == PT_PC_SHADER_NONE);
            free(mut);
        }
        free(buf);
    }

    /* Full SteamVR shader corpus scan: verify exact match counts and 0 unexpected mismatches */
    {
        char vr_dir[512], vl_dir[512];
        snprintf(vr_dir, sizeof(vr_dir), "%s\\resources\\shaders\\d3d11", steamvr);
        snprintf(vl_dir, sizeof(vl_dir), "%s\\drivers\\vrlink\\resources\\shaders\\d3d11", steamvr);
        int tot1 = 0, m1 = 0, bad1 = 0;
        scan_dir_fxo(vr_dir, PT_PROC_VRCOMPOSITOR, &tot1, &m1, &bad1);
        printf("[corpus] SteamVR vrcompositor: scanned=%d matched=%d mismatches=%d\n", tot1, m1, bad1);
        CHECK(tot1 > 50 && m1 == 3 && bad1 == 0);

        int tot2 = 0, m2 = 0, bad2 = 0;
        scan_dir_fxo(vl_dir, PT_PROC_VRSERVER, &tot2, &m2, &bad2);
        printf("[corpus] driver_vrlink vrserver: scanned=%d matched=%d mismatches=%d\n", tot2, m2, bad2);
        CHECK(tot2 >= 10 && m2 == 6 && bad2 == 0);
    }

    return 0;
}

int main(int argc, char **argv) {
    /* Hosted runners have neither SteamVR's shader corpus nor a physical GPU. */
    int warp = argc == 2 && strcmp(argv[1], "--warp") == 0;
    if (!warp && test_steamvr(argc, argv) != 0) return 1;

    /* D3D11 validation of all 9 compiled patched shaders */
    {
        HMODULE sys_d3d = LoadLibraryA("C:\\Windows\\System32\\d3d11.dll");
        CHECK(sys_d3d != NULL);
        PFN_D3D11_CREATE_DEVICE pCreate = (PFN_D3D11_CREATE_DEVICE)GetProcAddress(sys_d3d, "D3D11CreateDevice");
        CHECK(pCreate != NULL);
        ID3D11Device *dev = NULL;
        ID3D11DeviceContext *ctx = NULL;
        D3D_FEATURE_LEVEL fl;
        D3D_DRIVER_TYPE driver = warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
        HRESULT hr = pCreate(NULL, driver, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
        CHECK(SUCCEEDED(hr) && dev != NULL);
        for (int sid = 1; sid <= 9; sid++) {
            const uint8_t *dxbc = NULL;
            size_t len = 0;
            CHECK(pt_get_patched_shader_dxbc((pt_pc_shader_id_t)sid, &dxbc, &len, NULL, 0) == 1);
            ID3D11PixelShader *ps = NULL;
            hr = dev->lpVtbl->CreatePixelShader(dev, dxbc, len, NULL, &ps);
            printf("  [%s CreatePixelShader] %-34s -> 0x%08lx\n", warp ? "WARP" : "GPU", pt_pc_shader_name((pt_pc_shader_id_t)sid), (unsigned long)hr);
            CHECK(SUCCEEDED(hr) && ps != NULL);
            ps->lpVtbl->Release(ps);
        }
        ctx->lpVtbl->Release(ctx);
        dev->lpVtbl->Release(dev);
    }

    puts(warp ? "ALL PC SHADER COMPILE + WARP TESTS PASSED" :
                "ALL PC DXBC VERIFY + COMPILE + CORPUS + GPU + FAIL-OPEN TESTS PASSED");
    return 0;
}
