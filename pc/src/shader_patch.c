#include "shader_patch.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef HRESULT (WINAPI *PFN_D3DCompile)(
    LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
    const D3D_SHADER_MACRO *pDefines, ID3DInclude *pInclude,
    LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
    ID3DBlob **ppCode, ID3DBlob **ppErrorMsgs
);

/* ---- Verified HLSL templates for all 9 SteamVR / driver_vrlink pixel shaders ----
 *
 * Alpha signaling protocol between vrcompositor.exe and driver_vrlink.dll:
 *   - Stock mode (passthrough OFF OR Key Content MR game where g_bProtectContent == 0):
 *       vrcompositor outputs o0.w = 1.0 (exact Valve behavior).
 *       driver_vrlink sees alpha > 0.75 -> uses the stock color path, emits NO magic block.
 *   - OOG-YUV mode (passthrough ON AND g_bProtectContent > 0):
 *       vrcompositor outputs untouched full-gamut RGB (zero desaturation!) and o0.w = saturate(a) * 0.5
 *       (range [0.0, 0.5] where 0.0 = passthrough, 0.5 = 100% opaque).
 *       driver_vrlink sees alpha <= 0.75:
 *         * Top-right 16x16 corner [W-16..W-1, 0..15]: magic block (Y=0.5, U=1.0, V=0.0)
 *           so Frame detects M = V - 1.1785*U = -1.1785 < -0.85.
 *         * Passthrough pixels (raw alpha < 0.25, i.e. true alpha < 0.5):
 *           sentinel (Y=0.0, U=0.0, V=1.0), M = +1.000 > +0.59 (+0.454 outside RGB gamut!).
 *           Luma is also forced to Y=0.0 whenever its parent 2x2 chroma block is sentinel so
 *           1-opaque/3-passthrough boundary pixels never emit bright luma over sentinel chroma.
 *         * Opaque pixels (raw alpha >= 0.25):
 *           exact full-gamut RGB, opaque-extended 8-tap chroma filter clamped to [0,1],
 *           and sentinel-safe sharp-YUV luma solver.
 */

/* Common stock chroma-key helper used ONLY when g_bConvertAlphaToChromaKey > 0 && g_bProtectContent <= 0 (Key Content MR games) */
#define HLSL_STOCK_KEY_CONTENT_HELPER \
"float3 ApplyStockKeyContent(float4 r0, float3 keyCol, float keyFloor) {\n" \
"    float4 c = saturate(r0);\n" \
"    float3 unp = c.rgb / max(c.a, 0.0001);\n" \
"    float3 premul = unp * c.a;\n" \
"    float3 blended = premul + keyCol * (1.0 - c.a);\n" \
"    float3 isHi = step(0.5, keyCol);\n" \
"    float3 divK = max(keyCol, 0.001);\n" \
"    float3 pos = lerp(1.0, blended / divK, isHi);\n" \
"    float3 neg = blended * (1.0 - isHi);\n" \
"    float ks = min(pos.x, min(pos.y, pos.z)) - max(neg.x, max(neg.y, neg.z));\n" \
"    return (ks >= keyFloor * 3.0) ? blended : premul;\n" \
"}\n"

static const char *kHlslStreamViewInset =
"Texture2D<float4> g_tSource : register(t0);\n"
"cbuffer ConstantBuffer_t : register(b0) {\n"
"    float2 g_vOffset;\n"
"    float  g_bConvertAlphaToChromaKey;\n"
"    float  g_flChromaKeyMaxKeyness;\n"
"    float4 g_vChromaKeyColor;\n"
"    float2 g_vSourceSize;\n"
"    float  g_bProtectContent;\n"
"    float  g_flUnused;\n"
"};\n"
HLSL_STOCK_KEY_CONTENT_HELPER
"float4 main(float4 pos : SV_POSITION) : SV_Target {\n"
"    int2 p = int2(pos.xy) + int2(g_vOffset);\n"
"    int2 maxP = int2(g_vSourceSize) - 1;\n"
"    p = clamp(p, int2(0, 0), maxP);\n"
"    float4 r0 = g_tSource.Load(int3(p, 0));\n"
"    if (g_bConvertAlphaToChromaKey > 0.0) {\n"
"        if (g_bProtectContent > 0.0) {\n"
"            float4 c = saturate(r0);\n"
"            float3 rgb = (c.a > 0.0001) ? saturate(c.rgb / c.a) : float3(0.0, 0.0, 0.0);\n"
"            return float4(rgb, c.a * 0.5);\n"
"        }\n"
"        return float4(ApplyStockKeyContent(r0, g_vChromaKeyColor.rgb, g_flChromaKeyMaxKeyness), 1.0);\n"
"    }\n"
"    return float4(r0.rgb, 1.0);\n"
"}\n";

static const char *kHlslResolve4x =
"Texture2DMS<float4, 4> g_tInput : register(t0);\n"
"cbuffer ConstantBuffer_t : register(b0) {\n"
"    float  g_bConvertAlphaToChromaKey;\n"
"    float  g_bProtectContent;\n"
"    float2 g_vUnused;\n"
"    float4 g_vChromaKeyColor;\n"
"};\n"
HLSL_STOCK_KEY_CONTENT_HELPER
"float4 main(float4 pos : SV_POSITION) : SV_Target {\n"
"    int2 p = int2(pos.xy);\n"
"    float4 r0 = (g_tInput.Load(p, 0) + g_tInput.Load(p, 1) + g_tInput.Load(p, 2) + g_tInput.Load(p, 3)) * 0.25;\n"
"    if (g_bConvertAlphaToChromaKey > 0.0) {\n"
"        if (g_bProtectContent > 0.0) {\n"
"            float4 c = saturate(r0);\n"
"            float3 rgb = (c.a > 0.0001) ? saturate(c.rgb / c.a) : float3(0.0, 0.0, 0.0);\n"
"            return float4(rgb, c.a * 0.5);\n"
"        }\n"
"        return float4(ApplyStockKeyContent(r0, g_vChromaKeyColor.rgb, g_vChromaKeyColor.w), 1.0);\n"
"    }\n"
"    return float4(r0.rgb, 1.0);\n"
"}\n";

static const char *kHlslResampleLanczos3Y =
"Texture2D<float4> g_tInput : register(t0);\n"
"cbuffer ConstantBuffer_t : register(b0) {\n"
"    float2 g_vInputSize;\n"
"    float  g_flInputPerOutput;\n"
"    float  g_bConvertAlphaToChromaKey;\n"
"    float4 g_vChromaKeyColor;\n"
"    float  g_bProtectContent;\n"
"    float3 g_vUnused;\n"
"};\n"
HLSL_STOCK_KEY_CONTENT_HELPER
"float4 main(float4 pos : SV_POSITION) : SV_Target {\n"
"    int x = int(pos.x);\n"
"    float yCenter = (trunc(pos.y) + 0.5) * g_flInputPerOutput - 0.5;\n"
"    float scale = max(g_flInputPerOutput, 1.0);\n"
"    int yStart = int(ceil(yCenter - 3.0 * scale));\n"
"    int yEnd   = int(floor(yCenter + 3.0 * scale));\n"
"    int maxY   = int(g_vInputSize.y) - 1;\n"
"    float4 sum = float4(0.0, 0.0, 0.0, 0.0);\n"
"    float wsum = 0.0;\n"
"    [loop] for (int y = yStart; y <= yEnd; y++) {\n"
"        float d = (float(y) - yCenter) / scale;\n"
"        float ad = abs(d);\n"
"        float w = 1.0;\n"
"        if (ad >= 3.0) {\n"
"            w = 0.0;\n"
"        } else if (ad >= 0.00001) {\n"
"            float px = d * 3.14159265;\n"
"            float px3 = d * 1.04719755;\n"
"            w = (3.0 * sin(px) * sin(px3)) / (px * px);\n"
"        }\n"
"        int sy = clamp(y, 0, maxY);\n"
"        sum += g_tInput.Load(int3(x, sy, 0)) * w;\n"
"        wsum += w;\n"
"    }\n"
"    float4 r0 = sum / wsum;\n"
"    if (g_bConvertAlphaToChromaKey > 0.0) {\n"
"        if (g_bProtectContent > 0.0) {\n"
"            float4 c = saturate(r0);\n"
"            float3 rgb = (c.a > 0.0001) ? saturate(c.rgb / c.a) : float3(0.0, 0.0, 0.0);\n"
"            return float4(rgb, c.a * 0.5);\n"
"        }\n"
"        return float4(ApplyStockKeyContent(r0, g_vChromaKeyColor.rgb, g_vChromaKeyColor.w), 1.0);\n"
"    }\n"
"    return float4(r0.rgb, 1.0);\n"
"}\n";

static const char *kHlslCopyView =
"Texture2D<float4> Texture0 : register(t0);\n"
"cbuffer VS_CONSTANT_BUFFER : register(b2) {\n"
"    float4 g_nonFovealColor;\n"
"    float2 g_RBSize;\n"
"    float  g_unused2;\n"
"    float  g_CasSharp;\n"
"    float  g_flViewOriginX;\n"
"    float  g_flViewOriginY;\n"
"    float  g_unused0;\n"
"    float  g_unused1;\n"
"    int4   g_vViewRects[4];\n"
"};\n"
"float3 LinearToSrgb(float3 c) {\n"
"    float3 lo = c * 12.92;\n"
"    float3 hi = 1.055 * pow(abs(c), 1.0 / 2.4) - 0.055;\n"
"    return (c <= 0.0031308) ? lo : hi;\n"
"}\n"
"float4 main(float4 pos : SV_Position) : SV_TARGET {\n"
"    int2 p = int2(pos.xy - float2(g_flViewOriginX, g_flViewOriginY));\n"
"    float4 raw = Texture0.Load(int3(p, 0));\n"
"    float3 rgb = raw.rgb * g_nonFovealColor.rgb;\n"
"    return float4(LinearToSrgb(rgb), raw.a);\n"
"}\n";

static const char *kHlslCopyViewCas =
"Texture2D<float4> Texture0 : register(t0);\n"
"cbuffer VS_CONSTANT_BUFFER : register(b2) {\n"
"    float4 g_nonFovealColor;\n"
"    float2 g_RBSize;\n"
"    float  g_unused2;\n"
"    float  g_CasSharp;\n"
"    float  g_flViewOriginX;\n"
"    float  g_flViewOriginY;\n"
"    float  g_unused0;\n"
"    float  g_unused1;\n"
"    int4   g_vViewRects[4];\n"
"};\n"
"float3 LinearToSrgb(float3 c) {\n"
"    float3 lo = c * 12.92;\n"
"    float3 hi = 1.055 * pow(abs(c), 1.0 / 2.4) - 0.055;\n"
"    return (c <= 0.0031308) ? lo : hi;\n"
"}\n"
"float4 main(float4 pos : SV_Position) : SV_TARGET {\n"
"    uint w, h;\n"
"    Texture0.GetDimensions(w, h);\n"
"    int2 maxP = int2(int(w) - 1, int(h) - 1);\n"
"    int2 p = int2(pos.xy - float2(g_flViewOriginX, g_flViewOriginY));\n"
"    int2 pE = clamp(p + int2( 1,  0), int2(0, 0), maxP);\n"
"    int2 pW = clamp(p + int2(-1,  0), int2(0, 0), maxP);\n"
"    int2 pS = clamp(p + int2( 0,  1), int2(0, 0), maxP);\n"
"    int2 pN = clamp(p + int2( 0, -1), int2(0, 0), maxP);\n"
"    float4 cC = Texture0.Load(int3(clamp(p, int2(0, 0), maxP), 0));\n"
"    float4 cE = Texture0.Load(int3(pE, 0));\n"
"    float4 cW = Texture0.Load(int3(pW, 0));\n"
"    float4 cS = Texture0.Load(int3(pS, 0));\n"
"    float4 cN = Texture0.Load(int3(pN, 0));\n"
"    float3 outRgb = cC.rgb;\n"
"    /* Skip CAS sharpening when touching a passthrough pixel so edges stay halo-free */\n"
"    bool skipCas = (cC.a <= 0.75) && (min(cC.a, min(min(cE.a, cW.a), min(cS.a, cN.a))) < 0.25);\n"
"    if (!skipCas) {\n"
"        float mn = min(cC.g, min(min(cE.g, cW.g), min(cS.g, cN.g)));\n"
"        float mx = max(cC.g, max(max(cE.g, cW.g), max(cS.g, cN.g)));\n"
"        /* CAS fast math: exact sqrt/division changes the sharpening strength. */\n"
"        float invMax = asfloat(0x7ef07ebbu - asuint(mx));\n"
"        float contrast = saturate(min(mn, 1.0 - mx) * invMax);\n"
"        float amp = asfloat((asuint(contrast) >> 1) + 0x1fbc4639u);\n"
"        float wt = amp * g_CasSharp;\n"
"        float denom = 1.0 + 4.0 * wt;\n"
"        float inv = asfloat(0x7ef19fffu - asuint(denom));\n"
"        inv *= 2.0 - inv * denom;\n"
"        float3 neighbors = mad(cN.rgb, wt, cW.rgb * wt);\n"
"        neighbors = mad(cE.rgb, wt, neighbors);\n"
"        neighbors = mad(cS.rgb, wt, neighbors);\n"
"        outRgb = saturate((cC.rgb + neighbors) * inv);\n"
"    }\n"
"    outRgb *= g_nonFovealColor.rgb;\n"
"    return float4(LinearToSrgb(outRgb), cC.a);\n"
"}\n";

static const char *kHlslEncodeChroma =
"Texture2D<float4> RGBAtlas : register(t0);\n"
"cbuffer VS_CONSTANT_BUFFER : register(b2) {\n"
"    float4 g_nonFovealColor;\n"
"    float2 g_RBSize;\n"
"    float  g_unused2;\n"
"    float  g_CasSharp;\n"
"    float  g_flViewOriginX;\n"
"    float  g_flViewOriginY;\n"
"    float  g_unused0;\n"
"    float  g_unused1;\n"
"    int4   g_vViewRects[4];\n"
"};\n"
"static const float kTaps[8] = { -9.0, -16.0, 32.0, 122.0, 122.0, 32.0, -16.0, -9.0 };\n"
"static const float kNorm = 1.0 / (258.0 * 258.0);\n"
"float4 main(float4 pos : SV_Position) : SV_TARGET {\n"
"    int2 cp = int2(pos.xy);\n"
"    int2 lp = cp << 1;\n"
"    int2 rb = int2(g_RBSize);\n"
"    int4 rect = int4(0, 0, rb.x - 1, rb.y - 1);\n"
"    [unroll] for (int i = 0; i < 4; i++) {\n"
"        if (lp.x >= g_vViewRects[i].x && lp.y >= g_vViewRects[i].y &&\n"
"            lp.x <= g_vViewRects[i].z && lp.y <= g_vViewRects[i].w) {\n"
"            rect = g_vViewRects[i];\n"
"        }\n"
"    }\n"
"    int2 p00 = clamp(lp + int2(0, 0), rect.xy, rect.zw);\n"
"    int2 p10 = clamp(lp + int2(1, 0), rect.xy, rect.zw);\n"
"    int2 p01 = clamp(lp + int2(0, 1), rect.xy, rect.zw);\n"
"    int2 p11 = clamp(lp + int2(1, 1), rect.xy, rect.zw);\n"
"    float4 q00 = RGBAtlas.Load(int3(p00, 0));\n"
"    float4 q10 = RGBAtlas.Load(int3(p10, 0));\n"
"    float4 q01 = RGBAtlas.Load(int3(p01, 0));\n"
"    float4 q11 = RGBAtlas.Load(int3(p11, 0));\n"
"    bool oogMode = (q00.a <= 0.75);\n"
"    if (oogMode) {\n"
"        /* Top-right 16x16 luma (8x8 chroma) in-band magic block: (U=1.0, V=0.0) */\n"
"        if (lp.x >= rb.x - 16 && lp.y < 16) {\n"
"            return float4(1.0, 0.0, 0.0, 1.0);\n"
"        }\n"
"        float aSum = q00.a + q10.a + q01.a + q11.a;\n"
"        /* Raw alpha is trueAlpha * 0.5 -> aSum < 1.0 means avg trueAlpha < 0.5 -> passthrough sentinel */\n"
"        if (aSum < 1.0) {\n"
"            return float4(0.0, 1.0, 0.0, 1.0);\n"
"        }\n"
"        /* Average opaque RGB inside this 2x2 block to extend across passthrough taps */\n"
"        float3 fgSum = float3(0.0, 0.0, 0.0);\n"
"        float fgCnt = 0.0;\n"
"        if (q00.a >= 0.25) { fgSum += q00.rgb; fgCnt += 1.0; }\n"
"        if (q10.a >= 0.25) { fgSum += q10.rgb; fgCnt += 1.0; }\n"
"        if (q01.a >= 0.25) { fgSum += q01.rgb; fgCnt += 1.0; }\n"
"        if (q11.a >= 0.25) { fgSum += q11.rgb; fgCnt += 1.0; }\n"
"        float3 fgFallback = (fgCnt > 0.0) ? (fgSum / fgCnt) : q00.rgb;\n"
"        float3 acc = float3(0.0, 0.0, 0.0);\n"
"        [loop] for (int dy = 0; dy < 8; dy++) {\n"
"            float3 row = float3(0.0, 0.0, 0.0);\n"
"            int sy = clamp(lp.y + dy - 3, rect.y, rect.w);\n"
"            [loop] for (int dx = 0; dx < 8; dx++) {\n"
"                int sx = clamp(lp.x + dx - 3, rect.x, rect.z);\n"
"                float4 s = RGBAtlas.Load(int3(sx, sy, 0));\n"
"                float3 c = (s.a >= 0.25) ? s.rgb : fgFallback;\n"
"                row += kTaps[dx] * c;\n"
"            }\n"
"            acc += kTaps[dy] * row;\n"
"        }\n"
"        /* Clamp to [0,1]^3 so 8-tap negative lobes can never push valid RGB outside gamut */\n"
"        float3 rgb = saturate(acc * kNorm);\n"
"        float y = dot(rgb, float3(0.2126, 0.7152, 0.0722));\n"
"        float u = saturate((rgb.b - y) * 0.538909 + 0.500489);\n"
"        float v = saturate((rgb.r - y) * 0.635001 + 0.500489);\n"
"        return float4(u, v, 0.0, 1.0);\n"
"    }\n"
"    /* Stock mode: normalized 8-tap chroma filter */\n"
"    float3 acc = float3(0.0, 0.0, 0.0);\n"
"    [loop] for (int dy = 0; dy < 8; dy++) {\n"
"        float3 row = float3(0.0, 0.0, 0.0);\n"
"        int sy = clamp(lp.y + dy - 3, rect.y, rect.w);\n"
"        [loop] for (int dx = 0; dx < 8; dx++) {\n"
"            int sx = clamp(lp.x + dx - 3, rect.x, rect.z);\n"
"            row += kTaps[dx] * RGBAtlas.Load(int3(sx, sy, 0)).rgb;\n"
"        }\n"
"        acc += kTaps[dy] * row;\n"
"    }\n"
"    float3 rgb = acc * kNorm;\n"
"    float y = dot(rgb, float3(0.2126, 0.7152, 0.0722));\n"
"    float u = saturate((rgb.b - y) * 0.538909 + 0.500489);\n"
"    float v = saturate((rgb.r - y) * 0.635001 + 0.500489);\n"
"    return float4(u, v, 0.0, 1.0);\n"
"}\n";

static const char *kHlslEncodeY =
"Texture2D<float4> RGBAtlas : register(t0);\n"
"Texture2D<float4> Chroma   : register(t1);\n"
"cbuffer VS_CONSTANT_BUFFER : register(b2) {\n"
"    float4 g_nonFovealColor;\n"
"    float2 g_RBSize;\n"
"    float  g_unused2;\n"
"    float  g_CasSharp;\n"
"    float  g_flViewOriginX;\n"
"    float  g_flViewOriginY;\n"
"    float  g_unused0;\n"
"    float  g_unused1;\n"
"    int4   g_vViewRects[4];\n"
"};\n"
"float3 SrgbToLinear(float3 c) {\n"
"    float3 lo = c * 0.0773993805;\n"
"    float3 hi = pow(c * 0.947867334 + 0.0521326996, 2.4);\n"
"    return (c <= 0.04045) ? lo : hi;\n"
"}\n"
"float2 CleanChromaTap(float2 uv, float2 selfUV, bool oogMode) {\n"
"    /* In Chroma texture: .x = U, .y = V. Sentinel/magic blocks sit at M > 0.59 or M < -0.85 */\n"
"    if (oogMode) {\n"
"        float m = uv.y - 1.1785 * uv.x;\n"
"        if (m > 0.59 || m < -0.85) return selfUV;\n"
"    }\n"
"    return uv;\n"
"}\n"
"float4 main(float4 pos : SV_Position) : SV_TARGET {\n"
"    int2 lp = int2(pos.xy);\n"
"    int2 rb = int2(g_RBSize);\n"
"    float4 px = RGBAtlas.Load(int3(lp, 0));\n"
"    bool oogMode = (px.a <= 0.75);\n"
"    int2 cMax = (rb >> 1) - 1;\n"
"    int2 c0 = clamp(lp >> 1, int2(0, 0), cMax);\n"
"    float2 c0Raw = Chroma.Load(int3(c0.x, c0.y, 0)).xy;\n"
"    if (oogMode) {\n"
"        if (lp.x >= rb.x - 16 && lp.y < 16) {\n"
"            return float4(0.5, 0.0, 0.0, 1.0);\n"
"        }\n"
"        /* Sync luma with the 2x2 chroma block so passthrough boundaries never emit bright Y over sentinel UV */\n"
"        if (px.a < 0.25 || (c0Raw.y - 1.1785 * c0Raw.x) > 0.65) {\n"
"            return float4(0.0, 0.0, 0.0, 1.0);\n"
"        }\n"
"    }\n"
"    float3 srgb = saturate(px.rgb);\n"
"    float targetLum = dot(SrgbToLinear(srgb), float3(0.2126, 0.7152, 0.0722));\n"
"    float selfY = dot(srgb, float3(0.2126, 0.7152, 0.0722));\n"
"    float2 selfUV = saturate(float2((srgb.b - selfY) * 0.538909 + 0.500489,\n"
"                                    (srgb.r - selfY) * 0.635001 + 0.500489));\n"
"    int2 c1 = clamp(c0 + ((lp & 1) * 2 - 1), int2(0, 0), cMax);\n"
"    float2 t00 = CleanChromaTap(c0Raw, selfUV, oogMode);\n"
"    float2 t10 = CleanChromaTap(Chroma.Load(int3(c1.x, c0.y, 0)).xy, selfUV, oogMode);\n"
"    float2 t01 = CleanChromaTap(Chroma.Load(int3(c0.x, c1.y, 0)).xy, selfUV, oogMode);\n"
"    float2 t11 = CleanChromaTap(Chroma.Load(int3(c1.x, c1.y, 0)).xy, selfUV, oogMode);\n"
"    float2 uvAvg = t00 * 0.5625 + t10 * 0.1875 + t01 * 0.1875 + t11 * 0.0625;\n"
"    float cb = uvAvg.x - 0.500489;\n"
"    float cr = uvAvg.y - 0.500489;\n"
"    float lo = 0.0, hi = 1.0;\n"
"    [loop] for (int iter = 0; iter < 10; iter++) {\n"
"        float mid = (lo + hi) * 0.5;\n"
"        float r = mid + cr * 1.5748;\n"
"        float b = mid + cb * 1.8556;\n"
"        float g = (mid - 0.2126 * r - 0.0722 * b) * 1.39821;\n"
"        float lum = dot(SrgbToLinear(saturate(float3(r, g, b))), float3(0.2126, 0.7152, 0.0722));\n"
"        if (lum < targetLum) lo = mid; else hi = mid;\n"
"    }\n"
"    return float4((lo + hi) * 0.5, 0.0, 0.0, 1.0);\n"
"}\n";

static const char *kHlslEncodeLegacyChroma =
"Texture2D<float4> RGBAtlas : register(t0);\n"
"cbuffer VS_CONSTANT_BUFFER : register(b2) {\n"
"    float4 g_nonFovealColor;\n"
"    float2 g_RBSize;\n"
"    float  g_unused2;\n"
"    float  g_CasSharp;\n"
"    float  g_flViewOriginX;\n"
"    float  g_flViewOriginY;\n"
"    float  g_unused0;\n"
"    float  g_unused1;\n"
"    int4   g_vViewRects[4];\n"
"};\n"
"float BSplineWeight(float d) {\n"
"    if (d < 2.0) { float h = d * 0.5; return (4.0 + (1.5 * h - 3.0) * (d * h)) / 6.0; }\n"
"    if (d < 4.0) { float t = 2.0 - d * 0.5; return (t * t * t) * (1.0 / 6.0); }\n"
"    return 0.0;\n"
"}\n"
"float4 main(float4 pos : SV_Position) : SV_TARGET {\n"
"    int2 cp = int2(pos.xy);\n"
"    int2 lp = cp << 1;\n"
"    int2 rb = int2(g_RBSize);\n"
"    int4 rect = int4(0, 0, rb.x - 1, rb.y - 1);\n"
"    [unroll] for (int i = 0; i < 4; i++) {\n"
"        if (lp.x >= g_vViewRects[i].x && lp.y >= g_vViewRects[i].y &&\n"
"            lp.x <= g_vViewRects[i].z && lp.y <= g_vViewRects[i].w) {\n"
"            rect = g_vViewRects[i];\n"
"        }\n"
"    }\n"
"    float4 q00 = RGBAtlas.Load(int3(clamp(lp + int2(0,0), rect.xy, rect.zw), 0));\n"
"    float4 q10 = RGBAtlas.Load(int3(clamp(lp + int2(1,0), rect.xy, rect.zw), 0));\n"
"    float4 q01 = RGBAtlas.Load(int3(clamp(lp + int2(0,1), rect.xy, rect.zw), 0));\n"
"    float4 q11 = RGBAtlas.Load(int3(clamp(lp + int2(1,1), rect.xy, rect.zw), 0));\n"
"    bool oogMode = (q00.a <= 0.75);\n"
"    if (oogMode) {\n"
"        if (lp.x >= rb.x - 16 && lp.y < 16) return float4(1.0, 0.0, 0.0, 1.0);\n"
"        if ((q00.a + q10.a + q01.a + q11.a) < 1.0) return float4(0.0, 1.0, 0.0, 1.0);\n"
"    }\n"
"    float3 fgSum = float3(0.0, 0.0, 0.0); float fgCnt = 0.0;\n"
"    if (q00.a >= 0.25) { fgSum += q00.rgb; fgCnt += 1.0; }\n"
"    if (q10.a >= 0.25) { fgSum += q10.rgb; fgCnt += 1.0; }\n"
"    if (q01.a >= 0.25) { fgSum += q01.rgb; fgCnt += 1.0; }\n"
"    if (q11.a >= 0.25) { fgSum += q11.rgb; fgCnt += 1.0; }\n"
"    float3 fgFallback = (fgCnt > 0.0) ? (fgSum / fgCnt) : q00.rgb;\n"
"    int2 ctr = lp + int2(1, 1);\n"
"    float3 acc = float3(0.0, 0.0, 0.0);\n"
"    float wsum = 0.0;\n"
"    [loop] for (int dy = -2; dy <= 2; dy++) {\n"
"        [loop] for (int dx = -2; dx <= 2; dx++) {\n"
"            float2 delta = float2(dx, dy) + 0.5;\n"
"            float w = BSplineWeight(length(delta));\n"
"            int2 sp = clamp(ctr + int2(dx, dy), rect.xy, rect.zw);\n"
"            float4 s = RGBAtlas.Load(int3(sp, 0));\n"
"            float3 c = (!oogMode || s.a >= 0.25) ? s.rgb : fgFallback;\n"
"            acc += w * c;\n"
"            wsum += w;\n"
"        }\n"
"    }\n"
"    float3 rgb = oogMode ? saturate(acc / wsum) : (acc / wsum);\n"
"    float y = dot(rgb, float3(0.2126, 0.7152, 0.0722));\n"
"    float u = saturate((rgb.b - y) * 0.538909 + 0.500489);\n"
"    float v = saturate((rgb.r - y) * 0.635001 + 0.500489);\n"
"    return float4(u, v, 0.0, 1.0);\n"
"}\n";

static const char *kHlslEncodeLegacyY =
"Texture2D<float4> RGBAtlas : register(t0);\n"
"float4 main(float4 pos : SV_Position) : SV_TARGET {\n"
"    uint w, h;\n"
"    RGBAtlas.GetDimensions(w, h);\n"
"    int2 lp = int2(pos.xy);\n"
"    float4 px = RGBAtlas.Load(int3(lp, 0));\n"
"    if (px.a <= 0.75) {\n"
"        if (lp.x >= int(w) - 16 && lp.y < 16) return float4(0.5, 0.0, 0.0, 1.0);\n"
"        if (px.a < 0.25) return float4(0.0, 0.0, 0.0, 1.0);\n"
"        /* Legacy Y has no chroma texture. Mirror its 2x2 opacity decision. */\n"
"        int2 right = int2(lp.x ^ 1, lp.y);\n"
"        int2 below = int2(lp.x, lp.y ^ 1);\n"
"        float sum = px.a + RGBAtlas.Load(int3(right,0)).a\n"
"                   + RGBAtlas.Load(int3(below,0)).a\n"
"                   + RGBAtlas.Load(int3(right.x,below.y,0)).a;\n"
"        if (sum < 1.0) return float4(0.0, 0.0, 0.0, 1.0);\n"
"    }\n"
"    float y = saturate(dot(px.rgb, float3(0.2126, 0.7152, 0.0722)));\n"
"    return float4(y, 0.0, 0.0, 1.0);\n"
"}\n";

static const char *get_hlsl_source(pt_pc_shader_id_t id) {
    switch (id) {
    case PT_PC_SHADER_STREAM_VIEW_INSET:    return kHlslStreamViewInset;
    case PT_PC_SHADER_RESOLVE_4X:           return kHlslResolve4x;
    case PT_PC_SHADER_RESAMPLE_LANCZOS3_Y:  return kHlslResampleLanczos3Y;
    case PT_PC_SHADER_COPY_VIEW:            return kHlslCopyView;
    case PT_PC_SHADER_COPY_VIEW_CAS:        return kHlslCopyViewCas;
    case PT_PC_SHADER_ENCODE_CHROMA:        return kHlslEncodeChroma;
    case PT_PC_SHADER_ENCODE_Y:             return kHlslEncodeY;
    case PT_PC_SHADER_ENCODE_LEGACY_CHROMA: return kHlslEncodeLegacyChroma;
    case PT_PC_SHADER_ENCODE_LEGACY_Y:      return kHlslEncodeLegacyY;
    default:                                return NULL;
    }
}

typedef struct {
    int attempted;
    int ok;
    uint8_t *bytes;
    size_t len;
} shader_cache_entry_t;

static SRWLOCK g_cache_lock = SRWLOCK_INIT;
static shader_cache_entry_t g_cache[16];
static PFN_D3DCompile g_pfn_compile = NULL;

static PFN_D3DCompile load_d3dcompile(void) {
    if (g_pfn_compile) return g_pfn_compile;
    wchar_t sys_dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (n == 0 || n + 20 >= MAX_PATH) return NULL;
    wchar_t dll_path[MAX_PATH];
    _snwprintf_s(dll_path, MAX_PATH, _TRUNCATE, L"%s\\d3dcompiler_47.dll", sys_dir);
    HMODULE mod = LoadLibraryW(dll_path);
    if (!mod) return NULL;
    g_pfn_compile = (PFN_D3DCompile)GetProcAddress(mod, "D3DCompile");
    return g_pfn_compile;
}

int pt_get_patched_shader_dxbc(
    pt_pc_shader_id_t id,
    const uint8_t **out_bytes,
    size_t *out_len,
    char *err_buf,
    size_t err_buf_size
) {
    if (out_bytes) *out_bytes = NULL;
    if (out_len) *out_len = 0;
    if ((int)id <= 0 || (int)id >= 16) return 0;

    AcquireSRWLockShared(&g_cache_lock);
    if (g_cache[id].attempted) {
        int ok = g_cache[id].ok;
        if (ok) {
            if (out_bytes) *out_bytes = g_cache[id].bytes;
            if (out_len) *out_len = g_cache[id].len;
        }
        ReleaseSRWLockShared(&g_cache_lock);
        return ok;
    }
    ReleaseSRWLockShared(&g_cache_lock);

    AcquireSRWLockExclusive(&g_cache_lock);
    if (!g_cache[id].attempted) {
        g_cache[id].attempted = 1;
        const char *src = get_hlsl_source(id);
        PFN_D3DCompile compile_fn = load_d3dcompile();
        if (!src || !compile_fn) {
            if (err_buf && err_buf_size) snprintf(err_buf, err_buf_size, "d3dcompiler_47.dll unavailable");
        } else {
            ID3DBlob *code = NULL;
            ID3DBlob *errs = NULL;
            HRESULT hr = compile_fn(
                src, strlen(src), pt_pc_shader_name(id),
                NULL, NULL, "main", "ps_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                &code, &errs
            );
            if (SUCCEEDED(hr) && code) {
                SIZE_T sz = code->lpVtbl->GetBufferSize(code);
                const void *ptr = code->lpVtbl->GetBufferPointer(code);
                uint8_t *copy = (uint8_t *)malloc(sz);
                if (copy) {
                    memcpy(copy, ptr, sz);
                    g_cache[id].bytes = copy;
                    g_cache[id].len = (size_t)sz;
                    g_cache[id].ok = 1;
                }
            } else if (err_buf && err_buf_size) {
                if (errs) {
                    snprintf(err_buf, err_buf_size, "D3DCompile failed (0x%08lx): %.200s",
                             (unsigned long)hr, (const char *)errs->lpVtbl->GetBufferPointer(errs));
                } else {
                    snprintf(err_buf, err_buf_size, "D3DCompile failed (0x%08lx)", (unsigned long)hr);
                }
            }
            if (code) code->lpVtbl->Release(code);
            if (errs) errs->lpVtbl->Release(errs);
        }
    }
    int ok = g_cache[id].ok;
    if (ok) {
        if (out_bytes) *out_bytes = g_cache[id].bytes;
        if (out_len) *out_len = g_cache[id].len;
    }
    ReleaseSRWLockExclusive(&g_cache_lock);
    return ok;
}

int pt_prepare_shader_set(const wchar_t *root, char *reason, size_t reason_size) {
    /* Check every on-disk input first, even those used by the other process.
     * A partial SteamVR update must not leave the compositor signaling alone. */
    for (int i = 1; i <= PT_PC_SHADER_ENCODE_LEGACY_Y; ++i) {
        pt_pc_shader_id_t id = (pt_pc_shader_id_t)i;
        pt_proc_role_t role = i < PT_PC_SHADER_COPY_VIEW ? PT_PROC_VRCOMPOSITOR : PT_PROC_VRSERVER;
        wchar_t path[1024];
        const char *name = pt_pc_shader_name(id);
        FILE *file = NULL;
        if (_snwprintf_s(path, 1024, _TRUNCATE, L"%ls%ls\\resources\\shaders\\d3d11\\%hs.fxo",
                         root, role == PT_PROC_VRSERVER ? L"\\drivers\\vrlink" : L"", name) < 0 ||
            _wfopen_s(&file, path, L"rb") != 0) {
            snprintf(reason, reason_size, "missing shader: %s", name);
            return 0;
        }
        long length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : 0;
        rewind(file);
        uint8_t *bytes = length > 0 && length <= 16 * 1024 * 1024 ? malloc((size_t)length) : NULL;
        pt_pc_shader_id_t detected = PT_PC_SHADER_NONE;
        int valid = bytes && fread(bytes, 1, (size_t)length, file) == (size_t)length &&
                    pt_verify_dxbc_shader(role, bytes, (size_t)length, &detected, NULL, 0) == PT_VERIFY_MATCH &&
                    detected == id;
        free(bytes);
        fclose(file);
        if (!valid) {
            snprintf(reason, reason_size, "incompatible shader: %s", name);
            return 0;
        }
    }
    for (int i = 1; i <= PT_PC_SHADER_ENCODE_LEGACY_Y; ++i) {
        if (!pt_get_patched_shader_dxbc((pt_pc_shader_id_t)i, NULL, NULL, reason, reason_size))
            return 0;
    }
    return 1;
}
