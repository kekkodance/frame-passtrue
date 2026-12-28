# Testing and troubleshooting

## Check a live session

Connect through Steam Link, enable passthrough and open the desktop. On Steam Frame:

```sh
~/.local/share/frame-passtrue/status.sh
```

Look for `layer LOADED`, a state `pid` matching the current compositor, `distort_ck_patched` above zero and `fallback_count=0`. `fsharp_ck_patched` counts sharpening shader creations. Before connecting, the layer may show `initialized` with zero patches.

On Windows, from the extracted release folder:

```powershell
powershell -ExecutionPolicy Bypass -File .\status.ps1
```

Check both DLL locations and the two state files. Look for `enabled=1`, `abi_failed=0`, nonzero `patched_count` and `fallback_count=0`. State files can outlive a session, so check the process IDs if the output looks stale. If you specified a custom `-SteamVRPath` during installation, pass the same path to status and uninstall.

**If you see red instead of passthrough**, check that both devices have the matching release. To temporarily disable the PC component, close SteamVR, run the following command and reconnect:

```powershell
powershell -ExecutionPolicy Bypass -File .\toggle.ps1 off
```

Use `on` to re-enable it. The toggle persists across reinstalls. The environment overrides are `DISABLE_FRAME_PASSTRUE=1` on Windows and `DISABLE_VK_LAYER_FRAME_PASSTRUE=1` on the Frame, set before SteamVR starts.

## Pixel regressions

Run from the project root on Windows with SteamVR installed, Python 3 and Visual Studio x64 C tools. No headset connection or SteamVR restart is needed.

```powershell
# First run: install NumPy and imageio-ffmpeg in pc\obj\pixels\venv
powershell -ExecutionPolicy Bypass -File pc\test-pixels.ps1 -Setup -Nvenc
# Subsequent runs
powershell -ExecutionPolicy Bypass -File pc\test-pixels.ps1 -Nvenc
```

Omit `-Nvenc` on machines without NVIDIA HEVC Main10 support. The suite always runs software x265. Use `-SteamVRPath` for another SteamVR location. `spirv-val.exe` runs if available on `PATH` or supplied via `-SpirvVal`.

The runner compiles the Frame patcher locally, applies it to the PC SteamVR Vulkan shaders, and replays the emitted distortion instructions on the CPU. It checks both sites in both distortion variants against 125 colors, 16 transparency masks and 25 sampling positions. It also checks red fringe repair, false transparency, and 2–32 px icons on a dark taskbar before and after HEVC at QP 18 and 30. Temporary patched shaders are deleted after each run.

The reported error measures extra color changes relative to the decoded video in opaque regions. Ordinary 4:2:0 blur and compression can still be visible. The tests model centered bilinear sampling; they don't exercise the headset GPU, optics, foveated sharpening or a live Steam Link session.

## Visual checks

- Compare the desktop near and far, with sharpening on and off. Check saturated greens, small red and blue icons, text, and light and dark window borders.
- Move your head and change your gaze. Watch for flicker, holes, color spreading outside an icon and visible seams between views.
- Turn passthrough off, then back on. Check the stock path with the PC component disabled.
- After a SteamVR update, repeat these checks and inspect the runtime counters. Include both component versions and the SteamVR version when reporting a regression.
