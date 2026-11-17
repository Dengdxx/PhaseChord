# OpenOCD 烧录 / 擦除
# 用法：.\ocd.ps1 flash [elf 路径]  |  .\ocd.ps1 erase
# 环境变量：OPENOCD（默认 openocd）、ELF（默认 build/Debug 下的 .elf）
param(
    [string]$Command,
    [string]$Elf
)

$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$openocd = if ($env:OPENOCD) { $env:OPENOCD } else { 'openocd' }
$cfg = @('-f', 'openocd.cfg', '-f', 'target/stm32g4x.cfg')

switch ($Command) {
    'flash' {
        if (-not $Elf) { $Elf = $env:ELF }
        if (-not $Elf) {
            $Elf = Get-ChildItem 'build/Debug/*.elf' -ErrorAction SilentlyContinue |
                Select-Object -First 1 -ExpandProperty FullName
        }
        if (-not $Elf -or -not (Test-Path $Elf)) {
            $hint = if ($Elf) { $Elf } else { 'build/Debug 下没有 .elf' }
            throw "找不到固件：$hint"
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
