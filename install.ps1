# frame-passtrue has moved into Cornice (https://github.com/kekkodance/cornice).
# This shim forwards legacy Windows PC installs to Cornice's signed PassTrue installer.
& {
    $ErrorActionPreference = 'Stop'
    Write-Host '[frame-passtrue] frame-passtrue is now part of Cornice. Launching signed Cornice PC installer...'
    $script = Invoke-RestMethod -UseBasicParsing -Uri 'https://raw.githubusercontent.com/kekkodance/cornice/main/install-passtrue-pc.ps1'
    & ([scriptblock]::Create($script))
}
