<#
.SYNOPSIS
    Builds DiskTree's Claude Desktop extension (.mcpb).

.DESCRIPTION
    Bundles the engine (a single self-contained exe) with the manifest in
    packaging\mcpb, fills in the version and the engine's current tool list,
    validates it and packs it with Anthropic's mcpb tool. The engine runs
    only `disktree mcp`, which is read-only.

    Install the result by double-clicking it, or in Claude Desktop under
    Settings > Extensions.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\build-mcpb.ps1
#>
param([switch]$SkipBuild)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$version = (Get-Content (Join-Path $root 'app\package.json') -Raw | ConvertFrom-Json).version
$engine = Join-Path $root 'build\release\disktree.exe'

if (-not $SkipBuild -or -not (Test-Path $engine)) {
    & powershell -ExecutionPolicy Bypass -File (Join-Path $root 'scripts\build.ps1')
    if ($LASTEXITCODE) { throw 'Engine build failed' }
}

$out = Join-Path $root 'build\mcpb'
$dir = Join-Path $out 'disktree'
Remove-Item -Recurse -Force $dir -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force (Join-Path $dir 'server') | Out-Null
Copy-Item $engine (Join-Path $dir 'server\disktree-engine.exe')
Copy-Item (Join-Path $root 'app\src-tauri\icons\icon.png') (Join-Path $dir 'icon.png')

# Ask the engine for its tools, so the manifest always matches it
$db = Join-Path $out 'tools-list.db'
$requests = @(
    '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"build-mcpb","version":"1"}}}',
    '{"jsonrpc":"2.0","id":2,"method":"tools/list"}'
) -join "`n"
$lines = $requests | & $engine mcp --db $db
Remove-Item "$db*" -Force -ErrorAction SilentlyContinue
$list = $lines | ForEach-Object { $_ | ConvertFrom-Json } | Where-Object { $_.id -eq 2 } | Select-Object -First 1
if (-not $list) { throw 'The engine did not list its tools' }
$tools = @($list.result.tools | ForEach-Object { [ordered]@{ name = $_.name; description = $_.description } })

$manifest = Get-Content (Join-Path $root 'packaging\mcpb\manifest.json') -Raw | ConvertFrom-Json
$manifest.version = $version
$manifest.tools = $tools
$json = $manifest | ConvertTo-Json -Depth 10
[IO.File]::WriteAllText((Join-Path $dir 'manifest.json'), $json, (New-Object Text.UTF8Encoding $false))

Push-Location $dir
try {
    npx --yes @anthropic-ai/mcpb validate manifest.json
    if ($LASTEXITCODE) { throw 'The manifest is not valid' }
    $file = Join-Path $out "DiskTree-$version.mcpb"
    npx --yes @anthropic-ai/mcpb pack . $file
    if ($LASTEXITCODE) { throw 'Packing failed' }
} finally {
    Pop-Location
}
Write-Host "Claude Desktop extension: $file ($($tools.Count) tools)"
