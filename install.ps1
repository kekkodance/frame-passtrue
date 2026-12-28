# Windows bootstrap. Keep variables and preferences local when piped into iex.
& {
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'
    if (-not [Environment]::Is64BitOperatingSystem -or $env:OS -ne 'Windows_NT') {
        throw 'Run this installer on your 64-bit Windows PC.'
    }
    if (Get-Process -Name vrcompositor,vrserver,vrmonitor -ErrorAction SilentlyContinue) {
        throw 'Close SteamVR before installing frame-passtrue.'
    }

    $base = 'https://raw.githubusercontent.com/kekkodance/frame-passtrue/builds'
    $asset = 'frame-passtrue-windows.zip'
    $tmp = Join-Path ([IO.Path]::GetTempPath()) "frame-passtrue-$([guid]::NewGuid())"
    New-Item -ItemType Directory -Path $tmp | Out-Null
    try {
        Write-Host '[frame-passtrue] Downloading the latest build...'
        Invoke-WebRequest -UseBasicParsing -Uri "$base/SHA256SUMS.txt" -OutFile "$tmp\SHA256SUMS.txt"
        $pattern = '^([a-fA-F0-9]{64})  ' + [regex]::Escape($asset) + '$'
        $lines = @(Get-Content -LiteralPath "$tmp\SHA256SUMS.txt" | Where-Object { $_ -cmatch $pattern })
        if ($lines.Count -ne 1) { throw 'Missing or ambiguous Windows checksum.' }

        $hash = $lines[0].Substring(0, 64)
        Invoke-WebRequest -UseBasicParsing -Uri "$base/${asset}?sha256=$hash" -OutFile "$tmp\$asset"
        if ((Get-FileHash -LiteralPath "$tmp\$asset" -Algorithm SHA256).Hash -ne $hash) {
            throw 'Windows download failed verification.'
        }
        $kit = Join-Path $tmp 'package'
        Expand-Archive -LiteralPath "$tmp\$asset" -DestinationPath $kit
        $installer = [scriptblock]::Create([IO.File]::ReadAllText("$kit\install.ps1"))
        & $installer -PackageDir $kit
    } finally {
        Remove-Item -LiteralPath $tmp -Recurse -Force
    }
}
