<#
.SYNOPSIS
    Builds the Microsoft Store package (MSIX) of DiskTree.

.DESCRIPTION
    Builds the app with the in-app update check switched off (the Store
    delivers updates), lays out the package with the engine next to the
    app, and packs it with MakeAppx from the Windows SDK.

    The package is left unsigned: Partner Center signs MSIX packages that
    are submitted to the Store. To install it on this PC for a test, sign it
    with a test certificate whose subject matches -Publisher (SignTool).

    Get -IdentityName, -Publisher and -PublisherDisplayName from Partner
    Center after reserving the name: Product management > Product identity.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\build-msix.ps1 `
        -IdentityName 12345YourName.DiskTree -Publisher "CN=ABCDEF12-3456-..." -PublisherDisplayName "Your Name"
#>
param(
    [Parameter(Mandatory)] [string]$IdentityName,
    [Parameter(Mandatory)] [string]$Publisher,
    [Parameter(Mandatory)] [string]$PublisherDisplayName,
    [switch]$SkipBuild
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$app = Join-Path $root 'app'

# Version: the Store needs four parts, the last one 0
$version = (Get-Content (Join-Path $app 'package.json') -Raw | ConvertFrom-Json).version
$msixVersion = "$version.0"

if (-not $SkipBuild) {
    Write-Host "Building the engine and the app (Store flavour)..."
    & powershell -ExecutionPolicy Bypass -File (Join-Path $root 'scripts\build.ps1')
    if ($LASTEXITCODE) { throw 'Engine build failed' }
    Push-Location $app
    try {
        $env:VITE_DISKTREE_STORE = '1'
        npm run sidecar
        if ($LASTEXITCODE) { throw 'Copying the engine failed' }
        npx tauri build --no-bundle
        if ($LASTEXITCODE) { throw 'App build failed' }
    } finally {
        Remove-Item Env:VITE_DISKTREE_STORE -ErrorAction SilentlyContinue
        Pop-Location
    }
}

$release = Join-Path $app 'src-tauri\target\release'
$layout = Join-Path $root 'build\msix\layout'
Remove-Item -Recurse -Force $layout -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force (Join-Path $layout 'Assets') | Out-Null

Copy-Item (Join-Path $release 'disktree-app.exe') $layout
$engine = Get-ChildItem (Join-Path $app 'src-tauri\binaries') -Filter 'disktree-engine*.exe' | Select-Object -First 1
if (-not $engine) { throw 'Engine not found in app\src-tauri\binaries (run npm run sidecar)' }
Copy-Item $engine.FullName (Join-Path $layout 'disktree-engine.exe')

$icons = Join-Path $app 'src-tauri\icons'
foreach ($n in 'StoreLogo', 'Square44x44Logo', 'Square71x71Logo', 'Square150x150Logo') {
    Copy-Item (Join-Path $icons "$n.png") (Join-Path $layout "Assets\$n.png")
}

$manifest = Get-Content (Join-Path $root 'packaging\msix\AppxManifest.xml') -Raw
$manifest = $manifest.Replace('{{IDENTITY_NAME}}', $IdentityName).Replace('{{PUBLISHER}}', [Security.SecurityElement]::Escape($Publisher))
$manifest = $manifest.Replace('{{PUBLISHER_DISPLAY_NAME}}', [Security.SecurityElement]::Escape($PublisherDisplayName)).Replace('{{VERSION}}', $msixVersion)
Set-Content -Path (Join-Path $layout 'AppxManifest.xml') -Value $manifest -Encoding UTF8

$makeappx = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\makeappx.exe" -ErrorAction SilentlyContinue |
    Sort-Object FullName -Descending | Select-Object -First 1
if (-not $makeappx) { throw 'MakeAppx not found. Install the Windows SDK.' }

$out = Join-Path $root "build\msix\DiskTree-$version-x64.msix"
& $makeappx.FullName pack /o /d $layout /p $out
if ($LASTEXITCODE) { throw 'MakeAppx failed' }
Write-Host "Store package: $out"
