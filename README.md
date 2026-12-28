<div align="center">
  <img src="assets/icon.svg" width="128" height="128" alt="frame-passtrue logo" />
  <h1>frame-passtrue</h1>
</div>

<img width="1078" alt="Desktop colors with SteamVR's green key and with PassTrue" src="assets/comparison.svg" />

> [!IMPORTANT]
> **`frame-passtrue` has moved into [Cornice](https://github.com/kekkodance/cornice).**
> All source code, updates, and documentation are now maintained in [kekkodance/cornice/modules/passtrue](https://github.com/kekkodance/cornice/tree/main/modules/passtrue). This repository is archived as a redirect so existing links and install commands keep working.

## Install with Cornice

### 1. Steam Frame

Disconnect from your PC, open **Konsole** on your Steam Frame, and run:

```sh
curl -fsSL https://raw.githubusercontent.com/kekkodance/cornice/main/install.sh | sh -s -- --enable passtrue
```

### 2. Windows PC

Close **SteamVR**, open **PowerShell** on your Windows PC, and run:

```powershell
irm https://raw.githubusercontent.com/kekkodance/cornice/main/install-passtrue-pc.ps1 | iex
```

## Documentation

- [PassTrue guide](https://github.com/kekkodance/cornice/blob/main/modules/passtrue/README.md)
- [Root cause & color math (`ROOT_CAUSE.md`)](https://github.com/kekkodance/cornice/blob/main/modules/passtrue/docs/ROOT_CAUSE.md)

## Uninstall

Close **SteamVR**, open **PowerShell** on your PC, and run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\frame-passtrue\uninstall.ps1"
```

On your Steam Frame, toggle **PassTrue** off in **Settings -> Cornice**, or remove Cornice completely:

```sh
curl -fsSL https://raw.githubusercontent.com/kekkodance/cornice/main/uninstall.sh | sh
```
