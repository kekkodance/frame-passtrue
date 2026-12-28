#include "dxbc_verify.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define FOURCC(a, b, c, d) \
    ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | \
     ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

#define D3D_SVF_USED 2u

/* D3D_SHADER_INPUT_TYPE */
#define D3D_SIT_CBUFFER 0u
#define D3D_SIT_TEXTURE 2u

/* D3D_SRV_DIMENSION */
#define D3D_SRV_DIM_TEXTURE2D   4u
#define D3D_SRV_DIM_TEXTURE2DMS 6u

static uint32_t rd32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static uint16_t rd16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

static void set_reason(char *buf, size_t sz, const char *msg) {
    if (buf && sz > 0) snprintf(buf, sz, "%s", msg);
}

static const char *safe_rdef_str(const uint8_t *rdef, size_t rdef_sz, uint32_t off) {
    if (off >= rdef_sz) return NULL;
    for (size_t i = off; i < rdef_sz; i++) {
        if (rdef[i] == '\0') return (const char *)(rdef + off);
    }
    return NULL;
}

typedef struct {
    const char *name;
    uint32_t offset;
    uint32_t size;
    uint32_t flags;
} rdef_var_t;

typedef struct {
    const char *name;
    uint32_t bind_point;
    uint32_t byte_size;
    uint32_t var_count;
    rdef_var_t vars[32];
} rdef_cb_t;

typedef struct {
    const char *name;
    uint32_t input_type;
    uint32_t bind_point;
    uint32_t dimension;
    uint32_t num_samples;
} rdef_res_t;

typedef struct {
    uint16_t prog_type; /* 0xffff = pixel shader */
    uint8_t ver_major;
    uint8_t ver_minor;
    uint32_t cb_count;
    rdef_cb_t cbs[8];
    uint32_t res_count;
    rdef_res_t res[16];
} parsed_rdef_t;

static bool parse_rdef(const uint8_t *rdef, size_t rdef_sz, parsed_rdef_t *out) {
    memset(out, 0, sizeof(*out));
    if (rdef_sz < 28) return false;

    uint32_t cb_count = rd32(rdef + 0);
    uint32_t cb_off = rd32(rdef + 4);
    uint32_t rb_count = rd32(rdef + 8);
    uint32_t rb_off = rd32(rdef + 12);
    uint32_t target = rd32(rdef + 16);

    out->prog_type = (uint16_t)((target >> 16) & 0xffffu);
    out->ver_major = (uint8_t)((target >> 8) & 0xffu);
    out->ver_minor = (uint8_t)(target & 0xffu);

    /* RD11 extended header (offset 28 == 'RD11'):
     *   +32: header_size (60), +36: cb_stride (24), +40: rb_stride (32), +44: var_stride (40) */
    uint32_t cb_stride = 24;
    uint32_t rb_stride = 32;
    uint32_t var_stride = 24;
    if (rdef_sz >= 60 && rd32(rdef + 28) == FOURCC('R', 'D', '1', '1')) {
        uint32_t s_cb = rd32(rdef + 36);
        uint32_t s_rb = rd32(rdef + 40);
        uint32_t s_var = rd32(rdef + 44);
        if (s_cb >= 24 && s_cb <= 64) cb_stride = s_cb;
        if (s_rb >= 32 && s_rb <= 64) rb_stride = s_rb;
        if (s_var >= 24 && s_var <= 64) var_stride = s_var;
    }

    if (rb_count > 16) return false;
    for (uint32_t i = 0; i < rb_count; i++) {
        size_t o = (size_t)rb_off + (size_t)i * rb_stride;
        if (o + 32 > rdef_sz) return false;
        rdef_res_t *r = &out->res[out->res_count++];
        r->name = safe_rdef_str(rdef, rdef_sz, rd32(rdef + o + 0));
        r->input_type = rd32(rdef + o + 4);
        /* +8 = return type */
        r->dimension = rd32(rdef + o + 12);
        r->num_samples = rd32(rdef + o + 16);
        r->bind_point = rd32(rdef + o + 20);
        if (!r->name) return false;
    }

    /* Parse constant buffers */

    if (cb_count > 8) return false;
    for (uint32_t i = 0; i < cb_count; i++) {
        size_t o = (size_t)cb_off + (size_t)i * cb_stride;
        if (o + 24 > rdef_sz) return false;
        rdef_cb_t *cb = &out->cbs[out->cb_count++];
        cb->name = safe_rdef_str(rdef, rdef_sz, rd32(rdef + o + 0));
        uint32_t vcnt = rd32(rdef + o + 4);
        uint32_t voff = rd32(rdef + o + 8);
        cb->byte_size = rd32(rdef + o + 12);
        if (!cb->name) return false;

        /* Find matching bind_point from resource binding list */
        cb->bind_point = 0xffffffffu;
        for (uint32_t r = 0; r < out->res_count; r++) {
            if (out->res[r].input_type == D3D_SIT_CBUFFER &&
                strcmp(out->res[r].name, cb->name) == 0) {
                cb->bind_point = out->res[r].bind_point;
                break;
            }
        }

        if (vcnt > 32) return false;
        for (uint32_t v = 0; v < vcnt; v++) {
            size_t vo = (size_t)voff + (size_t)v * var_stride;
            if (vo + 24 > rdef_sz) return false;
            rdef_var_t *rv = &cb->vars[cb->var_count++];
            rv->name = safe_rdef_str(rdef, rdef_sz, rd32(rdef + vo + 0));
            rv->offset = rd32(rdef + vo + 4);
            rv->size = rd32(rdef + vo + 8);
            rv->flags = rd32(rdef + vo + 12);
            if (!rv->name) return false;
        }
    }

    return true;
}

static const rdef_cb_t *find_cb(const parsed_rdef_t *r, const char *name, uint32_t bind_point) {
    for (uint32_t i = 0; i < r->cb_count; i++) {
        if (strcmp(r->cbs[i].name, name) == 0 && r->cbs[i].bind_point == bind_point) {
            return &r->cbs[i];
        }
    }
    return NULL;
}

static const rdef_var_t *find_var(const rdef_cb_t *cb, const char *name) {
    if (!cb) return NULL;
    for (uint32_t i = 0; i < cb->var_count; i++) {
        if (strcmp(cb->vars[i].name, name) == 0) return &cb->vars[i];
    }
    return NULL;
}

static bool has_var_at(const rdef_cb_t *cb, const char *name, uint32_t offset, uint32_t size, int require_used) {
    const rdef_var_t *v = find_var(cb, name);
    if (!v) return false;
    if (v->offset != offset || v->size != size) return false;
    bool is_used = (v->flags & D3D_SVF_USED) != 0;
    if (require_used == 1 && !is_used) return false;
    if (require_used == 0 && is_used) return false;
    return true;
}

static const rdef_res_t *find_tex(const parsed_rdef_t *r, const char *name, uint32_t bind_point) {
    for (uint32_t i = 0; i < r->res_count; i++) {
        if (r->res[i].input_type == D3D_SIT_TEXTURE &&
            r->res[i].bind_point == bind_point &&
            strcmp(r->res[i].name, name) == 0) {
            return &r->res[i];
        }
    }
    return NULL;
}

static uint32_t count_textures(const parsed_rdef_t *r) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < r->res_count; i++) {
        if (r->res[i].input_type == D3D_SIT_TEXTURE) n++;
    }
    return n;
}

/* Check if SHDR/SHEX chunk contains the 8-tap chroma filter ICB constants (-9, -16, 32, 122) */
static bool shex_has_8tap_icb(const uint8_t *shex, size_t shex_sz) {
    if (!shex || shex_sz < 128) return false;
    /* In DXBC dcl_immediateConstantBuffer, each entry is 4 floats (16 bytes):
     * {-9.0f, 0, 0, 0}, {-16.0f, 0, 0, 0}, {32.0f, 0, 0, 0}, {122.0f, 0, 0, 0} */
    const uint32_t f_m9 = 0xc1100000u;   /* -9.0f */
    const uint32_t f_m16 = 0xc1800000u;  /* -16.0f */
    const uint32_t f_32 = 0x42000000u;   /* 32.0f */
    const uint32_t f_122 = 0x42f40000u;  /* 122.0f */
    for (size_t off = 0; off + 128 <= shex_sz; off += 4) {
        if (rd32(shex + off + 0) == f_m9 &&
            rd32(shex + off + 16) == f_m16 &&
            rd32(shex + off + 32) == f_32 &&
            rd32(shex + off + 48) == f_122 &&
            rd32(shex + off + 64) == f_122 &&
            rd32(shex + off + 80) == f_32 &&
            rd32(shex + off + 96) == f_m16 &&
            rd32(shex + off + 112) == f_m9) {
            return true;
        }
    }
    return false;
}

/* Verify simple PS input/output signature: 1 input (SV_POSITION), 1 output (SV_TARGET) */
static bool verify_simple_ps_io(const uint8_t *isgn, size_t isgn_sz, const uint8_t *osgn, size_t osgn_sz) {
    if (!isgn || isgn_sz < 8 || !osgn || osgn_sz < 8) return false;
    uint32_t in_cnt = rd32(isgn + 0);
    uint32_t out_cnt = rd32(osgn + 0);
    if (in_cnt != 1 || out_cnt != 1) return false;
    if (8 + 24 > isgn_sz || 8 + 24 > osgn_sz) return false;
    uint32_t in_sys = rd32(isgn + 8 + 8);   /* SystemValueType: 1 = SV_POSITION */
    uint32_t out_reg = rd32(osgn + 8 + 16); /* Register 0 */
    return (in_sys == 1u && out_reg == 0u);
}

pt_verify_status_t pt_verify_dxbc_shader(
    pt_proc_role_t role,
    const uint8_t *bytecode,
    size_t bytecode_len,
    pt_pc_shader_id_t *out_id,
    char *reason_buf,
    size_t reason_buf_size
) {
    if (out_id) *out_id = PT_PC_SHADER_NONE;
    if (!bytecode || bytecode_len < 32 || rd32(bytecode) != FOURCC('D', 'X', 'B', 'C')) {
        return PT_VERIFY_NO_MATCH;
    }

    uint32_t total_sz = rd32(bytecode + 24);
    uint32_t chunk_cnt = rd32(bytecode + 28);
    if (total_sz > bytecode_len || chunk_cnt == 0 || chunk_cnt > 32 ||
        32 + (size_t)chunk_cnt * 4 > total_sz) {
        return PT_VERIFY_NO_MATCH;
    }

    const uint8_t *rdef = NULL, *shex = NULL, *isgn = NULL, *osgn = NULL;
    size_t rdef_sz = 0, shex_sz = 0, isgn_sz = 0, osgn_sz = 0;

    for (uint32_t i = 0; i < chunk_cnt; i++) {
        uint32_t off = rd32(bytecode + 32 + i * 4);
        if ((size_t)off + 8 > total_sz) return PT_VERIFY_NO_MATCH;
        uint32_t fcc = rd32(bytecode + off);
        uint32_t csz = rd32(bytecode + off + 4);
        if ((size_t)off + 8 + csz > total_sz) return PT_VERIFY_NO_MATCH;
        const uint8_t *payload = bytecode + off + 8;
        if (fcc == FOURCC('R', 'D', 'E', 'F')) { rdef = payload; rdef_sz = csz; }
        else if (fcc == FOURCC('S', 'H', 'E', 'X') || fcc == FOURCC('S', 'H', 'D', 'R')) { shex = payload; shex_sz = csz; }
        else if (fcc == FOURCC('I', 'S', 'G', 'N')) { isgn = payload; isgn_sz = csz; }
        else if (fcc == FOURCC('O', 'S', 'G', 'N')) { osgn = payload; osgn_sz = csz; }
    }

    if (!rdef || !shex || shex_sz < 8 || rd32(shex) != 0x50u ||
        (size_t)rd32(shex + 4) * 4 != shex_sz) return PT_VERIFY_NO_MATCH;

    parsed_rdef_t pr;
    if (!parse_rdef(rdef, rdef_sz, &pr)) return PT_VERIFY_NO_MATCH;

    /* Must be Pixel Shader 5.0 (0xffff, 5.0) */
    if (pr.prog_type != 0xffffu || pr.ver_major != 5 || pr.ver_minor != 0) {
        return PT_VERIFY_NO_MATCH;
    }

    /* ---- vrcompositor.exe target shaders ---- */
    if (role == PT_PROC_VRCOMPOSITOR) {
        const rdef_cb_t *cb0 = find_cb(&pr, "ConstantBuffer_t", 0);
        if (!cb0) return PT_VERIFY_NO_MATCH;

        const rdef_var_t *v_conv = find_var(cb0, "g_bConvertAlphaToChromaKey");
        const rdef_var_t *v_prot = find_var(cb0, "g_bProtectContent");
        if (!v_conv || !v_prot) return PT_VERIFY_NO_MATCH;

        /* Skip resample_lanczos3_x_ps where g_bConvertAlphaToChromaKey is unused */
        if ((v_conv->flags & D3D_SVF_USED) == 0) {
            return PT_VERIFY_NO_MATCH;
        }

        if (!verify_simple_ps_io(isgn, isgn_sz, osgn, osgn_sz) || count_textures(&pr) != 1) {
            set_reason(reason_buf, reason_buf_size, "vrcompositor chroma shader IO/texture count changed");
            return PT_VERIFY_ABI_MISMATCH;
        }

        /* 1. stream_view_inset_ps */
        if (find_tex(&pr, "g_tSource", 0) && find_var(cb0, "g_flChromaKeyMaxKeyness")) {
            if (cb0->byte_size >= 48 &&
                has_var_at(cb0, "g_vOffset", 0, 8, 1) &&
                has_var_at(cb0, "g_bConvertAlphaToChromaKey", 8, 4, 1) &&
                has_var_at(cb0, "g_flChromaKeyMaxKeyness", 12, 4, 1) &&
                has_var_at(cb0, "g_vChromaKeyColor", 16, 16, 1) &&
                has_var_at(cb0, "g_vSourceSize", 32, 8, 1) &&
                has_var_at(cb0, "g_bProtectContent", 40, 4, 1)) {
                if (out_id) *out_id = PT_PC_SHADER_STREAM_VIEW_INSET;
                set_reason(reason_buf, reason_buf_size, "verified stream_view_inset_ps");
                return PT_VERIFY_MATCH;
            }
            set_reason(reason_buf, reason_buf_size, "stream_view_inset_ps cbuffer layout changed");
            return PT_VERIFY_ABI_MISMATCH;
        }

        /* 2. stream_multi_view_resolve_4x_ps */
        const rdef_res_t *t_inp = find_tex(&pr, "g_tInput", 0);
        if (t_inp && t_inp->dimension == D3D_SRV_DIM_TEXTURE2DMS && t_inp->num_samples == 4) {
            if (cb0->byte_size >= 32 &&
                has_var_at(cb0, "g_bConvertAlphaToChromaKey", 0, 4, 1) &&
                has_var_at(cb0, "g_bProtectContent", 4, 4, 1) &&
                has_var_at(cb0, "g_vChromaKeyColor", 16, 16, 1)) {
                if (out_id) *out_id = PT_PC_SHADER_RESOLVE_4X;
                set_reason(reason_buf, reason_buf_size, "verified stream_multi_view_resolve_4x_ps");
                return PT_VERIFY_MATCH;
            }
            set_reason(reason_buf, reason_buf_size, "stream_multi_view_resolve_4x_ps cbuffer layout changed");
            return PT_VERIFY_ABI_MISMATCH;
        }

        /* 3. resample_lanczos3_y_ps */
        if (t_inp && t_inp->dimension == D3D_SRV_DIM_TEXTURE2D && find_var(cb0, "g_flInputPerOutput")) {
            if (cb0->byte_size >= 48 &&
                has_var_at(cb0, "g_vInputSize", 0, 8, 1) &&
                has_var_at(cb0, "g_flInputPerOutput", 8, 4, 1) &&
                has_var_at(cb0, "g_bConvertAlphaToChromaKey", 12, 4, 1) &&
                has_var_at(cb0, "g_vChromaKeyColor", 16, 16, 1) &&
                has_var_at(cb0, "g_bProtectContent", 32, 4, 1)) {
                if (out_id) *out_id = PT_PC_SHADER_RESAMPLE_LANCZOS3_Y;
                set_reason(reason_buf, reason_buf_size, "verified resample_lanczos3_y_ps");
                return PT_VERIFY_MATCH;
            }
            set_reason(reason_buf, reason_buf_size, "resample_lanczos3_y_ps cbuffer layout changed");
            return PT_VERIFY_ABI_MISMATCH;
        }

        set_reason(reason_buf, reason_buf_size, "unknown vrcompositor chroma-key shader variant");
        return PT_VERIFY_ABI_MISMATCH;
    }

    /* ---- vrserver.exe (driver_vrlink.dll) target shaders ---- */
    if (role == PT_PROC_VRSERVER) {
        const rdef_res_t *t_tex0 = find_tex(&pr, "Texture0", 0);
        const rdef_res_t *t_atlas = find_tex(&pr, "RGBAtlas", 0);
        const rdef_res_t *t_chroma = find_tex(&pr, "Chroma", 1);
        const rdef_cb_t *cb2 = find_cb(&pr, "VS_CONSTANT_BUFFER", 2);

        /* 4 & 5. genforencode_ps_copy_view[_cas] */
        if (t_tex0 && cb2 && find_var(cb2, "g_nonFovealColor") && find_var(cb2, "g_flViewOriginX")) {
            if (!verify_simple_ps_io(isgn, isgn_sz, osgn, osgn_sz) || count_textures(&pr) != 1) {
                set_reason(reason_buf, reason_buf_size, "genforencode_ps IO/texture mismatch");
                return PT_VERIFY_ABI_MISMATCH;
            }
            if (cb2->byte_size >= 48 &&
                has_var_at(cb2, "g_nonFovealColor", 0, 16, 1) &&
                has_var_at(cb2, "g_flViewOriginX", 32, 4, 1) &&
                has_var_at(cb2, "g_flViewOriginY", 36, 4, 1)) {
                if (has_var_at(cb2, "g_CasSharp", 28, 4, 1)) {
                    if (out_id) *out_id = PT_PC_SHADER_COPY_VIEW_CAS;
                    set_reason(reason_buf, reason_buf_size, "verified genforencode_ps_copy_view_cas");
                    return PT_VERIFY_MATCH;
                } else if (has_var_at(cb2, "g_CasSharp", 28, 4, 0)) {
                    if (out_id) *out_id = PT_PC_SHADER_COPY_VIEW;
                    set_reason(reason_buf, reason_buf_size, "verified genforencode_ps_copy_view");
                    return PT_VERIFY_MATCH;
                }
            }
            set_reason(reason_buf, reason_buf_size, "genforencode_ps cbuffer layout changed");
            return PT_VERIFY_ABI_MISMATCH;
        }

        /* 6, 7, 8, 9. encode_rgb_to_yuv_* */
        if (t_atlas) {
            if (!verify_simple_ps_io(isgn, isgn_sz, osgn, osgn_sz)) {
                set_reason(reason_buf, reason_buf_size, "encode_rgb_to_yuv IO mismatch");
                return PT_VERIFY_ABI_MISMATCH;
            }

            /* 7. encode_rgb_to_yuv_ps_y (RGBAtlas t0 + Chroma t1 + cb2) */
            if (t_chroma && cb2) {
                if (count_textures(&pr) == 2 && cb2->byte_size >= 24 &&
                    has_var_at(cb2, "g_RBSize", 16, 8, 1)) {
                    if (out_id) *out_id = PT_PC_SHADER_ENCODE_Y;
                    set_reason(reason_buf, reason_buf_size, "verified encode_rgb_to_yuv_ps_y");
                    return PT_VERIFY_MATCH;
                }
                set_reason(reason_buf, reason_buf_size, "encode_rgb_to_yuv_ps_y layout changed");
                return PT_VERIFY_ABI_MISMATCH;
            }

            /* 6 & 8. encode_rgb_to_yuv[_legacy]_ps_chroma (RGBAtlas t0 + cb2 with g_vViewRects) */
            if (!t_chroma && cb2 && count_textures(&pr) == 1) {
                if (cb2->byte_size >= 112 &&
                    has_var_at(cb2, "g_RBSize", 16, 8, 1) &&
                    has_var_at(cb2, "g_vViewRects", 48, 64, 1)) {
                    if (shex_has_8tap_icb(shex, shex_sz)) {
                        if (out_id) *out_id = PT_PC_SHADER_ENCODE_CHROMA;
                        set_reason(reason_buf, reason_buf_size, "verified encode_rgb_to_yuv_ps_chroma");
                    } else {
                        /* A new filter sharing this layout is not automatically
                         * legacy. Only accept the known legacy DXBC identifier. */
                        static const uint8_t legacy_id[16] = {
                            0x1a,0xfb,0x81,0x4c,0x6f,0x9b,0xe3,0x1b,
                            0x99,0x50,0x97,0xe9,0x5b,0x3e,0xe3,0x3e
                        };
                        if (memcmp(bytecode + 4, legacy_id, sizeof(legacy_id)) != 0) {
                            set_reason(reason_buf, reason_buf_size, "unrecognized chroma filter");
                            return PT_VERIFY_ABI_MISMATCH;
                        }
                        if (out_id) *out_id = PT_PC_SHADER_ENCODE_LEGACY_CHROMA;
                        set_reason(reason_buf, reason_buf_size, "verified encode_rgb_to_yuv_legacy_ps_chroma");
                    }
                    return PT_VERIFY_MATCH;
                }
                set_reason(reason_buf, reason_buf_size, "encode_rgb_to_yuv_ps_chroma layout changed");
                return PT_VERIFY_ABI_MISMATCH;
            }

            /* 9. encode_rgb_to_yuv_legacy_ps_y (RGBAtlas t0 only, no cbuffer) */
            if (!t_chroma && !cb2 && count_textures(&pr) == 1 && pr.cb_count == 0) {
                if (out_id) *out_id = PT_PC_SHADER_ENCODE_LEGACY_Y;
                set_reason(reason_buf, reason_buf_size, "verified encode_rgb_to_yuv_legacy_ps_y");
                return PT_VERIFY_MATCH;
            }

            set_reason(reason_buf, reason_buf_size, "unrecognized RGBAtlas pixel shader");
            return PT_VERIFY_ABI_MISMATCH;
        }
    }

    return PT_VERIFY_NO_MATCH;
}

const char *pt_pc_shader_name(pt_pc_shader_id_t id) {
    switch (id) {
    case PT_PC_SHADER_STREAM_VIEW_INSET:     return "stream_view_inset_ps";
    case PT_PC_SHADER_RESOLVE_4X:            return "stream_multi_view_resolve_4x_ps";
    case PT_PC_SHADER_RESAMPLE_LANCZOS3_Y:   return "resample_lanczos3_y_ps";
    case PT_PC_SHADER_COPY_VIEW:             return "genforencode_ps_copy_view";
    case PT_PC_SHADER_COPY_VIEW_CAS:         return "genforencode_ps_copy_view_cas";
    case PT_PC_SHADER_ENCODE_CHROMA:         return "encode_rgb_to_yuv_ps_chroma";
    case PT_PC_SHADER_ENCODE_Y:              return "encode_rgb_to_yuv_ps_y";
    case PT_PC_SHADER_ENCODE_LEGACY_CHROMA:  return "encode_rgb_to_yuv_legacy_ps_chroma";
    case PT_PC_SHADER_ENCODE_LEGACY_Y:       return "encode_rgb_to_yuv_legacy_ps_y";
    default:                                 return "none";
    }
}
