# Compare named exports of the proxy d3d11.dll against System32 d3d11.dll.
# Usage: powershell -ExecutionPolicy Bypass -File scripts\verify_exports.ps1
param(
    [string]$DumpBin = "E:\CodeEditor\VisualStudio\Community\VC\Tools\MSVC\14.38.33130\bin\Hostx64\x64\dumpbin.exe",
    [string]$Proxy = "bin\d3d11.dll",
    [string]$System = "$env:WINDIR\System32\d3d11.dll"
)

if (-not (Test-Path $Proxy)) { Write-Host "MISS: proxy not found: $Proxy"; exit 1 }
if (-not (Test-Path $DumpBin)) { Write-Host "MISS: dumpbin not found: $DumpBin"; exit 1 }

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
