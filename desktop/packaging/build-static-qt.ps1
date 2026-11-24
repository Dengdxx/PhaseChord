param(
    [Parameter(Mandatory)] [string] $Directory
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64') {
    throw 'Run this script from an x64 Visual Studio developer shell.'
}

$root = (New-Item -ItemType Directory -Force $Directory).FullName
$src = Join-Path $root 'src'
$build = Join-Path $root 'build'
$install = Join-Path $root 'install'

# v6.12.0 的 qt5 仓库及该版本引用的三个模块。
$revisions = [ordered]@{
    qt5 = 'ef25002ed292b132d1ed3246bfcee1d24a9cd966'
    qtbase = '025bdad181de241e81bf853c8a2d7bf3d19261a9'
    qtserialport = 'beb4c887f3b886447cf86592fa65b8b9c1d6e312'
    qtserialbus = '7e730085399effee86f0fdfa9e6cc650b5a09921'
}
foreach ($module in $revisions.Keys) {
    $checkout = if ($module -eq 'qt5') { $src } else { Join-Path $src $module }
    $null = New-Item -ItemType Directory -Force $checkout
    if (-not (Test-Path "$checkout/.git")) {
        git -C $checkout init --quiet
    }
    $PSNativeCommandUseErrorActionPreference = $false
    $head = git -C $checkout rev-parse --verify --quiet HEAD
    $PSNativeCommandUseErrorActionPreference = $true
    if ($head -ne $revisions[$module]) {
        git -C $checkout fetch --depth=1 "https://github.com/qt/$module.git" $revisions[$module]
        git -C $checkout checkout --quiet --detach FETCH_HEAD
    }
}

New-Item -ItemType Directory -Force $build | Out-Null
Push-Location $build
try {
    & "$src/configure.bat" -prefix $install -release -static -static-runtime `
        -opensource -confirm-license -nomake examples -nomake tests -no-openssl `
        -submodules qtbase,qtserialport,qtserialbus
    cmake --build . --parallel 4
    cmake --install .
} finally {
    Pop-Location
}
