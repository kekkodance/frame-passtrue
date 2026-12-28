#include "spirv_patch.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Verified SPIR-V 1.0+ opcodes ---- */
enum {
    SPV_MAGIC = 0x07230203u,

    OpExtension = 10,
    OpExtInstImport = 11,
    OpExtInst = 12,
    OpMemoryModel = 14,
    OpEntryPoint = 15,
    OpExecutionMode = 16,
    OpCapability = 17,

    OpTypeVoid = 19,
    OpTypeBool = 20,
    OpTypeInt = 21,
    OpTypeFloat = 22,
    OpTypeVector = 23,
    OpTypeMatrix = 24,
    OpTypeImage = 25,
    OpTypeSampler = 26,
    OpTypeSampledImage = 27,
    OpTypeArray = 28,
    OpTypeStruct = 30,
    OpTypePointer = 32,
    OpTypeFunction = 33,

    OpConstantTrue = 41,
    OpConstantFalse = 42,
    OpConstant = 43,
    OpConstantComposite = 44,
    OpConstantNull = 46,

    OpFunction = 54,
    OpFunctionEnd = 56,
    OpVariable = 59,
    OpLoad = 61,
    OpStore = 62,
    OpAccessChain = 65,
    OpDecorate = 71,
    OpMemberDecorate = 72,

    OpVectorShuffle = 79,
    OpCompositeConstruct = 80,
    OpCompositeExtract = 81,
    OpCompositeInsert = 82,
    OpSampledImage = 86,
    OpImageSampleExplicitLod = 88,
    OpImageQuerySizeLod = 103,

    OpConvertUToF = 112,
    OpBitcast = 124,
    OpFAdd = 129,
    OpFSub = 131,
    OpFMul = 133,
    OpFDiv = 136,
    OpVectorTimesScalar = 142,
    OpMatrixTimesVector = 145,
    OpDot = 148,
    OpLogicalOr = 166,
    OpLogicalAnd = 167,
    OpLogicalNot = 168,
    OpSelect = 169,

    OpFOrdLessThan = 184,
    OpFOrdGreaterThan = 186,
    OpFOrdLessThanEqual = 188,
    OpFOrdGreaterThanEqual = 190,

    OpPhi = 245,
    OpSelectionMerge = 247,
    OpLabel = 248,
    OpBranch = 249,
    OpBranchConditional = 250,
    OpSwitch = 251,
    OpKill = 252,
    OpReturn = 253,

    /* ExecutionModel */
    ExecModel_Fragment = 4,

    /* AddressingModel / StorageClass */
    AddrModel_PhysicalStorageBuffer64 = 5348,
    StorageClass_PhysicalStorageBuffer = 5349,

    /* Capabilities */
    Cap_ImageQuery = 50,
    Cap_PhysicalStorageBufferAddresses = 5347,

    /* Decorations */
    Dec_Block = 2,
    Dec_ArrayStride = 6,
    Dec_Binding = 33,
    Dec_DescriptorSet = 34,
    Dec_Offset = 35,

    /* MemoryAccess */
    MemAccess_Aligned = 0x2,

    /* ImageOperands */
    ImageOp_Lod = 0x2,

    /* GLSL.std.450 */
    GLSL_FAbs = 4,
    GLSL_Floor = 8,
    GLSL_FMax = 40,
    GLSL_FClamp = 43,
};

/* ---- Out-of-Gamut YUV constants ----
 * M(U, V) = V - 1.1785 * U
 *   All valid BT.709 RGB in [0,1]^3: M in [-0.7243, +0.5458]
 *   Passthrough sentinel (Y=0.0, U=0.0, V=1.0): M = +1.0000. Allow room for
 *   HEVC overshoot on saturated reds (M reached 0.618 with NVENC at QP 30).
 *   Weaker transitions also need near-zero sentinel luma and a nearby key.
 *   Magic handshake block (Y=0.5, U=1.0, V=0.0): M = -1.1785 (threshold < -0.85)
 *   Magic block location: top-right 16x16 corner, sampled at UV (0.997, 0.0015).
 */
static const float kOogSlope = 1.1785f;
static const float kMagicThreshold = -0.85f;
static const float kOogKeyThreshold = 0.70f;
static const float kEdgeSmearM = 0.25f;
static const float kEdgeSmearRawB = -0.10f;
static const float kMagicUvX = 0.997f;
static const float kMagicUvY = 0.0015f;

static uint32_t float_to_bits(float f) {
    uint32_t u = 0;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static float bits_to_float(uint32_t u) {
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static bool feq(float a, float b, float tol) {
    return fabsf(a - b) <= tol;
}

static void set_reason(char *buf, size_t sz, const char *msg) {
    if (buf && sz > 0) {
        snprintf(buf, sz, "%s", msg);
    }
}

/* ---- Dynamic word buffer ---- */
typedef struct {
    uint32_t *data;
    size_t len;
    size_t cap;
    bool oom;
} word_buf_t;

static void wb_init(word_buf_t *wb, size_t initial_cap) {
    wb->data = NULL;
    wb->len = 0;
    wb->cap = 0;
    wb->oom = false;
    if (initial_cap > 0) {
        wb->data = (uint32_t *)malloc(initial_cap * sizeof(uint32_t));
        if (!wb->data) {
            wb->oom = true;
        } else {
            wb->cap = initial_cap;
        }
    }
}

static void wb_free(word_buf_t *wb) {
    free(wb->data);
    wb->data = NULL;
    wb->len = 0;
    wb->cap = 0;
}

static bool wb_reserve(word_buf_t *wb, size_t extra) {
    if (wb->oom) return false;
    if (wb->len + extra <= wb->cap) return true;
    size_t ncap = wb->cap ? wb->cap * 2 : 256;
    while (ncap < wb->len + extra) ncap *= 2;
    uint32_t *nd = (uint32_t *)realloc(wb->data, ncap * sizeof(uint32_t));
    if (!nd) {
        wb->oom = true;
        return false;
    }
    wb->data = nd;
    wb->cap = ncap;
    return true;
}

static void wb_push(word_buf_t *wb, uint32_t w) {
    if (!wb_reserve(wb, 1)) return;
    wb->data[wb->len++] = w;
}

static void wb_push_slice(word_buf_t *wb, const uint32_t *src, size_t n) {
    if (!wb_reserve(wb, n)) return;
    memcpy(wb->data + wb->len, src, n * sizeof(uint32_t));
    wb->len += n;
}

static void emit_op1(word_buf_t *wb, uint16_t op, uint32_t a) {
    wb_push(wb, (2u << 16) | op);
    wb_push(wb, a);
}

static void emit_op2(word_buf_t *wb, uint16_t op, uint32_t a, uint32_t b) {
    wb_push(wb, (3u << 16) | op);
    wb_push(wb, a);
    wb_push(wb, b);
}

static void emit_op3(word_buf_t *wb, uint16_t op, uint32_t a, uint32_t b, uint32_t c) {
    wb_push(wb, (4u << 16) | op);
    wb_push(wb, a);
    wb_push(wb, b);
    wb_push(wb, c);
}

static void emit_op4(word_buf_t *wb, uint16_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    wb_push(wb, (5u << 16) | op);
    wb_push(wb, a);
    wb_push(wb, b);
    wb_push(wb, c);
    wb_push(wb, d);
}

static void emit_op5(word_buf_t *wb, uint16_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e) {
    wb_push(wb, (6u << 16) | op);
    wb_push(wb, a);
    wb_push(wb, b);
    wb_push(wb, c);
    wb_push(wb, d);
    wb_push(wb, e);
}

static void emit_op6(word_buf_t *wb, uint16_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f) {
    wb_push(wb, (7u << 16) | op);
    wb_push(wb, a);
    wb_push(wb, b);
    wb_push(wb, c);
    wb_push(wb, d);
    wb_push(wb, e);
    wb_push(wb, f);
}

/* ---- Parsed instruction table ---- */
typedef struct {
    size_t word_off;
    uint16_t op;
    uint16_t wc;
} inst_ref_t;

typedef struct {
    /* Matched site inside OpSwitch chroma-key block */
    size_t sel_merge_idx;        /* OpSelectionMerge %ck_active None */
    size_t br_cond_idx;          /* OpBranchConditional %is_off %no_ck %ck_active */
    size_t ck_active_label_idx;  /* %ck_active = OpLabel */
    size_t outer_merge_phi_idx;  /* OpPhi at outer OpSwitch merge label */

    uint32_t outer_merge_lbl;
    uint32_t ck_active_lbl;
    uint32_t no_ck_lbl;
    uint32_t is_off_id;

    /* Distort-specific SSA IDs (all dominate %ck_active) */
    uint32_t img_id;             /* OpTypeImage value */
    uint32_t simg_id;            /* OpSampledImage value */
    uint32_t uv_id;              /* v2float UV */
    uint32_t raw_id;             /* v4float raw YUV sample */
    uint32_t rgb_id;             /* v3float decoded BT.709 sRGB */
    uint32_t yuv_off_id;         /* v3float (0, 0.501960814, 0.501960814) */
    uint32_t bt709_mat_id;       /* mat3v3float BT.709 matrix */

    /* Freshly allocated IDs for rewriting */
    uint32_t dispatch_lbl;
    uint32_t oog_lbl;
    uint32_t oog_val_id;         /* v4float (distort) or bool (fsharp) */

    /* Fsharp branchless OpSelect rewrite point (0 new basic blocks!) */
    size_t fsharp_br_to_merge_idx;
    uint32_t fsharp_stock_bool_id;
} ck_site_t;

#define MAX_CK_SITES 32

typedef struct {
    const uint32_t *words;
    size_t word_count;
    uint32_t bound;

    inst_ref_t *insts;
    size_t inst_count;

    /* Core IDs discovered from input module */
    uint32_t glsl_ext_id;
    bool is_fragment;
    bool has_image_query;

    uint32_t ty_bool;
    uint32_t ty_float;
    uint32_t ty_int;
    uint32_t ty_uint;
    uint32_t ty_v2float;
    uint32_t ty_v3float;
    uint32_t ty_v4float;
    uint32_t ty_v2uint;
    uint32_t ty_mat3;
    uint32_t ty_img2d;
    uint32_t ty_sampler;
    uint32_t ty_sampled_img;
    uint32_t ty_ptr_u_v4float;

    uint32_t var_b4;
    uint32_t var_b5;
    uint32_t var_b6;
    uint32_t var_b9;
    uint32_t var_b25;

    uint32_t yuv_off_const;      /* vec3(0, 0.501960814, 0.501960814) */
    uint32_t bt709_mat_const;    /* mat3 BT.709 */
    uint32_t const_float_0;      /* existing float 0.0 */
    uint32_t const_int_0;        /* existing int 0 (if present) */
    uint32_t const_int_2;        /* existing int 2 (if present) */

    size_t last_cap_idx;         /* index of last OpCapability */
    size_t first_type_idx;       /* index of first OpType* / OpConstant* / OpVariable */
    size_t first_func_idx;       /* index of first OpFunction */
    bool has_psb_cap;
    bool has_psb_ext;
    uint64_t probe_gpu_addr;

    /* For fsharp: single magic check + +/-4px edge probes emitted right after first scene sample */
    size_t fsharp_magic_after_idx;
    uint32_t fsharp_simg0_id;    /* OpTypeImage ID */
    uint32_t fsharp_uv0_id;      /* center UV v2float ID */
    uint32_t fsharp_is_oog_id;
    uint32_t fsharp_near_edge_id;

    ck_site_t sites[MAX_CK_SITES];
    size_t site_count;
} spv_ctx_t;

/* Small per-ID metadata table for O(1) constant/type inspection */
typedef struct {
    uint16_t op;
    uint32_t type_id;
    uint32_t v0, v1, v2;
    uint32_t binding;
    uint32_t desc_set;
    bool has_binding;
    bool has_desc_set;
} id_info_t;

static bool parse_instructions(const uint32_t *words, size_t wc_total, inst_ref_t **out_insts, size_t *out_count) {
    if (wc_total < 5 || words[0] != SPV_MAGIC || words[4] != 0) return false;
    size_t cap = wc_total / 3 + 16;
    inst_ref_t *arr = (inst_ref_t *)malloc(cap * sizeof(inst_ref_t));
    if (!arr) return false;
    size_t n = 0;
    size_t i = 5;
    while (i < wc_total) {
        uint32_t hdr = words[i];
        uint16_t wc = (uint16_t)(hdr >> 16);
        uint16_t op = (uint16_t)(hdr & 0xffffu);
        if (wc == 0 || i + wc > wc_total) {
            free(arr);
            return false;
        }
        if (n == cap) {
            cap *= 2;
            inst_ref_t *na = (inst_ref_t *)realloc(arr, cap * sizeof(inst_ref_t));
            if (!na) {
                free(arr);
                return false;
            }
            arr = na;
        }
        arr[n].word_off = i;
        arr[n].op = op;
        arr[n].wc = wc;
        n++;
        i += wc;
    }
    *out_insts = arr;
    *out_count = n;
    return true;
}

static bool is_const_float(const id_info_t *info, uint32_t bound, uint32_t id, float expected, float tol) {
    if (id == 0 || id >= bound) return false;
    if (info[id].op != OpConstant) return false;
    uint32_t tid = info[id].type_id;
    if (tid == 0 || tid >= bound || info[tid].op != OpTypeFloat || info[tid].v0 != 32) return false;
    return feq(bits_to_float(info[id].v0), expected, tol);
}

static bool is_const_vec3(const id_info_t *info, uint32_t bound, uint32_t id,
                          float x, float y, float z, float tol) {
    if (id == 0 || id >= bound) return false;
    if (info[id].op != OpConstantComposite) return false;
    return is_const_float(info, bound, info[id].v0, x, tol) &&
           is_const_float(info, bound, info[id].v1, y, tol) &&
           is_const_float(info, bound, info[id].v2, z, tol);
}

static bool is_bt709_mat3(const id_info_t *info, uint32_t bound, uint32_t id) {
    if (id == 0 || id >= bound) return false;
    if (info[id].op != OpConstantComposite) return false;
    uint32_t tid = info[id].type_id;
    if (tid == 0 || tid >= bound || info[tid].op != OpTypeMatrix) return false;
    /* Col 0: (1, 1, 1); Col 1: (0, -0.1873, 1.8556); Col 2: (1.5748, -0.4681, 0) */
    return is_const_vec3(info, bound, info[id].v0, 1.0f, 1.0f, 1.0f, 1e-3f) &&
           is_const_vec3(info, bound, info[id].v1, 0.0f, -0.1873f, 1.8556f, 2e-3f) &&
           is_const_vec3(info, bound, info[id].v2, 1.5748f, -0.4681f, 0.0f, 2e-3f);
}

static size_t find_label_idx(const spv_ctx_t *ctx, uint32_t label_id) {
    for (size_t i = ctx->first_func_idx; i < ctx->inst_count; i++) {
        if (ctx->insts[i].op == OpLabel && ctx->insts[i].wc == 2 &&
            ctx->words[ctx->insts[i].word_off + 1] == label_id) {
            return i;
        }
    }
    return (size_t)-1;
}

/* ---- Fresh constant pool emitted just before first OpFunction ---- */
typedef struct {
    uint32_t f_0;
    uint32_t f_1;
    uint32_t f_2;
    uint32_t f_4;
    uint32_t f_n4;
    uint32_t f_5;
    uint32_t f_n5;
    uint32_t f_0p5;
    uint32_t f_3p5;
    uint32_t f_eps;
    uint32_t f_slope;
    uint32_t f_magic_thr;
    uint32_t f_key_thr;
    uint32_t f_smear_m;
    uint32_t f_smear_rawb;
    uint32_t f_key_luma;
    uint32_t f_axis_tol;
    uint32_t f_min_b;
    uint32_t f_max_r;
    uint32_t f_cb_off;
    uint32_t f_cb_b_coef;
    uint32_t f_magic_u;
    uint32_t f_magic_v;
    uint32_t v2_magic_uv;
    uint32_t v2_0;
    uint32_t v2_1;
    uint32_t v2_2;
    uint32_t v2_0p5;
    uint32_t v2_p4x;
    uint32_t v2_m4x;
    uint32_t v2_p4y;
    uint32_t v2_m4y;
    uint32_t v2_m5m5;
    uint32_t v2_p5m5;
    uint32_t v2_m5p5;
    uint32_t v2_p5p5;
    uint32_t v3_0;
    uint32_t v3_1;
    uint32_t i_0;
    bool need_i_0;
    /* Optional PhysicalStorageBuffer probe types/constants (when probe_gpu_addr != 0) */
    uint32_t u_1;
    uint32_t u_2;
    uint32_t i_1;
    uint32_t u_addr_lo;
    uint32_t u_addr_hi;
    uint32_t v2u_addr;
    uint32_t ty_probe_arr;
    uint32_t ty_probe_struct;
    uint32_t ty_probe_ptr_struct;
    uint32_t ty_probe_ptr_uint;
    uint32_t f_0p125;
    uint32_t f_0p005;
    uint32_t f_0p002;
} fresh_consts_t;

static uint32_t alloc_id(uint32_t *next_id) {
    return (*next_id)++;
}

static void emit_fresh_constants(word_buf_t *wb, const spv_ctx_t *ctx, const fresh_consts_t *c, bool for_distort) {
    /* Shared floats */
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_0, float_to_bits(0.0f));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_4, float_to_bits(4.0f));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_n4, float_to_bits(-4.0f));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_5, float_to_bits(5.0f));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_n5, float_to_bits(-5.0f));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_slope, float_to_bits(kOogSlope));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_magic_thr, float_to_bits(kMagicThreshold));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_key_thr, float_to_bits(kOogKeyThreshold));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_magic_u, float_to_bits(kMagicUvX));
    emit_op3(wb, OpConstant, ctx->ty_float, c->f_magic_v, float_to_bits(kMagicUvY));
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_magic_uv, c->f_magic_u, c->f_magic_v);
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_p4x, c->f_4, c->f_0);
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_m4x, c->f_n4, c->f_0);
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_p4y, c->f_0, c->f_4);
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_m4y, c->f_0, c->f_n4);
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_m5m5, c->f_n5, c->f_n5);
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_p5m5, c->f_5, c->f_n5);
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_m5p5, c->f_n5, c->f_5);
    emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_p5p5, c->f_5, c->f_5);

    if (for_distort) {
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_1, float_to_bits(1.0f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_2, float_to_bits(2.0f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_0p5, float_to_bits(0.5f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_3p5, float_to_bits(3.5f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_eps, float_to_bits(0.0001f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_smear_m, float_to_bits(kEdgeSmearM));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_smear_rawb, float_to_bits(kEdgeSmearRawB));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_key_luma, float_to_bits(0.08f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_axis_tol, float_to_bits(0.025f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_min_b, float_to_bits(-0.02f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_max_r, float_to_bits(1.02f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_cb_off, float_to_bits(0.501960814f));
        emit_op3(wb, OpConstant, ctx->ty_float, c->f_cb_b_coef, float_to_bits(1.8556f));

        emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_0, c->f_0, c->f_0);
        emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_1, c->f_1, c->f_1);
        emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_2, c->f_2, c->f_2);
        emit_op4(wb, OpConstantComposite, ctx->ty_v2float, c->v2_0p5, c->f_0p5, c->f_0p5);

        emit_op5(wb, OpConstantComposite, ctx->ty_v3float, c->v3_0, c->f_0, c->f_0, c->f_0);
        emit_op5(wb, OpConstantComposite, ctx->ty_v3float, c->v3_1, c->f_1, c->f_1, c->f_1);

        if (c->need_i_0) {
            emit_op3(wb, OpConstant, ctx->ty_int, c->i_0, 0u);
        }
        if (ctx->probe_gpu_addr != 0) {
            emit_op3(wb, OpConstant, ctx->ty_uint, c->u_1, 1u);
            emit_op3(wb, OpConstant, ctx->ty_uint, c->u_2, 2u);
            emit_op3(wb, OpConstant, ctx->ty_int, c->i_1, 1u);
            emit_op3(wb, OpConstant, ctx->ty_uint, c->u_addr_lo, (uint32_t)(ctx->probe_gpu_addr & 0xffffffffu));
            emit_op3(wb, OpConstant, ctx->ty_uint, c->u_addr_hi, (uint32_t)(ctx->probe_gpu_addr >> 32));
            emit_op4(wb, OpConstantComposite, ctx->ty_v2uint, c->v2u_addr, c->u_addr_lo, c->u_addr_hi);
            emit_op3(wb, OpTypeArray, c->ty_probe_arr, ctx->ty_uint, c->u_2);
            emit_op2(wb, OpTypeStruct, c->ty_probe_struct, c->ty_probe_arr);
            emit_op3(wb, OpTypePointer, c->ty_probe_ptr_struct, StorageClass_PhysicalStorageBuffer, c->ty_probe_struct);
            emit_op3(wb, OpTypePointer, c->ty_probe_ptr_uint, StorageClass_PhysicalStorageBuffer, ctx->ty_uint);
            emit_op3(wb, OpConstant, ctx->ty_float, c->f_0p125, float_to_bits(0.125f));
            emit_op3(wb, OpConstant, ctx->ty_float, c->f_0p005, float_to_bits(0.005f));
            emit_op3(wb, OpConstant, ctx->ty_float, c->f_0p002, float_to_bits(0.002f));
        }
    }
}

static void emit_probe_extension(word_buf_t *wb) {
    /* "SPV_KHR_physical_storage_buffer\0" = 32 bytes = 8 little-endian uint32 words */
    static const char ext_name[32] = "SPV_KHR_physical_storage_buffer";
    uint32_t words[9];
    words[0] = (9u << 16) | OpExtension;
    memcpy(&words[1], ext_name, 32);
    wb_push_slice(wb, words, 9);
}

static void emit_probe_decorations(word_buf_t *wb, const fresh_consts_t *c) {
    emit_op3(wb, OpDecorate, c->ty_probe_arr, Dec_ArrayStride, 4u);
    emit_op2(wb, OpDecorate, c->ty_probe_struct, Dec_Block);
    emit_op4(wb, OpMemberDecorate, c->ty_probe_struct, 0u, Dec_Offset, 0u);
}

/* Emit a center-pixel gated store into probe_gpu_addr[is_oog ? 0 : 1] = 1u.
 * Runs only on ~10-20 pixels per rendered eye so GPU bandwidth impact is negligible. */
static void emit_probe_write(word_buf_t *wb, const spv_ctx_t *ctx, const fresh_consts_t *c,
                             uint32_t *next_id, uint32_t uv_id, uint32_t is_oog_id) {
    uint32_t uvx = alloc_id(next_id), uvy = alloc_id(next_id);
    uint32_t dx_raw = alloc_id(next_id), dx = alloc_id(next_id), x_ok = alloc_id(next_id);
    uint32_t dy1_raw = alloc_id(next_id), dy1 = alloc_id(next_id), y1_ok = alloc_id(next_id);
    uint32_t dy2_raw = alloc_id(next_id), dy2 = alloc_id(next_id), y2_ok = alloc_id(next_id);
    uint32_t y_ok = alloc_id(next_id), do_probe = alloc_id(next_id);
    uint32_t write_lbl = alloc_id(next_id), done_lbl = alloc_id(next_id);

    emit_op4(wb, OpCompositeExtract, ctx->ty_float, uvx, uv_id, 0u);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, uvy, uv_id, 1u);
    emit_op4(wb, OpFSub, ctx->ty_float, dx_raw, uvx, c->f_0p5);
    emit_op5(wb, OpExtInst, ctx->ty_float, dx, ctx->glsl_ext_id, GLSL_FAbs, dx_raw);
    emit_op4(wb, OpFOrdLessThan, ctx->ty_bool, x_ok, dx, c->f_0p005);

    emit_op4(wb, OpFSub, ctx->ty_float, dy1_raw, uvy, c->f_0p125);
    emit_op5(wb, OpExtInst, ctx->ty_float, dy1, ctx->glsl_ext_id, GLSL_FAbs, dy1_raw);
    emit_op4(wb, OpFOrdLessThan, ctx->ty_bool, y1_ok, dy1, c->f_0p002);

    emit_op4(wb, OpFSub, ctx->ty_float, dy2_raw, uvy, c->f_0p5);
    emit_op5(wb, OpExtInst, ctx->ty_float, dy2, ctx->glsl_ext_id, GLSL_FAbs, dy2_raw);
    emit_op4(wb, OpFOrdLessThan, ctx->ty_bool, y2_ok, dy2, c->f_0p002);

    emit_op4(wb, OpLogicalOr, ctx->ty_bool, y_ok, y1_ok, y2_ok);
    emit_op4(wb, OpLogicalAnd, ctx->ty_bool, do_probe, x_ok, y_ok);

    emit_op2(wb, OpSelectionMerge, done_lbl, 0u);
    emit_op3(wb, OpBranchConditional, do_probe, write_lbl, done_lbl);

    emit_op1(wb, OpLabel, write_lbl);
    uint32_t base_ptr = alloc_id(next_id);
    uint32_t slot_idx = alloc_id(next_id);
    uint32_t elem_ptr = alloc_id(next_id);
    emit_op3(wb, OpBitcast, c->ty_probe_ptr_struct, base_ptr, c->v2u_addr);
    emit_op5(wb, OpSelect, ctx->ty_int, slot_idx, is_oog_id, c->i_0, c->i_1);
    emit_op5(wb, OpAccessChain, c->ty_probe_ptr_uint, elem_ptr, base_ptr, c->i_0, slot_idx);
    emit_op4(wb, OpStore, elem_ptr, c->u_1, MemAccess_Aligned, 4u);
    emit_op1(wb, OpBranch, done_lbl);

    emit_op1(wb, OpLabel, done_lbl);
}

/* Emit raw unclamped B_srgb = Y + 1.8556 * (U - 0.501960814) where sample.g=Y, sample.b=U */
static uint32_t emit_raw_b(word_buf_t *wb, const spv_ctx_t *ctx, const fresh_consts_t *c,
                           uint32_t *next_id, uint32_t sample_v4) {
    uint32_t sy = alloc_id(next_id);
    uint32_t su = alloc_id(next_id);
    uint32_t cb = alloc_id(next_id);
    uint32_t prod = alloc_id(next_id);
    uint32_t rb = alloc_id(next_id);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, sy, sample_v4, 1u);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, su, sample_v4, 2u);
    emit_op4(wb, OpFSub, ctx->ty_float, cb, su, c->f_cb_off);
    emit_op4(wb, OpFMul, ctx->ty_float, prod, cb, c->f_cb_b_coef);
    emit_op4(wb, OpFAdd, ctx->ty_float, rb, sy, prod);
    return rb;
}

/* Emit metric M = sample.r - 1.1785 * sample.b (where Vulkan YCbCr .r=V, .g=Y, .b=U) */
static uint32_t emit_oog_metric(word_buf_t *wb, const spv_ctx_t *ctx, const fresh_consts_t *c,
                                uint32_t *next_id, uint32_t sample_v4) {
    uint32_t sr = alloc_id(next_id);
    uint32_t sb = alloc_id(next_id);
    uint32_t prod = alloc_id(next_id);
    uint32_t m = alloc_id(next_id);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, sr, sample_v4, 0u);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, sb, sample_v4, 2u);
    emit_op4(wb, OpFMul, ctx->ty_float, prod, c->f_slope, sb);
    emit_op4(wb, OpFSub, ctx->ty_float, m, sr, prod);
    return m;
}

/* Emit magic check: creates fresh local OpSampledImage in the current basic block
 * (SPIR-V rule: OpSampledImage must be consumed in the same block it is defined). */
static uint32_t emit_magic_check(word_buf_t *wb, const spv_ctx_t *ctx, const fresh_consts_t *c,
                                 uint32_t *next_id, uint32_t img_id) {
    uint32_t samp = alloc_id(next_id);
    uint32_t simg = alloc_id(next_id);
    uint32_t msamp = alloc_id(next_id);
    emit_op3(wb, OpLoad, ctx->ty_sampler, samp, ctx->var_b25);
    emit_op4(wb, OpSampledImage, ctx->ty_sampled_img, simg, img_id, samp);
    emit_op6(wb, OpImageSampleExplicitLod, ctx->ty_v4float, msamp, simg, c->v2_magic_uv, ImageOp_Lod, ctx->const_float_0);
    uint32_t mm = emit_oog_metric(wb, ctx, c, next_id, msamp);
    uint32_t is_oog = alloc_id(next_id);
    emit_op4(wb, OpFOrdLessThan, ctx->ty_bool, is_oog, mm, c->f_magic_thr);
    return is_oog;
}

/* Emit the branchless 4-tap + 8-outer-probe OOG-YUV block for distort_ck[_dr].
 * - Interior pixels (!near_edge): return Valve's exact untouched center sRGB (vec4(rgb, 1)).
 * - Border pixels: catch true sentinel and HEVC-deblocked dark-red transitions.
 *     * Reconstruct anti-aliased premultiplied RGBA from local foreground taps only.
 */
static void emit_distort_oog_block(word_buf_t *wb, const spv_ctx_t *ctx, const fresh_consts_t *c,
                                   uint32_t *next_id, const ck_site_t *site) {
    emit_op1(wb, OpLabel, site->oog_lbl);

    /* Query texture size -> vec2 texSize */
    uint32_t sz_u = alloc_id(next_id);
    uint32_t sz_ux = alloc_id(next_id);
    uint32_t sz_uy = alloc_id(next_id);
    uint32_t sz_fx = alloc_id(next_id);
    uint32_t sz_fy = alloc_id(next_id);
    uint32_t tex_sz = alloc_id(next_id);
    emit_op4(wb, OpImageQuerySizeLod, ctx->ty_v2uint, sz_u, site->img_id, c->i_0);
    emit_op4(wb, OpCompositeExtract, ctx->ty_uint, sz_ux, sz_u, 0u);
    emit_op4(wb, OpCompositeExtract, ctx->ty_uint, sz_uy, sz_u, 1u);
    emit_op3(wb, OpConvertUToF, ctx->ty_float, sz_fx, sz_ux);
    emit_op3(wb, OpConvertUToF, ctx->ty_float, sz_fy, sz_uy);
    emit_op4(wb, OpCompositeConstruct, ctx->ty_v2float, tex_sz, sz_fx, sz_fy);

    /* pix = uv * texSize
     * q   = (pix - 1.0) * 0.5
     * fl  = floor(q)
     * c0  = fl * 2.0 + 1.0
     * c1  = c0 + 2.0
     * w   = clamp(q - fl, 0.0, 1.0)
     */
    uint32_t pix = alloc_id(next_id);
    uint32_t pix_m1 = alloc_id(next_id);
    uint32_t q = alloc_id(next_id);
    uint32_t fl = alloc_id(next_id);
    uint32_t fl2 = alloc_id(next_id);
    uint32_t c0 = alloc_id(next_id);
    uint32_t c1 = alloc_id(next_id);
    uint32_t frac = alloc_id(next_id);
    uint32_t wv = alloc_id(next_id);

    emit_op4(wb, OpFMul, ctx->ty_v2float, pix, site->uv_id, tex_sz);
    emit_op4(wb, OpFSub, ctx->ty_v2float, pix_m1, pix, c->v2_1);
    emit_op4(wb, OpFMul, ctx->ty_v2float, q, pix_m1, c->v2_0p5);
    emit_op5(wb, OpExtInst, ctx->ty_v2float, fl, ctx->glsl_ext_id, GLSL_Floor, q);
    emit_op4(wb, OpFMul, ctx->ty_v2float, fl2, fl, c->v2_2);
    emit_op4(wb, OpFAdd, ctx->ty_v2float, c0, fl2, c->v2_1);
    emit_op4(wb, OpFAdd, ctx->ty_v2float, c1, c0, c->v2_2);
    emit_op4(wb, OpFSub, ctx->ty_v2float, frac, q, fl);
    {
        uint32_t ops[8] = {
            (8u << 16) | OpExtInst, ctx->ty_v2float, wv, ctx->glsl_ext_id, GLSL_FClamp, frac, c->v2_0, c->v2_1
        };
        wb_push_slice(wb, ops, 8);
    }

    uint32_t c0x = alloc_id(next_id), c0y = alloc_id(next_id);
    uint32_t c1x = alloc_id(next_id), c1y = alloc_id(next_id);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, c0x, c0, 0u);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, c0y, c0, 1u);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, c1x, c1, 0u);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, c1y, c1, 1u);

    uint32_t p10 = alloc_id(next_id), p01 = alloc_id(next_id);
    emit_op4(wb, OpCompositeConstruct, ctx->ty_v2float, p10, c1x, c0y);
    emit_op4(wb, OpCompositeConstruct, ctx->ty_v2float, p01, c0x, c1y);

    uint32_t local_samp = alloc_id(next_id);
    uint32_t local_simg = alloc_id(next_id);
    emit_op3(wb, OpLoad, ctx->ty_sampler, local_samp, ctx->var_b25);
    emit_op4(wb, OpSampledImage, ctx->ty_sampled_img, local_simg, site->img_id, local_samp);

    /* Sample 4 inner chroma centers */
    uint32_t p_arr[4] = { c0, p10, p01, c1 };
    uint32_t s[4], sm[4], srb[4], is_true_s[4];
    for (int k = 0; k < 4; k++) {
        uint32_t uvk = alloc_id(next_id);
        emit_op4(wb, OpFDiv, ctx->ty_v2float, uvk, p_arr[k], tex_sz);
        s[k] = alloc_id(next_id);
        emit_op6(wb, OpImageSampleExplicitLod, ctx->ty_v4float, s[k], local_simg, uvk, ImageOp_Lod, c->f_0);
        sm[k] = emit_oog_metric(wb, ctx, c, next_id, s[k]);
        srb[k] = emit_raw_b(wb, ctx, c, next_id, s[k]);
        is_true_s[k] = alloc_id(next_id);
        emit_op4(wb, OpFOrdGreaterThan, ctx->ty_bool, is_true_s[k], sm[k], c->f_key_thr);
    }

    /* Outer probes detect a nearby key only. Ranking them by minimum M would
     * select the strongest B-R contrast, spreading blue icons into the border. */
    uint32_t off_arr[8] = {
        c->v2_m4x, c->v2_p4x, c->v2_m4y, c->v2_p4y,
        c->v2_m5m5, c->v2_p5m5, c->v2_m5p5, c->v2_p5p5
    };
    uint32_t outer_key = 0;
    for (int k = 0; k < 8; k++) {
        uint32_t pk = alloc_id(next_id);
        uint32_t uvk = alloc_id(next_id);
        emit_op4(wb, OpFAdd, ctx->ty_v2float, pk, pix, off_arr[k]);
        emit_op4(wb, OpFDiv, ctx->ty_v2float, uvk, pk, tex_sz);
        uint32_t probe = alloc_id(next_id), is_key = alloc_id(next_id);
        emit_op6(wb, OpImageSampleExplicitLod, ctx->ty_v4float, probe, local_simg, uvk, ImageOp_Lod, c->f_0);
        uint32_t m = emit_oog_metric(wb, ctx, c, next_id, probe);
        emit_op4(wb, OpFOrdGreaterThan, ctx->ty_bool, is_key, m, c->f_key_thr);
        if (k == 0) {
            outer_key = is_key;
        } else {
            uint32_t nxt = alloc_id(next_id);
            emit_op4(wb, OpLogicalOr, ctx->ty_bool, nxt, outer_key, is_key);
            outer_key = nxt;
        }
    }

    /* near_edge = any of the 12 taps (4 inner + 8 outer) is a true sentinel */
    uint32_t ns01 = alloc_id(next_id), ns23 = alloc_id(next_id), ns = alloc_id(next_id);
    uint32_t near_edge = alloc_id(next_id);
    emit_op4(wb, OpLogicalOr, ctx->ty_bool, ns01, is_true_s[0], is_true_s[1]);
    emit_op4(wb, OpLogicalOr, ctx->ty_bool, ns23, is_true_s[2], is_true_s[3]);
    emit_op4(wb, OpLogicalOr, ctx->ty_bool, ns, ns01, ns23);
    emit_op4(wb, OpLogicalOr, ctx->ty_bool, near_edge, ns, outer_key);

    /* Deblocked key blocks retain near-zero Y. Saturated red icon blocks
     * can also have negative reconstructed blue after HEVC, but higher Y. */
    uint32_t opf[4];
    for (int k = 0; k < 4; k++) {
        uint32_t m_hi = alloc_id(next_id), b_lo = alloc_id(next_id), smr0 = alloc_id(next_id), smr = alloc_id(next_id);
        uint32_t y = alloc_id(next_id), dark = alloc_id(next_id), candidate = alloc_id(next_id);
        uint32_t is_key = alloc_id(next_id);
        emit_op4(wb, OpFOrdGreaterThan, ctx->ty_bool, m_hi, sm[k], c->f_smear_m);
        emit_op4(wb, OpFOrdLessThan, ctx->ty_bool, b_lo, srb[k], c->f_smear_rawb);
        emit_op4(wb, OpLogicalAnd, ctx->ty_bool, smr0, m_hi, b_lo);
        emit_op4(wb, OpCompositeExtract, ctx->ty_float, y, s[k], 1u);
        emit_op4(wb, OpFOrdLessThan, ctx->ty_bool, dark, y, c->f_key_luma);
        emit_op4(wb, OpLogicalAnd, ctx->ty_bool, candidate, dark, smr0);
        emit_op4(wb, OpLogicalAnd, ctx->ty_bool, smr, near_edge, candidate);
        emit_op4(wb, OpLogicalOr, ctx->ty_bool, is_key, is_true_s[k], smr);
        opf[k] = alloc_id(next_id);
        emit_op5(wb, OpSelect, ctx->ty_float, opf[k], is_key, c->f_0, c->f_1);
    }

    /* op_sum = opf[0] + opf[1] + opf[2] + opf[3] */
    uint32_t op01 = alloc_id(next_id), op23 = alloc_id(next_id), op_sum = alloc_id(next_id);
    emit_op4(wb, OpFAdd, ctx->ty_float, op01, opf[0], opf[1]);
    emit_op4(wb, OpFAdd, ctx->ty_float, op23, opf[2], opf[3]);
    emit_op4(wb, OpFAdd, ctx->ty_float, op_sum, op01, op23);

    /* Bilinear weights w00, w10, w01, w11 */
    uint32_t wx = alloc_id(next_id), wy = alloc_id(next_id);
    uint32_t omx = alloc_id(next_id), omy = alloc_id(next_id);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, wx, wv, 0u);
    emit_op4(wb, OpCompositeExtract, ctx->ty_float, wy, wv, 1u);
    emit_op4(wb, OpFSub, ctx->ty_float, omx, c->f_1, wx);
    emit_op4(wb, OpFSub, ctx->ty_float, omy, c->f_1, wy);

    uint32_t bw[4];
    bw[0] = alloc_id(next_id); emit_op4(wb, OpFMul, ctx->ty_float, bw[0], omx, omy);
    bw[1] = alloc_id(next_id); emit_op4(wb, OpFMul, ctx->ty_float, bw[1], wx, omy);
    bw[2] = alloc_id(next_id); emit_op4(wb, OpFMul, ctx->ty_float, bw[2], omx, wy);
    bw[3] = alloc_id(next_id); emit_op4(wb, OpFMul, ctx->ty_float, bw[3], wx, wy);

    /* alpha = sum(bw[k] * opf[k]) */
    uint32_t ap[4];
    for (int k = 0; k < 4; k++) {
        ap[k] = alloc_id(next_id);
        emit_op4(wb, OpFMul, ctx->ty_float, ap[k], bw[k], opf[k]);
    }
    uint32_t a01 = alloc_id(next_id), a23 = alloc_id(next_id), alpha = alloc_id(next_id);
    emit_op4(wb, OpFAdd, ctx->ty_float, a01, ap[0], ap[1]);
    emit_op4(wb, OpFAdd, ctx->ty_float, a23, ap[2], ap[3]);
    emit_op4(wb, OpFAdd, ctx->ty_float, alpha, a01, a23);

    /* Opaque-only color weights: cw[k] = (bw[k] + eps) * opf[k] */
    uint32_t cw[4], yuv_acc[4];
    for (int k = 0; k < 4; k++) {
        uint32_t bwe = alloc_id(next_id);
        emit_op4(wb, OpFAdd, ctx->ty_float, bwe, bw[k], c->f_eps);
        cw[k] = alloc_id(next_id);
        emit_op4(wb, OpFMul, ctx->ty_float, cw[k], bwe, opf[k]);

        uint32_t yuv_k = alloc_id(next_id);
        {
            uint32_t shuf[8] = {
                (8u << 16) | OpVectorShuffle, ctx->ty_v3float, yuv_k, s[k], s[k], 1u, 2u, 0u
            };
            wb_push_slice(wb, shuf, 8);
        }
        yuv_acc[k] = alloc_id(next_id);
        emit_op4(wb, OpVectorTimesScalar, ctx->ty_v3float, yuv_acc[k], yuv_k, cw[k]);
    }
    uint32_t cw01 = alloc_id(next_id), cw23 = alloc_id(next_id), cw_sum_raw = alloc_id(next_id), cw_sum = alloc_id(next_id);
    emit_op4(wb, OpFAdd, ctx->ty_float, cw01, cw[0], cw[1]);
    emit_op4(wb, OpFAdd, ctx->ty_float, cw23, cw[2], cw[3]);
    emit_op4(wb, OpFAdd, ctx->ty_float, cw_sum_raw, cw01, cw23);
    emit_op6(wb, OpExtInst, ctx->ty_float, cw_sum, ctx->glsl_ext_id, GLSL_FMax, cw_sum_raw, c->f_eps);

    uint32_t y01 = alloc_id(next_id), y23 = alloc_id(next_id), ysum = alloc_id(next_id);
    uint32_t inv_cw = alloc_id(next_id), yuv_fg = alloc_id(next_id);
    emit_op4(wb, OpFAdd, ctx->ty_v3float, y01, yuv_acc[0], yuv_acc[1]);
    emit_op4(wb, OpFAdd, ctx->ty_v3float, y23, yuv_acc[2], yuv_acc[3]);
    emit_op4(wb, OpFAdd, ctx->ty_v3float, ysum, y01, y23);
    emit_op4(wb, OpFDiv, ctx->ty_float, inv_cw, c->f_1, cw_sum);
    emit_op4(wb, OpVectorTimesScalar, ctx->ty_v3float, yuv_fg, ysum, inv_cw);

    /* For fully opaque footprints retain Valve's original center sample,
     * including full-resolution luma. Mixed footprints use only foreground. */
    uint32_t is_all_op = alloc_id(next_id);
    emit_op4(wb, OpFOrdGreaterThan, ctx->ty_bool, is_all_op, op_sum, c->f_3p5);
    uint32_t yuv_sub = alloc_id(next_id), rgb_raw = alloc_id(next_id), rgb_clamped = alloc_id(next_id);
    emit_op4(wb, OpFSub, ctx->ty_v3float, yuv_sub, yuv_fg, site->yuv_off_id);
    emit_op4(wb, OpMatrixTimesVector, ctx->ty_v3float, rgb_raw, site->bt709_mat_id, yuv_sub);
    {
        uint32_t clamp_ops[8] = {
            (8u << 16) | OpExtInst, ctx->ty_v3float, rgb_clamped, ctx->glsl_ext_id, GLSL_FClamp, rgb_raw, c->v3_0, c->v3_1
        };
        wb_push_slice(wb, clamp_ops, 8);
    }
    uint32_t yuv[3], raw[3], color[3];
    for (uint32_t k = 0; k < 3; k++) {
        uint32_t center = alloc_id(next_id), fg = alloc_id(next_id);
        uint32_t rgb = alloc_id(next_id), edge = alloc_id(next_id), clamped = alloc_id(next_id);
        yuv[k] = alloc_id(next_id);
        raw[k] = alloc_id(next_id);
        color[k] = alloc_id(next_id);
        emit_op4(wb, OpCompositeExtract, ctx->ty_float, center, site->raw_id, (k + 1) % 3);
        emit_op4(wb, OpCompositeExtract, ctx->ty_float, fg, yuv_fg, k);
        emit_op5(wb, OpSelect, ctx->ty_float, yuv[k], is_all_op, center, fg);
        emit_op4(wb, OpCompositeExtract, ctx->ty_float, rgb, site->rgb_id, k);
        emit_op4(wb, OpCompositeExtract, ctx->ty_float, edge, rgb_raw, k);
        emit_op4(wb, OpCompositeExtract, ctx->ty_float, clamped, rgb_clamped, k);
        emit_op5(wb, OpSelect, ctx->ty_float, raw[k], is_all_op, rgb, edge);
        emit_op5(wb, OpSelect, ctx->ty_float, color[k], is_all_op, rgb, clamped);
    }

    /* Mixing neutral UV with the key traces U+V=1, V>U. Require an actual
     * gamut violation in the same direction, allowing for codec noise. Only
     * neutralize this local smear; never import a distant pixel's chroma. */
    uint32_t sum = alloc_id(next_id), delta = alloc_id(next_id), distance = alloc_id(next_id);
    uint32_t aligned = alloc_id(next_id), red = alloc_id(next_id), axis = alloc_id(next_id);
    uint32_t high = alloc_id(next_id), low = alloc_id(next_id), invalid = alloc_id(next_id);
    uint32_t smear = alloc_id(next_id), repair = alloc_id(next_id);
    emit_op4(wb, OpFAdd, ctx->ty_float, sum, yuv[1], yuv[2]);
    emit_op4(wb, OpFSub, ctx->ty_float, delta, sum, c->f_1);
    emit_op5(wb, OpExtInst, ctx->ty_float, distance, ctx->glsl_ext_id, GLSL_FAbs, delta);
    emit_op4(wb, OpFOrdLessThan, ctx->ty_bool, aligned, distance, c->f_axis_tol);
    emit_op4(wb, OpFOrdGreaterThan, ctx->ty_bool, red, yuv[2], yuv[1]);
    emit_op4(wb, OpLogicalAnd, ctx->ty_bool, axis, aligned, red);
    emit_op4(wb, OpFOrdGreaterThan, ctx->ty_bool, high, raw[0], c->f_max_r);
    emit_op4(wb, OpFOrdLessThan, ctx->ty_bool, low, raw[2], c->f_min_b);
    emit_op4(wb, OpLogicalOr, ctx->ty_bool, invalid, high, low);
    emit_op4(wb, OpLogicalAnd, ctx->ty_bool, smear, invalid, axis);
    emit_op4(wb, OpLogicalAnd, ctx->ty_bool, repair, near_edge, smear);

    /* All-key footprints already have alpha zero and a finite foreground
     * (cw_sum is bounded below). Force exact alpha one for opaque pixels. */
    uint32_t coverage = alloc_id(next_id), premul[3];
    emit_op5(wb, OpSelect, ctx->ty_float, coverage, is_all_op, c->f_1, alpha);
    for (int k = 0; k < 3; k++) {
        uint32_t channel = alloc_id(next_id);
        premul[k] = alloc_id(next_id);
        emit_op5(wb, OpSelect, ctx->ty_float, channel, repair, yuv[0], color[k]);
        emit_op4(wb, OpFMul, ctx->ty_float, premul[k], channel, coverage);
    }
    emit_op6(wb, OpCompositeConstruct, ctx->ty_v4float, site->oog_val_id,
             premul[0], premul[1], premul[2], coverage);

    emit_op1(wb, OpBranch, site->outer_merge_lbl);
}

/* For fsharp_vr_se2_ck_ps: sample 8 probes (cardinal +/-4px + diagonal +/-5px) using
 * Binding 5[2].xy (invTexSize) and return true if ANY probe hits a true sentinel. */
static uint32_t emit_fsharp_near_edge(word_buf_t *wb, const spv_ctx_t *ctx, const fresh_consts_t *c,
                                      uint32_t *next_id) {
    uint32_t ptr = alloc_id(next_id);
    uint32_t sz4 = alloc_id(next_id);
    uint32_t inv_xy = alloc_id(next_id);
    uint32_t samp = alloc_id(next_id);
    uint32_t simg = alloc_id(next_id);

    emit_op4(wb, OpAccessChain, ctx->ty_ptr_u_v4float, ptr, ctx->var_b5, ctx->const_int_2);
    emit_op3(wb, OpLoad, ctx->ty_v4float, sz4, ptr);
    {
        uint32_t shuf[7] = { (7u << 16) | OpVectorShuffle, ctx->ty_v2float, inv_xy, sz4, sz4, 0u, 1u };
        wb_push_slice(wb, shuf, 7);
    }
    emit_op3(wb, OpLoad, ctx->ty_sampler, samp, ctx->var_b25);
    emit_op4(wb, OpSampledImage, ctx->ty_sampled_img, simg, ctx->fsharp_simg0_id, samp);

    uint32_t off_arr[8] = {
        c->v2_m4x, c->v2_p4x, c->v2_m4y, c->v2_p4y,
        c->v2_m5m5, c->v2_p5m5, c->v2_m5p5, c->v2_p5p5
    };
    uint32_t hall = 0;
    for (int k = 0; k < 8; k++) {
        uint32_t duv = alloc_id(next_id);
        uint32_t uvk = alloc_id(next_id);
        uint32_t sk = alloc_id(next_id);
        emit_op4(wb, OpFMul, ctx->ty_v2float, duv, off_arr[k], inv_xy);
        emit_op4(wb, OpFAdd, ctx->ty_v2float, uvk, ctx->fsharp_uv0_id, duv);
        emit_op6(wb, OpImageSampleExplicitLod, ctx->ty_v4float, sk, simg, uvk, ImageOp_Lod, ctx->const_float_0);
        uint32_t mk = emit_oog_metric(wb, ctx, c, next_id, sk);
        uint32_t hit = alloc_id(next_id);
        emit_op4(wb, OpFOrdGreaterThan, ctx->ty_bool, hit, mk, c->f_key_thr);
        if (k == 0) {
            hall = hit;
        } else {
            uint32_t nxt = alloc_id(next_id);
            emit_op4(wb, OpLogicalOr, ctx->ty_bool, nxt, hall, hit);
            hall = nxt;
        }
    }
    return hall;
}

int passtrue_validate_spirv_basic(const uint32_t *words, size_t word_count) {
    if (!words || word_count < 5) return 0;
    if (words[0] != SPV_MAGIC || words[4] != 0) return 0;
    uint32_t bound = words[3];
    if (bound < 2 || bound > 1000000u) return 0;

    size_t i = 5;
    int func_depth = 0;
    while (i < word_count) {
        uint32_t hdr = words[i];
        uint16_t wc = (uint16_t)(hdr >> 16);
        uint16_t op = (uint16_t)(hdr & 0xffffu);
        if (wc == 0 || i + wc > word_count) return 0;
        if (op == OpFunction) func_depth++;
        else if (op == OpFunctionEnd) {
            func_depth--;
            if (func_depth < 0) return 0;
        }
        /* Check result/label IDs for common ops stay strictly < bound */
        if (op == OpLabel && (wc != 2 || words[i + 1] == 0 || words[i + 1] >= bound)) return 0;
        if (op == OpBranch && (wc != 2 || words[i + 1] == 0 || words[i + 1] >= bound)) return 0;
        if (op == OpBranchConditional && (wc < 4 || words[i + 1] >= bound || words[i + 2] >= bound || words[i + 3] >= bound)) return 0;
        if (op == OpSelectionMerge && (wc != 3 || words[i + 1] == 0 || words[i + 1] >= bound)) return 0;
        if (op == OpPhi && ((wc < 3) || ((wc - 3) % 2 != 0))) return 0;
        i += wc;
    }
    return (i == word_count && func_depth == 0) ? 1 : 0;
}

passtrue_spv_status_t passtrue_patch_spirv(
    const uint32_t *in_words,
    size_t in_word_count,
    uint32_t **out_words,
    size_t *out_word_count,
    passtrue_shader_kind_t *out_kind,
    char *reason_buf,
    size_t reason_buf_size
) {
    return passtrue_patch_spirv_ex(
        in_words, in_word_count, 0,
        out_words, out_word_count, out_kind,
        reason_buf, reason_buf_size
    );
}

passtrue_spv_status_t passtrue_patch_spirv_ex(
    const uint32_t *in_words,
    size_t in_word_count,
    uint64_t probe_gpu_addr,
    uint32_t **out_words,
    size_t *out_word_count,
    passtrue_shader_kind_t *out_kind,
    char *reason_buf,
    size_t reason_buf_size
) {
    if (out_words) *out_words = NULL;
    if (out_word_count) *out_word_count = 0;
    if (out_kind) *out_kind = PASSTRUE_SHADER_NONE;

    if (!in_words || !out_words || !out_word_count || in_word_count < 5 ||
        in_words[0] != SPV_MAGIC || in_words[4] != 0) {
        set_reason(reason_buf, reason_buf_size, "invalid SPIR-V header");
        return PASSTRUE_SPV_ERR_INVALID;
    }

    uint32_t bound = in_words[3];
    if (bound < 2 || bound > 500000u) {
        set_reason(reason_buf, reason_buf_size, "unexpected SPIR-V ID bound");
        return PASSTRUE_SPV_ERR_INVALID;
    }

    spv_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.words = in_words;
    ctx.word_count = in_word_count;
    ctx.bound = bound;
    ctx.last_cap_idx = (size_t)-1;
    ctx.first_type_idx = (size_t)-1;
    ctx.first_func_idx = (size_t)-1;
    ctx.fsharp_magic_after_idx = (size_t)-1;
    ctx.probe_gpu_addr = probe_gpu_addr;

    if (!parse_instructions(in_words, in_word_count, &ctx.insts, &ctx.inst_count)) {
        set_reason(reason_buf, reason_buf_size, "malformed SPIR-V instruction stream");
        return PASSTRUE_SPV_ERR_INVALID;
    }

    id_info_t *info = (id_info_t *)calloc(bound, sizeof(id_info_t));
    if (!info) {
        free(ctx.insts);
        set_reason(reason_buf, reason_buf_size, "OOM");
        return PASSTRUE_SPV_ERR_INVALID;
    }

    /* Pass 1: collect capabilities, imports, entry point, decorations, types, constants */
    size_t switch_count = 0;
    for (size_t i = 0; i < ctx.inst_count; i++) {
        const uint32_t *w = in_words + ctx.insts[i].word_off;
        uint16_t op = ctx.insts[i].op;
        uint16_t wc = ctx.insts[i].wc;

        if (op == OpFunction && ctx.first_func_idx == (size_t)-1) {
            ctx.first_func_idx = i;
        }
        if (ctx.first_type_idx == (size_t)-1 &&
            ((op >= OpTypeVoid && op <= OpTypeFunction) ||
             (op >= OpConstantTrue && op <= OpConstantNull) ||
             op == OpVariable)) {
            ctx.first_type_idx = i;
        }
        if (op == OpSwitch) {
            switch_count++;
        }

        switch (op) {
        case OpCapability:
            ctx.last_cap_idx = i;
            if (wc >= 2 && w[1] == Cap_ImageQuery) ctx.has_image_query = true;
            if (wc >= 2 && w[1] == Cap_PhysicalStorageBufferAddresses) ctx.has_psb_cap = true;
            break;
        case OpExtension:
            if (wc >= 2 && strcmp((const char *)&w[1], "SPV_KHR_physical_storage_buffer") == 0) {
                ctx.has_psb_ext = true;
            }
            break;
        case OpExtInstImport:
            if (wc >= 3 && strcmp((const char *)&w[2], "GLSL.std.450") == 0) {
                ctx.glsl_ext_id = w[1];
            }
            break;
        case OpEntryPoint:
            if (wc >= 4 && w[1] == ExecModel_Fragment) {
                ctx.is_fragment = true;
            }
            break;
        case OpDecorate:
            if (wc >= 4 && w[1] < bound) {
                if (w[2] == Dec_Binding) {
                    info[w[1]].binding = w[3];
                    info[w[1]].has_binding = true;
                } else if (w[2] == Dec_DescriptorSet) {
                    info[w[1]].desc_set = w[3];
                    info[w[1]].has_desc_set = true;
                }
            }
            break;
        case OpTypeBool:
            if (wc == 2 && w[1] < bound) { info[w[1]].op = op; ctx.ty_bool = w[1]; }
            break;
        case OpTypeFloat:
            if (wc == 3 && w[1] < bound) {
                info[w[1]].op = op; info[w[1]].v0 = w[2];
                if (w[2] == 32) ctx.ty_float = w[1];
            }
            break;
        case OpTypeInt:
            if (wc == 4 && w[1] < bound) {
                info[w[1]].op = op; info[w[1]].v0 = w[2]; info[w[1]].v1 = w[3];
                if (w[2] == 32 && w[3] == 0) ctx.ty_uint = w[1];
                if (w[2] == 32 && w[3] == 1) ctx.ty_int = w[1];
            }
            break;
        case OpTypeVector:
            if (wc == 4 && w[1] < bound) {
                info[w[1]].op = op; info[w[1]].type_id = w[2]; info[w[1]].v0 = w[3];
                if (w[2] == ctx.ty_float) {
                    if (w[3] == 2) ctx.ty_v2float = w[1];
                    else if (w[3] == 3) ctx.ty_v3float = w[1];
                    else if (w[3] == 4) ctx.ty_v4float = w[1];
                } else if (w[2] == ctx.ty_uint && w[3] == 2) {
                    ctx.ty_v2uint = w[1];
                }
            }
            break;
        case OpTypeMatrix:
            if (wc == 4 && w[1] < bound) {
                info[w[1]].op = op; info[w[1]].type_id = w[2]; info[w[1]].v0 = w[3];
                if (w[2] == ctx.ty_v3float && w[3] == 3) ctx.ty_mat3 = w[1];
            }
            break;
        case OpTypeImage:
            if (wc >= 9 && w[1] < bound) {
                info[w[1]].op = op; info[w[1]].type_id = w[2];
                if (w[2] == ctx.ty_float && w[3] == 1) ctx.ty_img2d = w[1];
            }
            break;
        case OpTypeSampler:
            if (wc == 2 && w[1] < bound) { info[w[1]].op = op; ctx.ty_sampler = w[1]; }
            break;
        case OpTypeSampledImage:
            if (wc == 3 && w[1] < bound) {
                info[w[1]].op = op; info[w[1]].type_id = w[2];
                if (w[2] == ctx.ty_img2d) ctx.ty_sampled_img = w[1];
            }
            break;
        case OpTypePointer:
            if (wc == 4 && w[1] < bound) {
                info[w[1]].op = op; info[w[1]].v0 = w[2]; info[w[1]].type_id = w[3];
                if (w[2] == 2u && w[3] == ctx.ty_v4float) ctx.ty_ptr_u_v4float = w[1]; /* StorageClass Uniform = 2 */
            }
            break;
        case OpConstant:
            if (wc == 4 && w[2] < bound) {
                info[w[2]].op = op; info[w[2]].type_id = w[1]; info[w[2]].v0 = w[3];
                if (w[1] == ctx.ty_float && feq(bits_to_float(w[3]), 0.0f, 0.0f)) {
                    ctx.const_float_0 = w[2];
                } else if (w[1] == ctx.ty_int && w[3] == 0u) {
                    ctx.const_int_0 = w[2];
                } else if (w[1] == ctx.ty_int && w[3] == 2u) {
                    ctx.const_int_2 = w[2];
                }
            }
            break;
        case OpConstantComposite:
            if (wc == 6 && w[2] < bound) {
                info[w[2]].op = op; info[w[2]].type_id = w[1];
                info[w[2]].v0 = w[3]; info[w[2]].v1 = w[4]; info[w[2]].v2 = w[5];
                if (w[1] == ctx.ty_v3float &&
                    is_const_vec3(info, bound, w[2], 0.0f, 0.501960814f, 0.501960814f, 2e-3f)) {
                    ctx.yuv_off_const = w[2];
                } else if (w[1] == ctx.ty_mat3 && is_bt709_mat3(info, bound, w[2])) {
                    ctx.bt709_mat_const = w[2];
                }
            }
            break;
        case OpVariable:
            if (wc >= 4 && w[2] < bound) {
                info[w[2]].op = op; info[w[2]].type_id = w[1]; info[w[2]].v0 = w[3];
                if (info[w[2]].has_binding && (!info[w[2]].has_desc_set || info[w[2]].desc_set == 0)) {
                    if (info[w[2]].binding == 4) ctx.var_b4 = w[2];
                    else if (info[w[2]].binding == 5) ctx.var_b5 = w[2];
                    else if (info[w[2]].binding == 6) ctx.var_b6 = w[2];
                    else if (info[w[2]].binding == 9) ctx.var_b9 = w[2];
                    else if (info[w[2]].binding == 25) ctx.var_b25 = w[2];
                }
            }
            break;
        default:
            break;
        }
    }

    /* Quick reject: non-fragment shaders or shaders without SteamVR SE2_CK bindings + BT.709 YUV constants */
    if (!ctx.is_fragment || ctx.first_func_idx == (size_t)-1 ||
        !ctx.var_b4 || !ctx.var_b6 || !ctx.var_b9 || !ctx.var_b25 ||
        !ctx.yuv_off_const || !ctx.bt709_mat_const || switch_count == 0) {
        free(info);
        free(ctx.insts);
        set_reason(reason_buf, reason_buf_size, "not a SteamVR SE2 chroma-key fragment shader");
        return PASSTRUE_SPV_NO_MATCH;
    }

    if (!ctx.glsl_ext_id || !ctx.ty_bool || !ctx.ty_float || !ctx.ty_v2float ||
        !ctx.ty_v3float || !ctx.ty_v4float || !ctx.const_float_0) {
        free(info);
        free(ctx.insts);
        set_reason(reason_buf, reason_buf_size, "missing required SPIR-V core types/constants");
        return PASSTRUE_SPV_FALLBACK_ABI;
    }

    /* Pass 2: match all OpSwitch chroma-key sites */
    passtrue_shader_kind_t detected_kind = PASSTRUE_SHADER_NONE;

    for (size_t i = ctx.first_func_idx; i < ctx.inst_count; i++) {
        if (ctx.insts[i].op != OpSwitch) continue;
        if (i == 0 || ctx.insts[i - 1].op != OpSelectionMerge) continue;

        const uint32_t *w_sw = in_words + ctx.insts[i].word_off;
        const uint32_t *w_mg = in_words + ctx.insts[i - 1].word_off;
        if (ctx.insts[i].wc < 3) continue;

        uint32_t outer_merge_lbl = w_mg[1];
        uint32_t body_lbl = w_sw[2]; /* default target of OpSwitch %uint_0 %body */

        /* Verify body immediately follows OpSwitch */
        if (i + 1 >= ctx.inst_count || ctx.insts[i + 1].op != OpLabel ||
            in_words[ctx.insts[i + 1].word_off + 1] != body_lbl) {
            continue;
        }

        /* Scan inside %body up to OpBranchConditional (limit 32 instructions) */
        bool found_b6_load = false;
        bool found_dot = false;
        uint32_t img_id = 0, simg_id = 0, uv_id = 0, raw_id = 0, rgb_id = 0;
        uint32_t yuv_off_id = 0, bt709_mat_id = 0;
        size_t sel_merge_idx = (size_t)-1, br_cond_idx = (size_t)-1;
        uint32_t ck_active_lbl = 0, no_ck_lbl = 0, is_off_id = 0;

        for (size_t k = i + 2; k < ctx.inst_count && k < i + 32; k++) {
            const uint32_t *wk = in_words + ctx.insts[k].word_off;
            uint16_t opk = ctx.insts[k].op;
            if (opk == OpLabel) break;

            if (opk == OpSampledImage && ctx.insts[k].wc == 5) {
                simg_id = wk[2];
                img_id = wk[3];
            } else if (opk == OpImageSampleExplicitLod && ctx.insts[k].wc >= 7 && wk[3] == simg_id) {
                raw_id = wk[2];
                uv_id = wk[4];
            } else if (opk == OpFSub && ctx.insts[k].wc == 5 && wk[4] == ctx.yuv_off_const) {
                yuv_off_id = wk[4];
            } else if (opk == OpMatrixTimesVector && ctx.insts[k].wc == 5 && wk[3] == ctx.bt709_mat_const) {
                bt709_mat_id = wk[3];
                rgb_id = wk[2];
            } else if (opk == OpAccessChain && ctx.insts[k].wc >= 4 && wk[3] == ctx.var_b6) {
                found_b6_load = true;
            } else if (opk == OpDot) {
                found_dot = true;
            } else if (opk == OpSelectionMerge && ctx.insts[k].wc == 3) {
                sel_merge_idx = k;
            } else if (opk == OpBranchConditional && ctx.insts[k].wc >= 4 && sel_merge_idx == k - 1) {
                br_cond_idx = k;
                is_off_id = wk[1];
                no_ck_lbl = wk[2];
                ck_active_lbl = wk[3];
                break;
            }
        }

        if (!found_b6_load || !found_dot || br_cond_idx == (size_t)-1) {
            continue;
        }
        /* Verify OpSelectionMerge targets ck_active_lbl */
        if (in_words[ctx.insts[sel_merge_idx].word_off + 1] != ck_active_lbl) {
            continue;
        }

        size_t ck_active_idx = find_label_idx(&ctx, ck_active_lbl);
        size_t merge_lbl_idx = find_label_idx(&ctx, outer_merge_lbl);
        if (ck_active_idx == (size_t)-1 || merge_lbl_idx == (size_t)-1 ||
            merge_lbl_idx + 1 >= ctx.inst_count || ctx.insts[merge_lbl_idx + 1].op != OpPhi) {
            free(info);
            free(ctx.insts);
            set_reason(reason_buf, reason_buf_size, "chroma-key merge label missing expected OpPhi");
            return PASSTRUE_SPV_FALLBACK_ABI;
        }

        uint32_t phi_type = in_words[ctx.insts[merge_lbl_idx + 1].word_off + 1];
        passtrue_shader_kind_t site_kind = PASSTRUE_SHADER_NONE;

        if (phi_type == ctx.ty_v4float && raw_id && rgb_id && simg_id && img_id && uv_id &&
            yuv_off_id && bt709_mat_id) {
            site_kind = PASSTRUE_SHADER_DISTORT_CK;
        } else if (phi_type == ctx.ty_bool) {
            /* In fsharp_vr_se2_ck_ps, raw sample is shuffled right inside %ck_active */
            for (size_t k = ck_active_idx + 1; k < ctx.inst_count && k < ck_active_idx + 6; k++) {
                const uint32_t *wk = in_words + ctx.insts[k].word_off;
                if (ctx.insts[k].op == OpLabel) break;
                if (ctx.insts[k].op == OpVectorShuffle && ctx.insts[k].wc == 8 &&
                    wk[5] == 1u && wk[6] == 2u && wk[7] == 0u) {
                    raw_id = wk[3];
                } else if (ctx.insts[k].op == OpMatrixTimesVector && ctx.insts[k].wc == 5 &&
                           wk[3] == ctx.bt709_mat_const) {
                    bt709_mat_id = wk[3];
                }
            }
            if (raw_id && bt709_mat_id) {
                site_kind = PASSTRUE_SHADER_FSHARP_CK;
                /* For site 0, find the dominating OpImageSampleExplicitLod right before OpSwitch */
                if (ctx.site_count == 0) {
                    for (size_t back = 1; back <= 6 && i >= back; back++) {
                        size_t pi = i - back;
                        if (ctx.insts[pi].op == OpLabel) break;
                        const uint32_t *wp = in_words + ctx.insts[pi].word_off;
                        if (ctx.insts[pi].op == OpImageSampleExplicitLod && ctx.insts[pi].wc >= 7 &&
                            wp[2] == raw_id) {
                            ctx.fsharp_magic_after_idx = pi;
                            ctx.fsharp_uv0_id = wp[4];
                            /* Resolve the underlying OpTypeImage ID from the OpSampledImage right before it */
                            uint32_t simg0 = wp[3];
                            for (size_t b2 = 1; b2 <= 4 && pi >= b2; b2++) {
                                const uint32_t *w2 = in_words + ctx.insts[pi - b2].word_off;
                                if (ctx.insts[pi - b2].op == OpSampledImage && ctx.insts[pi - b2].wc == 5 &&
                                    w2[2] == simg0) {
                                    ctx.fsharp_simg0_id = w2[3]; /* OpTypeImage ID */
                                    break;
                                }
                            }
                            break;
                        }
                    }
                }
            }
        }

        if (site_kind == PASSTRUE_SHADER_NONE) {
            free(info);
            free(ctx.insts);
            set_reason(reason_buf, reason_buf_size, "unrecognized chroma-key switch layout");
            return PASSTRUE_SPV_FALLBACK_ABI;
        }
        if (detected_kind != PASSTRUE_SHADER_NONE && detected_kind != site_kind) {
            free(info);
            free(ctx.insts);
            set_reason(reason_buf, reason_buf_size, "inconsistent chroma-key site kinds");
            return PASSTRUE_SPV_FALLBACK_ABI;
        }
        detected_kind = site_kind;

        if (ctx.site_count >= MAX_CK_SITES) {
            free(info);
            free(ctx.insts);
            set_reason(reason_buf, reason_buf_size, "too many chroma-key sites");
            return PASSTRUE_SPV_FALLBACK_ABI;
        }

        ck_site_t *st = &ctx.sites[ctx.site_count++];
        memset(st, 0, sizeof(*st));
        st->sel_merge_idx = sel_merge_idx;
        st->br_cond_idx = br_cond_idx;
        st->ck_active_label_idx = ck_active_idx;
        st->outer_merge_phi_idx = merge_lbl_idx + 1;
        st->outer_merge_lbl = outer_merge_lbl;
        st->ck_active_lbl = ck_active_lbl;
        st->no_ck_lbl = no_ck_lbl;
        st->is_off_id = is_off_id;
        st->img_id = img_id;
        st->simg_id = simg_id;
        st->uv_id = uv_id;
        st->raw_id = raw_id;
        st->rgb_id = rgb_id;
        st->yuv_off_id = yuv_off_id;
        st->bt709_mat_id = bt709_mat_id;

        /* For fsharp_ck, locate the stock OpBranch %outer_merge inside %ck_active and its OpPhi value */
        if (site_kind == PASSTRUE_SHADER_FSHARP_CK) {
            const uint32_t *wphi = in_words + ctx.insts[st->outer_merge_phi_idx].word_off;
            uint16_t phi_wc = ctx.insts[st->outer_merge_phi_idx].wc;
            uint32_t stock_val = 0;
            for (uint16_t p = 3; p + 1 < phi_wc; p += 2) {
                if (wphi[p + 1] == st->ck_active_lbl) {
                    stock_val = wphi[p];
                    break;
                }
            }
            size_t br_idx = (size_t)-1;
            for (size_t k = st->ck_active_label_idx + 1; k < ctx.inst_count && k < st->ck_active_label_idx + 96; k++) {
                if (ctx.insts[k].op == OpLabel) break;
                if (ctx.insts[k].op == OpBranch && ctx.insts[k].wc == 2 &&
                    in_words[ctx.insts[k].word_off + 1] == st->outer_merge_lbl) {
                    br_idx = k;
                    break;
                }
            }
            if (!stock_val || br_idx == (size_t)-1) {
                free(info);
                free(ctx.insts);
                set_reason(reason_buf, reason_buf_size, "fsharp_ck missing stock bool OpPhi/OpBranch");
                return PASSTRUE_SPV_FALLBACK_ABI;
            }
            st->fsharp_stock_bool_id = stock_val;
            st->fsharp_br_to_merge_idx = br_idx;
        }
    }

    /* Structural sanity checks before emitting a single word */
    if (detected_kind == PASSTRUE_SHADER_NONE || ctx.site_count == 0) {
        free(info);
        free(ctx.insts);
        set_reason(reason_buf, reason_buf_size, "SE2 bindings present but 0 chroma-key sites matched");
        return PASSTRUE_SPV_FALLBACK_ABI;
    }
    if (detected_kind == PASSTRUE_SHADER_DISTORT_CK) {
        if (!ctx.has_image_query || !ctx.ty_v2uint || !ctx.ty_uint || !ctx.ty_int ||
            ctx.site_count != switch_count) {
            free(info);
            free(ctx.insts);
            set_reason(reason_buf, reason_buf_size, "distort_ck missing ImageQuery/types or partial switch match");
            return PASSTRUE_SPV_FALLBACK_ABI;
        }
    } else if (detected_kind == PASSTRUE_SHADER_FSHARP_CK) {
        if (ctx.fsharp_magic_after_idx == (size_t)-1 || !ctx.fsharp_simg0_id || !ctx.fsharp_uv0_id ||
            !ctx.var_b5 || !ctx.ty_ptr_u_v4float || !ctx.const_int_2 ||
            ctx.site_count != switch_count) {
            free(info);
            free(ctx.insts);
            set_reason(reason_buf, reason_buf_size, "fsharp_ck missing dominating sample0/Binding5 or partial switch match");
            return PASSTRUE_SPV_FALLBACK_ABI;
        }
    }

    /* Pass 3: allocate fresh IDs */
    uint32_t next_id = bound;
    fresh_consts_t fc;
    memset(&fc, 0, sizeof(fc));
    fc.f_0 = alloc_id(&next_id);
    fc.f_4 = alloc_id(&next_id);
    fc.f_n4 = alloc_id(&next_id);
    fc.f_5 = alloc_id(&next_id);
    fc.f_n5 = alloc_id(&next_id);
    fc.f_slope = alloc_id(&next_id);
    fc.f_magic_thr = alloc_id(&next_id);
    fc.f_key_thr = alloc_id(&next_id);
    fc.f_magic_u = alloc_id(&next_id);
    fc.f_magic_v = alloc_id(&next_id);
    fc.v2_magic_uv = alloc_id(&next_id);
    fc.v2_p4x = alloc_id(&next_id);
    fc.v2_m4x = alloc_id(&next_id);
    fc.v2_p4y = alloc_id(&next_id);
    fc.v2_m4y = alloc_id(&next_id);
    fc.v2_m5m5 = alloc_id(&next_id);
    fc.v2_p5m5 = alloc_id(&next_id);
    fc.v2_m5p5 = alloc_id(&next_id);
    fc.v2_p5p5 = alloc_id(&next_id);

    if (detected_kind == PASSTRUE_SHADER_DISTORT_CK) {
        fc.f_1 = alloc_id(&next_id);
        fc.f_2 = alloc_id(&next_id);
        fc.f_0p5 = alloc_id(&next_id);
        fc.f_3p5 = alloc_id(&next_id);
        fc.f_eps = alloc_id(&next_id);
        fc.f_smear_m = alloc_id(&next_id);
        fc.f_smear_rawb = alloc_id(&next_id);
        fc.f_key_luma = alloc_id(&next_id);
        fc.f_axis_tol = alloc_id(&next_id);
        fc.f_min_b = alloc_id(&next_id);
        fc.f_max_r = alloc_id(&next_id);
        fc.f_cb_off = alloc_id(&next_id);
        fc.f_cb_b_coef = alloc_id(&next_id);
        fc.v2_0 = alloc_id(&next_id);
        fc.v2_1 = alloc_id(&next_id);
        fc.v2_2 = alloc_id(&next_id);
        fc.v2_0p5 = alloc_id(&next_id);
        fc.v3_0 = alloc_id(&next_id);
        fc.v3_1 = alloc_id(&next_id);
        if (ctx.const_int_0) {
            fc.i_0 = ctx.const_int_0;
            fc.need_i_0 = false;
        } else {
            fc.i_0 = alloc_id(&next_id);
            fc.need_i_0 = true;
        }
        if (ctx.probe_gpu_addr != 0) {
            if (ctx.last_cap_idx == (size_t)-1 || ctx.first_type_idx == (size_t)-1) {
                ctx.probe_gpu_addr = 0;
            } else {
                fc.u_1 = alloc_id(&next_id);
                fc.u_2 = alloc_id(&next_id);
                fc.i_1 = alloc_id(&next_id);
                fc.u_addr_lo = alloc_id(&next_id);
                fc.u_addr_hi = alloc_id(&next_id);
                fc.v2u_addr = alloc_id(&next_id);
                fc.ty_probe_arr = alloc_id(&next_id);
                fc.ty_probe_struct = alloc_id(&next_id);
                fc.ty_probe_ptr_struct = alloc_id(&next_id);
                fc.ty_probe_ptr_uint = alloc_id(&next_id);
                fc.f_0p125 = alloc_id(&next_id);
                fc.f_0p005 = alloc_id(&next_id);
                fc.f_0p002 = alloc_id(&next_id);
            }
        }
    } else {
        ctx.probe_gpu_addr = 0;
    }

    for (size_t s = 0; s < ctx.site_count; s++) {
        ctx.sites[s].dispatch_lbl = alloc_id(&next_id);
        ctx.sites[s].oog_lbl = alloc_id(&next_id);
        ctx.sites[s].oog_val_id = alloc_id(&next_id);
    }

    /* Pass 4: emit rewritten SPIR-V stream */
    word_buf_t wb;
    wb_init(&wb, in_word_count + 1024);
    wb_push_slice(&wb, in_words, 5); /* header; bound updated at end */

    const bool emit_probe = (detected_kind == PASSTRUE_SHADER_DISTORT_CK && ctx.probe_gpu_addr != 0);

    for (size_t i = 0; i < ctx.inst_count; i++) {
        if (emit_probe && i == ctx.first_type_idx) {
            emit_probe_decorations(&wb, &fc);
        }
        /* Insert fresh constants immediately before the first OpFunction */
        if (i == ctx.first_func_idx) {
            emit_fresh_constants(&wb, &ctx, &fc, detected_kind == PASSTRUE_SHADER_DISTORT_CK);
        }

        const uint32_t *w = in_words + ctx.insts[i].word_off;
        uint16_t wc = ctx.insts[i].wc;

        if (emit_probe && ctx.insts[i].op == OpMemoryModel && wc == 3) {
            emit_op2(&wb, OpMemoryModel, AddrModel_PhysicalStorageBuffer64, w[2]);
            continue;
        }

        /* Check if this instruction is a rewrite point for any matched site */
        bool handled = false;
        for (size_t s = 0; s < ctx.site_count; s++) {
            const ck_site_t *st = &ctx.sites[s];
            if (detected_kind == PASSTRUE_SHADER_DISTORT_CK) {
                if (i == st->sel_merge_idx) {
                    emit_op2(&wb, OpSelectionMerge, st->dispatch_lbl, w[2]);
                    handled = true;
                    break;
                }
                if (i == st->br_cond_idx) {
                    emit_op3(&wb, OpBranchConditional, st->is_off_id, st->no_ck_lbl, st->dispatch_lbl);
                    handled = true;
                    break;
                }
                if (i == st->ck_active_label_idx) {
                    emit_op1(&wb, OpLabel, st->dispatch_lbl);
                    uint32_t is_oog = emit_magic_check(&wb, &ctx, &fc, &next_id, st->img_id);
                    if (emit_probe && s == 0) {
                        emit_probe_write(&wb, &ctx, &fc, &next_id, st->uv_id, is_oog);
                    }
                    emit_op2(&wb, OpSelectionMerge, st->ck_active_lbl, 0u);
                    emit_op3(&wb, OpBranchConditional, is_oog, st->oog_lbl, st->ck_active_lbl);
                    emit_distort_oog_block(&wb, &ctx, &fc, &next_id, st);
                    wb_push_slice(&wb, w, wc);
                    handled = true;
                    break;
                }
                if (i == st->outer_merge_phi_idx) {
                    uint32_t new_wc = (uint32_t)wc + 2u;
                    wb_push(&wb, (new_wc << 16) | OpPhi);
                    wb_push_slice(&wb, w + 1, wc - 1);
                    wb_push(&wb, st->oog_val_id);
                    wb_push(&wb, st->oog_lbl);
                    handled = true;
                    break;
                }
            } else {
                /* FSHARP_CK: branchless OpSelect inside %ck_active (ZERO added CFG blocks!)
                 * At site 0, also OR in fsharp_near_edge (+/-4px sentinel probes) so fsharp
                 * cleanly OpKills across HEVC-deblocked borders and hands them to distort_ck. */
                if (i == st->fsharp_br_to_merge_idx) {
                    uint32_t m = emit_oog_metric(&wb, &ctx, &fc, &next_id, st->raw_id);
                    uint32_t oog_key = alloc_id(&next_id);
                    emit_op4(&wb, OpFOrdGreaterThan, ctx.ty_bool, oog_key, m, fc.f_key_thr);
                    uint32_t oog_eff = oog_key;
                    if (s == 0 && ctx.fsharp_near_edge_id) {
                        oog_eff = alloc_id(&next_id);
                        emit_op4(&wb, OpLogicalOr, ctx.ty_bool, oog_eff, oog_key, ctx.fsharp_near_edge_id);
                    }
                    emit_op5(&wb, OpSelect, ctx.ty_bool, st->oog_val_id, ctx.fsharp_is_oog_id, oog_eff, st->fsharp_stock_bool_id);
                    wb_push_slice(&wb, w, wc); /* OpBranch %outer_merge */
                    handled = true;
                    break;
                }
                if (i == st->outer_merge_phi_idx) {
                    /* Replace (%fsharp_stock_bool_id, %ck_active) with (%oog_val_id, %ck_active) */
                    wb_push(&wb, w[0]);
                    wb_push(&wb, w[1]);
                    wb_push(&wb, w[2]);
                    for (uint16_t p = 3; p + 1 < wc; p += 2) {
                        if (w[p + 1] == st->ck_active_lbl && w[p] == st->fsharp_stock_bool_id) {
                            wb_push(&wb, st->oog_val_id);
                        } else {
                            wb_push(&wb, w[p]);
                        }
                        wb_push(&wb, w[p + 1]);
                    }
                    handled = true;
                    break;
                }
            }
        }

        if (!handled) {
            wb_push_slice(&wb, w, wc);
        }

        if (emit_probe && i == ctx.last_cap_idx) {
            if (!ctx.has_psb_cap) {
                emit_op1(&wb, OpCapability, Cap_PhysicalStorageBufferAddresses);
            }
            if (!ctx.has_psb_ext) {
                emit_probe_extension(&wb);
            }
        }

        /* For fsharp_ck, emit the single dominating magic check + +/-4px edge probes right after sample0 */
        if (detected_kind == PASSTRUE_SHADER_FSHARP_CK && i == ctx.fsharp_magic_after_idx) {
            ctx.fsharp_is_oog_id = emit_magic_check(&wb, &ctx, &fc, &next_id, ctx.fsharp_simg0_id);
            ctx.fsharp_near_edge_id = emit_fsharp_near_edge(&wb, &ctx, &fc, &next_id);
        }
    }

    free(info);
    free(ctx.insts);

    if (wb.oom) {
        wb_free(&wb);
        set_reason(reason_buf, reason_buf_size, "OOM while emitting patched SPIR-V");
        return PASSTRUE_SPV_ERR_INVALID;
    }

    /* Update SPIR-V ID bound in header */
    wb.data[3] = next_id;

    if (!passtrue_validate_spirv_basic(wb.data, wb.len)) {
        wb_free(&wb);
        set_reason(reason_buf, reason_buf_size, "internal SPIR-V self-validation failed");
        return PASSTRUE_SPV_ERR_INVALID;
    }

    *out_words = wb.data;
    *out_word_count = wb.len;
    if (out_kind) *out_kind = detected_kind;
    set_reason(reason_buf, reason_buf_size,
               detected_kind == PASSTRUE_SHADER_DISTORT_CK ? "patched distort_ck" : "patched fsharp_ck");
    return PASSTRUE_SPV_PATCHED;
}
