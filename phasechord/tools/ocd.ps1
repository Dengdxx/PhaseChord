# 通过 SWD 烧录、擦除或只读诊断 STM32G431。OPENOCD 可指定可执行文件。
# .\ocd.ps1 flash [ELF 路径] 烧录、校验并复位。省略路径时先读 ELF 环境变量，
# 再用脚本上一级目录下的 build/Release/phasechord.elf。
# .\ocd.ps1 erase 擦除内部主 Flash（bank 0），包括末尾两页的持久配置。
# .\ocd.ps1 probe -Address 0x20000000 -Words 1 读取 SRAM，不 halt/reset/resume/清故障。
# probe 的地址须来自同一 ELF 的符号表；运行中的多字读数不保证原子快照。
param(
    [Parameter(Position = 0)]
    [string]$Command = 'help',
    [Parameter(Position = 1)]
    [string]$Elf,
    [string]$OpenOcd,
    [string]$Address,
    [ValidateRange(1, 1024)]
    [int]$Words = 1
)

$ErrorActionPreference = 'Stop'

$openocd = if ($OpenOcd) { $OpenOcd } elseif ($env:OPENOCD) { $env:OPENOCD } else { 'openocd' }
$cfg = @('-f', (Join-Path $PSScriptRoot 'openocd.cfg'))

switch ($Command) {
    'flash' {
        if (-not $Elf) { $Elf = $env:ELF }
        if (-not $Elf) {
            $Elf = Join-Path $PSScriptRoot '../build/Release/phasechord.elf'
        }
        if (-not (Test-Path -LiteralPath $Elf -PathType Leaf)) {
            throw "找不到固件：$Elf"
        }
        $Elf = (Resolve-Path -LiteralPath $Elf).ProviderPath
        if ($Elf -match '[\x00-\x1f]') { throw 'ELF 路径不能包含控制字符。' }
        # Tcl 双引号内仍会替换 $ 和 []。逐字转义后再交给 program，避免路径变成命令。
        if ($env:OS -eq 'Windows_NT') { $Elf = $Elf.Replace('\', '/') }
        $Elf = $Elf.Replace('\', '\\').Replace('$', '\$').Replace('[', '\[').Replace(']', '\]').Replace('"', '\"')
        & $openocd @cfg -c "program `"$Elf`" verify reset exit"
    }
    'erase' {
        & $openocd @cfg -c 'init; reset halt; flash erase_sector 0 0 last; shutdown'
    }
    'probe' {
        if ($Elf -or -not $Address -or $Address -notmatch '^(0x[0-9a-fA-F]+|[0-9]+)$') {
            throw 'probe 须用 -Address 指定 SRAM 地址，例如 0x20000000。'
        }
        $value = if ($Address.StartsWith('0x', [StringComparison]::OrdinalIgnoreCase)) {
            [Convert]::ToUInt64($Address.Substring(2), 16)
        } else { [Convert]::ToUInt64($Address, 10) }
        $end = $value + [uint64]$Words * 4
        # 只允许 SRAM/CCM，避免读取有清除副作用的外设寄存器；不改变已锁存现场。
        $inRam = $value -ge 0x20000000 -and $end -le 0x20008000
        $inCcm = $value -ge 0x10000000 -and $end -le 0x10002800
        if ($value % 4 -ne 0 -or -not ($inRam -or $inCcm)) {
            throw 'probe 范围须四字节对齐，且完整位于 STM32G431 的 SRAM 或 CCM 内。'
        }
        $hex = '0x{0:x8}' -f $value
        # OpenOCD 0.12.0 在 -c 批处理下执行 mdw 仅返回文本而不打印，须经 echo 输出。
        & $openocd @cfg -c "init; echo [mdw $hex $Words]; shutdown"
    }
    'help' {
        Write-Host '用法：.\ocd.ps1 flash [ELF 路径] | erase | probe -Address 地址 [-Words 数量]'
        Write-Host 'flash 默认使用 ELF 环境变量，否则使用 build/Release/phasechord.elf；Debug 须显式指定。'
        Write-Host 'probe 仅连接和读取 SRAM/CCM；不暂停、复位、恢复执行或清除故障。'
        exit 0
    }
    default {
        Write-Host '用法：.\ocd.ps1 flash [ELF 路径] | erase | probe -Address 地址 [-Words 数量]'
        exit 1
    }
}

exit $LASTEXITCODE
