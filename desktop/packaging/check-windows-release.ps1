param(
    [Parameter(Mandatory)] [string] $Executable,
    [Parameter(Mandatory)] [string] $Output
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$exe = (Resolve-Path $Executable).Path
# 系统 DLL 仍可动态链接，但 VC++ Redistributable 不能成为发布版前提。
$imports = dumpbin /nologo /dependents $exe
foreach ($line in $imports) {
    if ($line -match '^\s+([\w.-]+\.dll)\s*$') {
        $dll = $Matches[1]
        if ($dll -match '^(msvcp|vcruntime|concrt|vcomp)\d' -or
            ($dll -notmatch '^(api|ext)-ms-' -and -not (Test-Path "$env:SystemRoot/System32/$dll"))) {
            throw "Unexpected release dependency: $dll"
        }
    }
}

$scratch = (New-Item -ItemType Directory (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid()))).FullName
$oldPath = $env:Path
$oldPlugins = $env:QT_PLUGIN_PATH
$oldPlatformPlugins = $env:QT_QPA_PLATFORM_PLUGIN_PATH
$oldPlatform = $env:QT_QPA_PLATFORM
try {
    Copy-Item $exe "$scratch/phasechord.exe"
    $env:Path = "$env:SystemRoot/System32;$env:SystemRoot"
    $env:QT_PLUGIN_PATH = $null
    $env:QT_QPA_PLATFORM_PLUGIN_PATH = $null
    $env:QT_QPA_PLATFORM = 'windows'
    $cli = & "$scratch/phasechord.exe" --cli list
    if (-not ($cli -match '^P6\s')) { throw 'Workbench CLI did not list all bench stages.' }
    $p = Start-Process "$scratch/phasechord.exe" -WorkingDirectory $scratch `
        -ArgumentList '--gui wave --screenshot wave.png' -PassThru
    if (-not $p.WaitForExit(30000)) {
        $p.Kill()
        throw 'Workbench GUI did not finish in 30 seconds.'
    }
    if ($p.ExitCode -ne 0 -or -not (Test-Path "$scratch/wave.png")) {
        throw "Workbench GUI smoke test failed: $($p.ExitCode)"
    }
    Copy-Item $exe $Output
} finally {
    $env:Path = $oldPath
    $env:QT_PLUGIN_PATH = $oldPlugins
    $env:QT_QPA_PLATFORM_PLUGIN_PATH = $oldPlatformPlugins
    $env:QT_QPA_PLATFORM = $oldPlatform
    Remove-Item -Recurse -Force $scratch
}
