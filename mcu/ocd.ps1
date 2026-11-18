# OpenOCD 烧录 / 擦除
# 用法：.\ocd.ps1 flash [elf 路径]  |  .\ocd.ps1 erase
# 环境变量：OPENOCD（默认 openocd）、ELF（默认为固件工程 build/Debug/phasechord.elf）
param(
    [string]$Command,
    [string]$Elf
)

$ErrorActionPreference = 'Stop'

$openocd = if ($env:OPENOCD) { $env:OPENOCD } else { 'openocd' }
$cfg = @('-f', (Join-Path $PSScriptRoot 'openocd.cfg'), '-f', 'target/stm32g4x.cfg')

switch ($Command) {
    'flash' {
        if (-not $Elf) { $Elf = $env:ELF }
        if (-not $Elf) {
            $Elf = Join-Path $PSScriptRoot 'build/Debug/phasechord.elf'
        }
        if (-not (Test-Path -LiteralPath $Elf -PathType Leaf)) {
            throw "找不到固件：$Elf"
        }
        # openocd 的 Tcl 会把反斜杠当转义符，路径统一转成正斜杠
        $Elf = $Elf -replace '\\', '/'
        & $openocd @cfg -c "program `"$Elf`" verify reset exit"
    }
    'erase' {
        & $openocd @cfg -c 'init; reset halt; flash erase_sector 0 0 last; shutdown'
    }
    default {
        Write-Host '用法：.\ocd.ps1 flash [elf 路径] | erase'
        exit 1
    }
}

exit $LASTEXITCODE
