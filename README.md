<div align="center">
  <img src="assets/icon.svg" width="128" height="128" alt="frame-passtrue logo" />
  <h1>
    frame-passtrue
  </h1>
</div>

<img width="1078" alt="Desktop colors with SteamVR's green key and with PassTrue" src="assets/comparison.svg" />


Fixes washed-out greens on your **Steam Frame** when viewing your PC desktop in **passthrough** over Steam Link VR.

- **Full-color desktop**: keeps greens in your wallpaper, games and taskbar icons intact without making them transparent
- **Cleaner window edges**: keeps nearby icons from bleeding color into the taskbar as you move away from the desktop
- **Automatic switching**: falls back to SteamVR's default passthrough when you connect to a PC without `frame-passtrue`
- **Non-destructive**: leaves Valve's original files untouched on both devices

> [!WARNING]
> Install `frame-passtrue` on **both** your Steam Frame and your **Windows PC**, in that order. The PC uses a special color to mark transparent areas. Without the matching headset component, you may see red instead of passthrough.

## Install with Cornice

### Steam Frame

Disconnect from your PC, open **Konsole** on your Steam Frame, and run:

```sh
curl -fsSL https://raw.githubusercontent.com/kekkodance/cornice/main/install.sh | sh -s -- --enable passtrue
```

This installs [Cornice](https://github.com/kekkodance/cornice) with **PassTrue** already enabled.

### Windows PC

Close **SteamVR**, open **PowerShell** on your PC, and run:

```powershell
irm https://raw.githubusercontent.com/kekkodance/cornice/main/install-passtrue-pc.ps1 | iex
```

Then in the headset, connect to your PC through **Steam Link**, enable **passthrough**, and open your desktop. You can toggle **PassTrue** or check for updates anytime in **Settings -> Cornice**.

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

Close **SteamVR**, open **PowerShell** on your PC, and run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\frame-passtrue\uninstall.ps1"
```

On your Steam Frame, toggle **PassTrue** off in **Settings -> Cornice**, or remove Cornice completely from **Konsole**:

```sh
curl -fsSL https://raw.githubusercontent.com/kekkodance/cornice/main/uninstall.sh | sh
```


## License

**All Rights Reserved.**

Copyright © 2026 [kekkodance](https://github.com/kekkodance)

The source code in this repository is made publicly available for **viewing purposes only**. No license is granted to copy, modify, distribute, sublicense, or use this code in any project, commercial or non-commercial, _without explicit written permission from the author._

Per [GitHub's Terms of Service](https://docs.github.com/en/site-policy/github-terms/github-terms-of-service#5-license-grant-to-other-users), you are permitted to view and fork this repository solely for the purpose of submitting Pull Requests or contributing back to **this** upstream project.
