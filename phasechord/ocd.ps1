# 通过 SWD 烧录或擦除 STM32G431。OPENOCD 可指定可执行文件，默认从 PATH 查找 openocd。
# .\ocd.ps1 flash [ELF 路径] 烧录、校验并复位。省略路径时先读 ELF 环境变量，
# 再用脚本目录下的 build/Debug/phasechord.elf。
# .\ocd.ps1 erase 擦除内部主 Flash（bank 0），包括末尾两页的持久配置。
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
        # OpenOCD 的 Tcl 会把 Windows 路径中的反斜杠当作转义符。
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
