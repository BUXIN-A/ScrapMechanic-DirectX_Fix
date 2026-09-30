# Compare named exports of the proxy d3d11.dll against System32 d3d11.dll.
# Usage: powershell -ExecutionPolicy Bypass -File scripts\verify_exports.ps1
param(
    [string]$DumpBin = "",
    [string]$Proxy = "bin\d3d11.dll",
    [string]$System = "$env:WINDIR\System32\d3d11.dll"
)

# Locate dumpbin.exe automatically: PATH first, then newest VS install via vswhere.
# NOTE: keep this file ASCII-only; Windows PowerShell 5.1 decodes BOM-less .ps1 as ANSI.
function Find-DumpBin {
    $cmd = Get-Command dumpbin.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $root = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationPath 2>$null
        if ($root) {
            $hit = Get-ChildItem (Join-Path $root "VC\Tools\MSVC") -Filter dumpbin.exe -Recurse `
                       -ErrorAction SilentlyContinue |
                   Where-Object { $_.FullName -match '\\Hostx64\\x64\\' } |
                   Sort-Object FullName -Descending | Select-Object -First 1
            if ($hit) { return $hit.FullName }
        }
    }
    return $null
}

if (-not $DumpBin) { $DumpBin = Find-DumpBin }
if (-not (Test-Path $Proxy)) { Write-Host "MISS: proxy not found: $Proxy"; exit 1 }
if (-not $DumpBin -or -not (Test-Path $DumpBin)) {
    Write-Host "MISS: dumpbin not found; pass -DumpBin <path> or run from a VS developer prompt"
    exit 1
}

function Get-Exports([string]$path) {
    & $DumpBin /exports $path |
        Select-String -Pattern '^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)' |
        ForEach-Object { $_.Matches[0].Groups[1].Value } |
        Sort-Object -Unique
}

$sys = Get-Exports $System
$pro = Get-Exports $Proxy
$missing = $sys | Where-Object { $_ -notin $pro }

Write-Host ("system d3d11.dll named exports: {0}" -f $sys.Count)
Write-Host ("proxy d3d11.dll named exports:  {0}" -f $pro.Count)
if ($missing) {
    Write-Host ("MISSING in proxy: {0}" -f ($missing -join ', '))
    exit 1
}
Write-Host "PASS: proxy covers all system d3d11.dll named exports"
exit 0
