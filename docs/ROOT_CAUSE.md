# Root Cause & Technical Architecture

## 1. Why PC Desktop Greens Are Muted Only When Passthrough Is Enabled

When Steam Link VR streams from a Windows PC to Valve Steam Frame with passthrough active:

1. **Negotiation (`driver_vrlink.dll` ↔ Frame `vrlink`):**
   - Frame advertises chroma-key passthrough (`client chroma key color=2` = Green, `flags=0`).
   - PC `driver_vrlink.dll` defaults to `chromaKeyMode = 0` (Auto → Protect Content for desktop/alpha passthrough), `chromaKeyColor = 2` (Green), and `chromaKeyNoiseFloor = 0.30` (quantized to `uint8` `77`, halved to `0.151` linear for host `Prop 2129`).
2. **Host Desaturation (`vrcompositor.exe`):**
   - Before writing into `driver_vrlink`'s `DXGI_FORMAT_R8G8B8A8_UNORM_SRGB` swapchain, `vrcompositor.exe` runs one of three pixel shaders:
     - `resources\shaders\d3d11\stream_view_inset_ps.fxo`
     - `resources\shaders\d3d11\stream_multi_view_resolve_4x_ps.fxo`
     - `resources\shaders\d3d11\resample_lanczos3_y_ps.fxo`
   - When `g_bConvertAlphaToChromaKey > 0` and `g_bProtectContent > 0`, every pixel with green key strength `G - max(R, B) > 0.151` (linear) is desaturated toward its BT.709 luminance (`dot(rgb, (0.2126, 0.7152, 0.0722))`) by `0.151 / keyStrength` so desktop greens cannot accidentally punch holes through to passthrough.
   - Transparent passthrough pixels (`a == 0`) are filled with `#00FF00` and alpha is discarded (`o0.w = 1.0`).
3. **Host YUV Encoding (`driver_vrlink.dll`):**
   - `genforencode_ps_copy_view[_cas].fxo` copies the swapchain views into a `1344×5376` (`4 × 1344×1344` stacked) `DXGI_FORMAT_R16G16B16A16_FLOAT` `RGBAtlas` (overwriting `o0.w = 1.0`).
   - `encode_rgb_to_yuv_ps_chroma.fxo` runs an 8×8 separable chroma filter (`[-9, -16, 32, 122, 122, 32, -16, -9] / 258`) into `Chroma` (`P010` 10-bit 4:2:0).
   - `encode_rgb_to_yuv_ps_y.fxo` runs a 10-iteration sharp-YUV binary search for `Y`.
4. **Headset Decode & Despill (Steam Frame `vrcompositor`):**
   - Hardware HEVC 10-bit decode feeds **raw unconverted YUV** directly to Vulkan fragment shaders (`VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16`, channel mapping `.r = V (Cr)`, `.g = Y`, `.b = U (Cb)`):
     - `distort_ps_achromatic_se2_ck.spv`
     - `distort_ps_achromatic_se2_ck_dr.spv`
     - `fsharp_vr_se2_ck_ps.spv` (when sharpening is enabled)
   - These shaders run BT.709 full-range YUV→RGB (`offset = (0, 0.501960814, 0.501960814)`), key out green, and run green despill on remaining edge pixels.

---

## 2. Out-of-Gamut YUV Mathematics

Because Steam Frame decodes full-range BT.709 `(Y, U, V)` directly in its fragment shaders without clamping through an intermediate RGB surface, any `(U, V)` outside the BT.709 RGB chroma hexagon is strictly disjoint from all RGB colors in `[0, 1]³`, even under arbitrary 4:2:0 luma/chroma mismatches.

From PC `encode_rgb_to_yuv_ps_chroma.fxo`:
$$Y = 0.2126\,R + 0.7152\,G + 0.0722\,B$$
$$U = 0.500489 + 0.538909\,(B - Y) = 0.500489 - 0.11457\,R - 0.38543\,G + 0.50000\,B$$
$$V = 0.500489 + 0.635001\,(R - Y) = 0.500489 + 0.50000\,R - 0.45415\,G - 0.04585\,B$$

Eliminating $G$ ($0.45415 / 0.38543 = 1.1783 \approx 1.1785$):
$$M(U, V) = V - 1.1785\,U \approx -0.0893 + 0.6350\,(R - B)$$

Over the entire RGB cube $(R, G, B) \in [0, 1]^3$ and all $Y \in [0, 1]$:
- **Valid RGB gamut:** $M(U, V) \in [-0.7243,\; +0.5457]$
- **Passthrough sentinel `(Y = 0.0, U = 0.0, V = 1.0)`:** $M = +1.0000$ (margin **`+0.4543`** before compression). Frame uses `M > +0.70` after decoding. The PC can use a tighter threshold before compression.
- **In-band magic block `(Y = 0.5, U = 1.0, V = 0.0)`:** $M = -1.1785$ (margin **`-0.4542`**, ~465 steps in 10-bit HEVC; threshold `M < -0.85`)

### Preventing 8-Tap Filter Overshoot & 4:2:0 / HEVC Edge Fringing
1. **8-tap overshoot clamp:** Valve’s stock chroma filter has negative lobes summing to `-50/258` per axis and does not clamp filtered RGB before computing `(U, V)`. In OOG-YUV mode, `frame-passtrue` clamps opaque filtered RGB to `[0, 1]³` before encoding.
2. **Opaque tap extension:** For foreground blocks near a passthrough edge, passthrough taps in the 8×8 filter window are replaced by the 2×2 block's average opaque RGB. The weights sum to `258² = 66564`. Both modern and legacy encoders zero luma for blocks with less than 50% average opacity.
3. **Sentinel-safe sharp-YUV luma + boundary sync:** In `encode_rgb_to_yuv_ps_y`, any luma pixel whose parent 2×2 chroma block was marked sentinel (`M > 0.65`) is forced to `Y = 0.0` (preventing bright-Y over sentinel-UV boundary blocks), and any sentinel/magic neighbor tap (`M > 0.59` or `M < -0.85`) in the sharp-YUV solver is replaced with the pixel's own clean `(U, V)`.
4. **4-tap unmixing + 8-probe edge detection on Frame:** HEVC deblocking and hardware filtering can smear the step between opaque chroma `(0.5, 0.5)` and sentinel `(0.0, 1.0)`, producing a red border.
   - `distort_ps_achromatic_se2_ck[_dr]` samples the 4 surrounding chroma centers plus 8 outer probes (cardinal `±4 px` + diagonal `±5 px`).
   - **Interior pixels** (none of the 12 taps hits `M > 0.70`): return Valve's untouched `vec4(srgb, 1.0)`.
   - **Border pixels:** classify `M > 0.70` as passthrough. Near a true sentinel, also reject dark transitions with `M > 0.25 && rawB < -0.10 && Y < 0.08`. Preserve full-resolution center RGB for opaque footprints. Mixed footprints use normalized foreground samples and bilinear coverage. For probable key contamination on a neutral edge (`abs(U+V-1) < 0.025`, `V > U`, and `rawR > 1.02` or `rawB < -0.02`), use the local luma for all three channels. This conservative heuristic can leave weaker color shifts untouched.
   - **`fsharp_vr_se2_ck_ps`** probes the same 8 cardinal/diagonal offsets using `Binding 5[2].xy` (`invTexSize`) and `OpKill`s across the border zone so the foveated sharpening overlay hands edge pixels cleanly to `distort_ck`.

---

### Why distant taskbar icons caused blue bleed

The earlier repair chose the lowest `M` among eight probes and copied its UV onto the edge. Since `M` tracks `R-B`, this favors blue and cyan. The search radius stays fixed in video pixels as the taskbar shrinks, so a probe can land on an icon several pixels away. Outer probes now contribute only a boolean. The color comes entirely from the local footprint.

Compression also pushes some opaque pixels outside the source gamut. In a Main10 NVENC QP 30 regression scene a red icon reached `M = 0.618`; the previous `0.59` cutoff punched holes in it. The higher decode threshold and near-zero luma requirement for weak transitions address both observed failure modes. The [pixel tests](../frame/tests/test_pixels.py) measure added color error against the decoded video, which can still contain ordinary 4:2:0 blur and compression artifacts.

## 3. End-to-End Signaling & Fail-Open Pipeline

Before replacing its first shader, each Windows process checks that both proxy DLLs are identical, verifies all nine installed shaders and compiles the replacement set. An incompatible update, failed hook or rejected replacement signals both processes to stop further substitutions. Shaders already created remain active until SteamVR exits. If the Windows status script reports a fallback, close SteamVR completely before restarting it.

```mermaid
flowchart LR
    VC["PC vrcompositor.exe<br/>(3 shaders via d3d11.dll proxy)"]
    VL["PC driver_vrlink.dll<br/>(6 shaders via d3d11.dll proxy)"]
    HEVC["NVENC 10-bit HEVC<br/>(P010 raw YUV)"]
    FR["Frame vrcompositor<br/>(3 shaders via Vulkan implicit layer)"]

    VC -- "OOG mode: full-gamut RGB + a = alpha*0.5<br/>Stock/KeyContent: stock RGB + a = 1.0" --> VL
    VL -- "a <= 0.75: OOG sentinel (0,0,1) + top-right 16x16 magic (0.5,1,0)<br/>a > 0.75: standard YUV (no magic)" --> HEVC
    HEVC --> FR
    FR -- "magic M < -0.85: OOG decoder (0% despill)<br/>magic absent: Valve unmodified stock chroma-key" --> OUT["Display"]
```
