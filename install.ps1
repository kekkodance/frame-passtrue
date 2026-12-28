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

    $keygen = @(
        "$env:SystemRoot\System32\OpenSSH\ssh-keygen.exe"
        "$env:ProgramFiles\Git\usr\bin\ssh-keygen.exe"
    ) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    if (!$keygen) {
        throw 'Enable OpenSSH Client in Windows Optional Features or install Git for Windows to verify the release signature.'
    }

    $repo = 'kekkodance/frame-passtrue'
    $base = "https://github.com/$repo/releases/latest/download"
    $asset = 'frame-passtrue-windows.zip'
    $tmp = Join-Path ([IO.Path]::GetTempPath()) "frame-passtrue-$([guid]::NewGuid())"
    New-Item -ItemType Directory -Path $tmp | Out-Null
    try {
        Write-Host '[frame-passtrue] Verifying the latest release...'
        Invoke-WebRequest -UseBasicParsing -Uri "https://raw.githubusercontent.com/$repo/main/.github/release-signing.pub" -OutFile "$tmp\key.pub"
        $key = [IO.File]::ReadAllText("$tmp\key.pub").Trim()
        if ($key -cnotmatch '\Assh-ed25519[ \t]+([A-Za-z0-9+/]+=*)(?:[ \t]+[^\r\n]*)?\z') {
            throw 'Invalid release public key.'
        }
        [IO.File]::WriteAllText("$tmp\signers", "frame-passtrue ssh-ed25519 $($Matches[1])`n", [Text.Encoding]::ASCII)
        Invoke-WebRequest -UseBasicParsing -Uri "$base/SHA256SUMS.txt" -OutFile "$tmp\SHA256SUMS.txt"
        Invoke-WebRequest -UseBasicParsing -Uri "$base/SHA256SUMS.txt.sig" -OutFile "$tmp\SHA256SUMS.txt.sig"

        # Direct file redirection preserves the signed LF bytes without adding a BOM.
        $verify = Start-Process -FilePath $keygen -WorkingDirectory $tmp -NoNewWindow -Wait -PassThru `
            -RedirectStandardInput "$tmp\SHA256SUMS.txt" `
            -ArgumentList '-Y verify -f signers -I frame-passtrue -n frame-passtrue-release -s SHA256SUMS.txt.sig'
        if ($verify.ExitCode -ne 0) { throw 'Release signature verification failed.' }
        $pattern = '^([a-fA-F0-9]{64})  ' + [regex]::Escape($asset) + '$'
        $lines = @(Get-Content -LiteralPath "$tmp\SHA256SUMS.txt" | Where-Object { $_ -cmatch $pattern })
        if ($lines.Count -ne 1) { throw 'Missing or ambiguous Windows checksum.' }

        Invoke-WebRequest -UseBasicParsing -Uri "$base/$asset" -OutFile "$tmp\$asset"
        if ((Get-FileHash -LiteralPath "$tmp\$asset" -Algorithm SHA256).Hash -ne $lines[0].Substring(0, 64)) {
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
