<#
.SYNOPSIS
  R3 scan: which dwmapi.dll functions do Steam's PEs import?

.DESCRIPTION
  Runs `dumpbin /imports` (static and delay-load) on every .exe/.dll in the Steam
  root (not recursive) and, with -ProcessId, on every module loaded in a running
  steam.exe (System32 DLLs included: once a module named dwmapi.dll is loaded,
  every later importer binds to it, so they count too). Prints each importer's
  dwmapi functions and checks the union against the 9 exports upstream's
  205d983 proxy keeps (P3).

  Read-only. Imports resolved at runtime with GetProcAddress are invisible to it.

  Exit code: 0 = union is a subset of the 9 (or nothing imports dwmapi),
             1 = something outside the 9 is imported, 2 = setup error.

.EXAMPLE
  .\tools\r3-dwmapi-imports.ps1 -SteamDir D:\steam
  .\tools\r3-dwmapi-imports.ps1 -SteamDir D:\steam -ProcessId (Get-Process steam).Id
#>
[CmdletBinding()]
param(
    [string]$SteamDir = 'D:\steam',
    [int]$ProcessId = 0,
    [string]$Dumpbin = ''
)

$ErrorActionPreference = 'Stop'

$Upstream9 = @(
    'DwmSetWindowAttribute', 'DwmGetWindowAttribute', 'DwmExtendFrameIntoClientArea',
    'DwmEnableBlurBehindWindow', 'DwmIsCompositionEnabled', 'DwmFlush',
    'DwmGetColorizationColor', 'DwmDefWindowProc', 'DwmEnableComposition'
)

function Find-Dumpbin {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    $vs = & $vswhere -latest -products * -property installationPath
    if (-not $vs) { return $null }
    Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name -Descending |
        ForEach-Object { Join-Path $_.FullName 'bin\Hostx64\x64\dumpbin.exe' } |
        Where-Object { Test-Path $_ } | Select-Object -First 1
}

# dumpbin prints, per imported DLL: a 4-space-indented name line, metadata
# lines, a blank line, then one function per line ("hint Name", delay-load
# "address hint Name", or "Ordinal N"), then a blank line.
function Get-DwmapiImports([string]$PePath) {
    $lines = & $script:Dumpbin /nologo /imports $PePath 2>$null
    $funcs = [System.Collections.Generic.List[string]]::new()
    $inDwm = $false; $inBody = $false
    foreach ($line in $lines) {
        if ($line -match '^\s{4}(\S+\.dll)\s*$') {
            $inDwm = $Matches[1] -ieq 'dwmapi.dll'; $inBody = $false
            continue
        }
        if (-not $inDwm) { continue }
        if ($line -match '^\s*$') {
            if ($inBody) { $inDwm = $false } else { $inBody = $true }
            continue
        }
        if (-not $inBody) { continue }
        if ($line -match '^\s+Ordinal\s+(\d+)\s*$') { $funcs.Add("#$($Matches[1])"); continue }
        if ($line -match '^\s+(?:[0-9A-Fa-f]+\s+){1,2}([A-Za-z_][\w@?]*)\s*$') { $funcs.Add($Matches[1]) }
    }
    return , $funcs
}

if (-not $Dumpbin) { $Dumpbin = Find-Dumpbin }
if (-not $Dumpbin -or -not (Test-Path $Dumpbin)) { Write-Error 'dumpbin.exe not found (install MSVC build tools or pass -Dumpbin)'; exit 2 }
if (-not (Test-Path $SteamDir)) { Write-Error "Steam dir not found: $SteamDir"; exit 2 }
$script:Dumpbin = $Dumpbin

$targets = @(Get-ChildItem $SteamDir -File | Where-Object { $_.Extension -in '.exe', '.dll' } |
    ForEach-Object { $_.FullName })
if ($ProcessId) {
    $proc = Get-Process -Id $ProcessId
    # A 32-bit PowerShell sees only part of a 64-bit process's modules.
    if (-not [Environment]::Is64BitProcess -and [Environment]::Is64BitOperatingSystem) {
        Write-Warning 'Run this from 64-bit PowerShell: a 32-bit host lists only some modules of a 64-bit steam.exe'
    }
    $targets += $proc.Modules | ForEach-Object { $_.FileName }
}
$targets = $targets | Sort-Object -Unique

Write-Host "R3 dwmapi import scan: $($targets.Count) PE(s), Steam dir $SteamDir$(if ($ProcessId) { ", pid $ProcessId" })"
$beta = Join-Path $SteamDir 'package\beta'
Write-Host ("Steam client channel: " + $(if (Test-Path $beta) { "beta ($((Get-Content $beta -Raw).Trim()))" } else { 'stable (no package\beta)' }))

$union = [System.Collections.Generic.SortedSet[string]]::new()
foreach ($pe in $targets) {
    $f = Get-DwmapiImports $pe
    if ($f.Count -eq 0) { continue }
    Write-Host "  $pe"
    foreach ($name in $f) { Write-Host "    $name"; [void]$union.Add($name) }
}

if ($union.Count -eq 0) {
    Write-Host 'RESULT: no scanned PE imports dwmapi.dll'
    exit 0
}
$missing = @($union | Where-Object { $_ -notin $Upstream9 })
if ($missing.Count -eq 0) {
    Write-Host "RESULT: SUBSET - all $($union.Count) imported function(s) are among the upstream 9"
    exit 0
}
Write-Host "RESULT: MISSING - imported but not in the upstream 9: $($missing -join ', ')"
exit 1
