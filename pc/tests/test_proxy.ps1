# Local-only integration test. Launch WARP in both roles without starting SteamVR.
param([Parameter(Mandatory)][string]$SteamVRPath)
$ErrorActionPreference = 'Stop'
$pc = Split-Path $PSScriptRoot
$tmp = Join-Path ([IO.Path]::GetTempPath()) "passtrue-$([guid]::NewGuid())"
$bin = "$tmp\bin\win64"
$driver = "$tmp\drivers\vrlink\bin\win64"
$oldLocal = $env:LOCALAPPDATA
$oldDisable = $env:DISABLE_FRAME_PASSTRUE
function Test-Role($role, $count, $fallback, $message) {
    $file = "$env:LOCALAPPDATA\frame-passtrue\$role.state"
    if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file }
    & "$bin\$role.exe" --proxy $SteamVRPath
    if ($LASTEXITCODE) { throw "Proxy rendering failed for $role" }
    $lines = Get-Content -LiteralPath $file
    if ($lines -notcontains "patched_count=$count" -or $lines -notcontains "fallback_count=$fallback" -or
        !($lines -like "last_note=$message*")) {
        throw "Unexpected proxy state for ${role}: $lines"
    }
}
try {
    $env:LOCALAPPDATA = "$tmp\local"
    $env:DISABLE_FRAME_PASSTRUE = '0'
    New-Item -ItemType Directory -Path $bin, $driver, $env:LOCALAPPDATA -Force | Out-Null
    foreach ($role in 'vrcompositor','vrserver') {
        Copy-Item -LiteralPath "$pc\obj\test_render.exe" -Destination "$bin\$role.exe"
    }
    foreach ($dir in $bin, $driver) {
        Copy-Item -LiteralPath "$pc\dist\d3d11.dll" -Destination $dir
    }
    foreach ($prefix in '', 'drivers\vrlink\') {
        $rel = "${prefix}resources\shaders\d3d11"
        New-Item -ItemType Directory -Path "$tmp\$rel" -Force | Out-Null
        foreach ($name in 'stream_view_inset_ps', 'stream_multi_view_resolve_4x_ps', 'resample_lanczos3_y_ps',
                'genforencode_ps_copy_view', 'genforencode_ps_copy_view_cas', 'encode_rgb_to_yuv_ps_chroma',
                'encode_rgb_to_yuv_ps_y', 'encode_rgb_to_yuv_legacy_ps_chroma', 'encode_rgb_to_yuv_legacy_ps_y') {
            $src = "$SteamVRPath\$rel\$name.fxo"
            if (Test-Path -LiteralPath $src) { Copy-Item -LiteralPath $src -Destination "$tmp\$rel" }
        }
    }
    Test-Role vrcompositor 3 0 'patched'
    Test-Role vrserver 6 0 'patched'
    # Hold the session open between processes, as SteamVR does.
    $event = [Threading.EventWaitHandle]::new($false, 'ManualReset',
        ('Local\frame-passtrue-stop:' + $tmp.ToLowerInvariant().Replace('\','/')))
    try {
        [IO.File]::AppendAllText("$driver\d3d11.dll", 'mismatch')
        Test-Role vrcompositor 0 1 'preflight failed: missing or mismatched'
        if (!$event.WaitOne(0)) { throw 'Fallback did not signal the other process' }
        Copy-Item -LiteralPath "$pc\dist\d3d11.dll" -Destination $driver -Force
        Test-Role vrserver 0 1 'peer disabled'
    } finally { $event.Dispose() }
    Remove-Item -LiteralPath "$tmp\drivers\vrlink\resources\shaders\d3d11\encode_rgb_to_yuv_ps_y.fxo"
    Test-Role vrcompositor 0 1 'preflight failed: missing shader'
    Write-Output 'Windows proxy integration tests passed'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    $env:DISABLE_FRAME_PASSTRUE = $oldDisable
    Remove-Item -LiteralPath $tmp -Recurse -Force
}
