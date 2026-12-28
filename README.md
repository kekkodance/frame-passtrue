<div align="center">
  <img src="assets/icon.svg" width="128" height="128" alt="frame-passtrue logo" />
  <h1>
    frame-passtrue
  </h1>
</div>
<img width="1078" alt="Simulated desktop colors with SteamVR's green key and with frame-passtrue" src="assets/comparison.svg" />

Fixes washed-out greens on your **Steam Frame** when viewing your PC desktop in **passthrough** over Steam Link VR.

- **Full-color desktop**: keeps greens in your wallpaper, games and taskbar icons intact without making them transparent
- **Cleaner window edges**: keeps nearby icons from bleeding color into the taskbar as you move away from the desktop
- **Automatic switching**: falls back to SteamVR's default passthrough when you connect to a PC without `frame-passtrue`
- **No root required**: installs in your home folder on the Frame and leaves Valve's original files untouched on both devices

> [!WARNING]
> Install `frame-passtrue` on **both** your Steam Frame and your **Windows PC**, in that order. The PC uses a special color to mark transparent areas. Without the matching headset component, you may see red instead of passthrough.

## Install

### Steam Frame

Disconnect from your PC, open **Konsole** on your Steam Frame, and type in:

```sh
curl -fsSL https://raw.githubusercontent.com/kekkodance/frame-passtrue/main/install.sh | sh
```

SteamVR will restart if it's running. If it's stopped, start it and run `~/.local/share/frame-passtrue/status.sh`. Check for **layer LOADED** before continuing. You don't need `sudo` or any build tools.

### Windows PC

Close **SteamVR**, open **PowerShell** on your PC, and type in:

```powershell
irm https://raw.githubusercontent.com/kekkodance/frame-passtrue/main/install.ps1 | iex
```

Then in the headset, connect to your PC through **Steam Link**, enable **passthrough** and open your desktop.

To update, run both commands again in the same order.

To check the Windows installation while connected, run `powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\frame-passtrue\status.ps1"`. Both processes should show `patched_count` above zero and `fallback_count=0`.

If you see red instead of passthrough, close SteamVR on your PC and run `powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\frame-passtrue\toggle.ps1" off`. Restart SteamVR. Use `on` to re-enable it after checking both installations.

## How does it work?

1. **[pc/src/d3d11_proxy.c](pc/src/d3d11_proxy.c)** + **[pc/src/shader_patch.c](pc/src/shader_patch.c)** → `d3d11.dll`
   - SteamVR normally reserves green for passthrough and desaturates greens on your desktop so they don't turn transparent.
   - `frame-passtrue` patches the shaders in `vrcompositor.exe` and `vrserver.exe` to mark transparent areas with a value outside the range of normal desktop colors in the video stream.
   - Adds a small `16×16` marker in the corner of each passthrough frame so the headset knows when to use the new method.

2. **[frame/src/layer.c](frame/src/layer.c)** + **[frame/src/spirv_patch.c](frame/src/spirv_patch.c)** → `libVkLayer_frame_passtrue.so`
   - Loaded into `vrcompositor` through a Vulkan layer in `~/.local/share/vulkan/implicit_layer.d/`.
   - Checks for the marker, reconstructs the edges of your windows using local pixels and leaves SteamVR's default chroma key in place when the marker is missing.

More details on the [original issue and how the color conversion works](docs/ROOT_CAUSE.md).

## Uninstall

Close **SteamVR**, open **PowerShell** on your PC, and type in:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\frame-passtrue\uninstall.ps1"
```

Then open **Konsole** on your Steam Frame, and type in:

```sh
~/.local/share/frame-passtrue/uninstall.sh
```

## Development

[GitHub Actions](.github/workflows/ci.yml) builds and tests both components on pull requests and pushes to `main`. Once both pass on `main`, the installers pick up the new packages from the `builds` branch.

To build locally:

```sh
# On aarch64 Linux with Vulkan headers (or x86_64 Linux with gcc-aarch64-linux-gnu):
make -C frame

# Test without SteamVR (requires SPIR-V Tools, Python 3, NumPy and FFmpeg):
make -C frame test-ci
```

```powershell
# On Windows with Visual Studio 2022, the Windows SDK and SteamVR:
.\pc\build.ps1

# Run pixel regression tests with Python 3 (add -Nvenc on NVIDIA GPUs):
.\pc\test-pixels.ps1 -Setup

# Package both builds in release/:
python tools/package.py
```

## License

**All Rights Reserved.**

Copyright © 2026 [kekkodance](https://github.com/kekkodance)

The source code in this repository is made publicly available for **viewing purposes only**. No license is granted to copy, modify, distribute, sublicense, or use this code in any project, commercial or non-commercial, _without explicit written permission from the author._

Per [GitHub's Terms of Service](https://docs.github.com/en/site-policy/github-terms/github-terms-of-service#5-license-grant-to-other-users), you are permitted to view and fork this repository solely for the purpose of submitting Pull Requests or contributing back to **this** upstream project.
