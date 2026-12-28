"""Pixel regression tests. Run on the directory written by test_spirv_patch."""
import argparse
from pathlib import Path
import subprocess
import numpy as np
from decoder import Decoder

if not __debug__:
    raise RuntimeError("Pixel tests require Python assertions enabled")

KEY = np.array([1, 0, 0], np.float32)  # Vulkan sample order V,Y,U


def encode(rgb):
    rgb = np.asarray(rgb, dtype=np.float32)
    y = rgb @ np.array([.2126, .7152, .0722], np.float32)
    vyu = np.stack([.500489 + .635001*(rgb[..., 0]-y), y,
                    .500489 + .538909*(rgb[..., 2]-y)], axis=-1)
    return np.rint(vyu.clip(0, 1)*1023)/1023


def check_footprints(dec):
    # 16 possible 2x2 key masks, 25 phases, saturated and near-neutral colors.
    # Change only the distant probes. No probe should paint a valid local color.
    colors = np.array([[r, g, b] for r in (0, .15, .5, .85, 1)
                       for g in (0, .15, .5, .85, 1) for b in (0, .15, .5, .85, 1)])
    mask, x, y, ci = np.indices((16, 5, 5, len(colors))).reshape(4, -1)
    pos = np.column_stack((x, y)).astype(np.float32)*.375 + 15.25
    local = encode(colors[ci])
    dx, dy = (pos-15).T/2
    weights = np.array([(1-dx)*(1-dy), dx*(1-dy), (1-dx)*dy, dx*dy])
    alpha = np.sum(weights * ((mask >> np.arange(4)[:, None]) & 1), axis=0)[:, None]

    def sample(p):
        i = (p[:, 0] > 16)*1 + (p[:, 1] > 16)*2
        inside = np.where(((mask >> i) & 1)[:, None], local, KEY)
        outside = np.where((p[:, 1:] > 18), KEY, encode([0, .2, 1]))
        value = np.where((np.abs(p-16).max(axis=1) > 2)[:, None], outside, inside)
        return np.where((p == pos).all(axis=1)[:, None], local*alpha + KEY*(1-alpha), value)

    rgba = dec.run(pos, (32, 32), sample)
    expected = dec.center(local).clip(0, 1)*alpha
    error = np.abs(rgba[:, :3].clip(0, 1)-expected).max()
    print(f"  {len(pos)} mask/phase/color cases: max channel error {error*255:.2f}/255")
    np.testing.assert_allclose(rgba[:, 3:], alpha, atol=1e-5)
    assert error < .005, "a distant probe recolored a foreground pixel"


def check_smear(dec):
    # Neutral window with UV dragged toward the key by deblocking. Preserve
    # center luma, reject dark transitions, recover both bright and dark edges.
    clean = encode([[1, 1, 1], [.04]*3, [1]*3, [.04]*3])
    dirty = clean.copy()
    dirty[:, [0, 2]] = .82*dirty[:, [0, 2]] + .18*KEY[[0, 2]]
    pos = np.full((4, 2), 16, np.float32)
    def sample(p):
        outer = (np.abs(p-16).max(axis=1) > 2)[:, None]
        near_key = (p[:, 1:] > 16) & (np.arange(4)[:, None] >= 2)
        return np.where((p[:, 1:] > 18) | near_key, KEY, np.where(outer, clean, dirty))
    expected = np.array([[1], [1], [.5], [.5]]) * np.column_stack((dec.center(clean), np.ones(4)))
    np.testing.assert_allclose(dec.run(pos, (32, 32), sample), expected, atol=.012)
    # A heavily smeared key tap can fall below the hard key threshold.
    dirty[:] = [.74, 0, .26]
    np.testing.assert_allclose(dec.run(pos, (32, 32), sample), 0, atol=1e-6)
    # Rounded samples from Main10 red icons at QP 30 (NVENC and x265).
    dirty[:] = [[.999, .163, .324], [.998, .158, .363]]*2
    expected = np.array([[1], [1], [.5], [.5]]) * np.column_stack(
        (dec.center(dirty).clip(0, 1), np.ones(4)))
    np.testing.assert_allclose(dec.run(pos, (32, 32), sample).clip(0, 1), expected, atol=.001)


def bilinear(plane, p):
    h, w = plane.shape[:2]
    xy = np.clip(p-.5, [0, 0], [w-1, h-1])
    x, y = xy.astype(int).T
    x1, y1 = np.minimum(x+1, w-1), np.minimum(y+1, h-1)
    u, v = (xy - np.column_stack((x, y))).astype(np.float32).T
    u, v = u[:, None], v[:, None]
    return ((1-v)*((1-u)*plane[y, x] + u*plane[y, x1])
            + v*((1-u)*plane[y1, x] + u*plane[y1, x1]))


def taskbar(side):
    # Work in 4:2:0 blocks for exact local ground truth. Equal scaling of the
    # icon and its padding moves the icon into the five-pixel border zone.
    frame = np.full((96, 160, 3), .16, np.float32)
    frame[72:] = KEY
    frame[:72] = encode(frame[:72])
    for i, color in enumerate([[0, .3, 1], [1, 0, 0], [0, 1, 0], [0, 1, 1],
                               [1, 1, 0], [1, 0, 1], [1, 1, 1]]):
        x, y = 16+20*i, 72 - max(1, side//2)
        frame[y-side:y, x:x+side] = encode(color)
    return frame


def hevc(frames, ffmpeg, encoder, qp):
    # Real full-range Main10 round trip, in memory. Planar 10-bit order Y,U,V.
    h, w = frames.shape[1:3]
    y = frames[..., 1].repeat(2, axis=1).repeat(2, axis=2)
    raw = np.concatenate([p.reshape(len(frames), -1) for p in (y, frames[..., 2], frames[..., 0])], axis=1)
    def run(args, data):
        return subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", *args],
                              input=data, stdout=subprocess.PIPE, check=True).stdout
    fmt = ["-f", "rawvideo", "-pix_fmt", "yuv420p10le"]
    options = (["-x265-params", f"log-level=error:qp={qp}:pools=2"] if encoder == "libx265"
               else ["-rc", "constqp", "-qp", str(qp), "-pix_fmt", "p010le"])
    stream = run([*fmt, "-s", f"{2*w}x{2*h}", "-i", "-", "-c:v", encoder,
                  *options, "-color_range", "pc", "-f", "hevc", "-"], np.rint(raw*1023).astype("<u2").tobytes())
    decoded = np.frombuffer(run(["-i", "-", *fmt, "-"], stream), "<u2").reshape(raw.shape)
    y, u, v = np.split(decoded.astype(np.float32)/1023, [4*h*w, 5*h*w], axis=1)
    return y.reshape(-1, 2*h, 2*w, 1), np.stack((v, u), axis=-1).reshape(-1, h, w, 2)


def check_icons(dec, frames, planes=None):
    y, x = np.mgrid[116:150, 8:312].reshape(2, -1)
    pos = np.column_stack((x, y)).astype(np.float32)+.5
    worst = []
    for i, frame in enumerate(frames):
        if planes is None:
            luma = frame[..., 1:2].repeat(2, axis=0).repeat(2, axis=1)
            chroma = frame[..., [0, 2]]
        else:
            luma, chroma = planes[0][i], planes[1][i]

        def sample(p):
            vyu = np.empty((len(p), 3), np.float32)
            vyu[:, [0, 2]] = bilinear(chroma, p/2)
            vyu[:, 1:2] = bilinear(luma, p)
            return vyu
        rgba = dec.run(pos, (320, 192), sample)
        # Compare with *decoded* video. 4:2:0 and codec blur already there is
        # not caused by the patch. Exclude the two mixed rows from this metric.
        center = dec.center(sample(pos)).clip(0, 1)
        opaque = y < 143
        worst.append(np.abs(rgba[opaque, :3].clip(0, 1) - center[opaque]).max()*255)
        coverage = np.clip((145 - (y+.5))/2, 0, 1)
        np.testing.assert_allclose(rgba[:, 3], coverage, atol=.001)
        mixed = ~opaque
        assert np.all(rgba[mixed, :3] >= 0)
        assert np.all(rgba[mixed, :3] <= coverage[mixed, None] + .001)
        # Both mixed rows have only the last neutral foreground row as
        # non-key support. A red or blue fringe must fail even at low alpha.
        if planes is None:
            gray = dec.center(encode([[.16]*3]))
            np.testing.assert_allclose(rgba[mixed, :3], coverage[mixed, None]*gray, atol=.001)
    print("  32/16/8/4/2 px icons, peak added RGB error /255:", " ".join(f"{e:.2f}" for e in worst))
    assert max(worst) < (12 if planes else 1), "unexpected taskbar color change"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("patched", type=Path)
    parser.add_argument("--ffmpeg", help="also test HEVC at two quantization levels")
    parser.add_argument("--encoder", choices=("libx265", "hevc_nvenc"), default="libx265")
    args = parser.parse_args()
    frames = np.stack([taskbar(n) for n in (16, 8, 4, 2, 1)])
    compressed = {}
    if args.ffmpeg:
        for qp in (18, 30):
            compressed[qp] = hevc(frames, args.ffmpeg, args.encoder, qp)
    for suffix in ("", "_dr"):
        path = args.patched / f"distort_ps_achromatic_se2_ck{suffix}.spv"
        print(path.name)
        for site in range(2):
            dec = Decoder(path, site)
            check_icons(dec, frames)
            check_footprints(dec)
            check_smear(dec)
            for qp, planes in compressed.items():
                print(f"  {args.encoder} QP {qp}")
                check_icons(dec, frames, planes)
    print("Pixel regressions passed")
