# Exercise the Frame patcher on Windows using the PC SteamVR Vulkan shaders.
param(
    [string]$SteamVRPath = "${env:ProgramFiles(x86)}\Steam\steamapps\common\SteamVR",
    [switch]$Setup,
    [switch]$Nvenc,
    [string]$SpirvVal = ""
)
$ErrorActionPreference = "Stop"
$frame = Join-Path (Split-Path $PSScriptRoot) "frame"
$obj = Join-Path $PSScriptRoot "obj\pixels"
$venv = Join-Path $obj "venv"
$python = Join-Path $venv "Scripts\python.exe"
$shaders = Join-Path $SteamVRPath "resources\shaders\vulkan"
if (!(Test-Path $shaders)) { throw "Missing $shaders. Specify -SteamVRPath." }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw "MSVC x64 build tools required" }
New-Item -ItemType Directory -Force $obj | Out-Null
if ($Setup) {
    & python -m venv $venv
    if ($LASTEXITCODE) { throw "Could not create Python environment" }
    & $python -m pip install numpy imageio-ffmpeg
    if ($LASTEXITCODE) { throw "Pixel dependency installation failed" }
}
if (!(Test-Path $python)) { throw "Run with -Setup once to prepare the PC test environment" }
$ffmpeg = & $python -c "import imageio_ffmpeg; print(imageio_ffmpeg.get_ffmpeg_exe())"
if ($LASTEXITCODE) { throw "Could not find FFmpeg" }
if (!$SpirvVal) {
    $SpirvVal = (Get-Command spirv-val.exe -ErrorAction SilentlyContinue).Source
}

$cmd = Join-Path $obj "compile.cmd"
@"
@echo off
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c11 /O2 /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Fo"$obj\\" /Fe"$obj\test_spirv_patch.exe" "$frame\tests\test_spirv_patch.c" "$frame\src\spirv_patch.c"
"@ | Set-Content $cmd -Encoding ASCII
& $cmd
if ($LASTEXITCODE) { throw "Frame patcher compilation failed" }
$tmp = Join-Path $obj ([guid]::NewGuid().ToString())
New-Item -ItemType Directory $tmp | Out-Null
try {
    & "$obj\test_spirv_patch.exe" $shaders $tmp
    if ($LASTEXITCODE) { throw "Frame patch tests failed" }
    if ($SpirvVal) {
        foreach ($file in Get-ChildItem "$tmp\*.spv") {
            & $SpirvVal --target-env vulkan1.3 $file.FullName
            if ($LASTEXITCODE) { throw "spirv-val failed: $file" }
            Write-Output "[spirv-val] $($file.Name) OK"
        }
    } else {
        Write-Warning "spirv-val not found; skipping external validation"
    }
    $encoders = @("libx265")
    if ($Nvenc) { $encoders += "hevc_nvenc" }
    foreach ($encoder in $encoders) {
        & $python -B "$frame\tests\test_pixels.py" $tmp --ffmpeg $ffmpeg --encoder $encoder
        if ($LASTEXITCODE) { throw "Pixel tests failed ($encoder)" }
    }
} finally {
    Remove-Item -LiteralPath $tmp -Recurse -Force
}
