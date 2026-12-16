# 用模拟 OpenOCD 验证路径选择、Tcl 转义、只读范围和退出码，不连接硬件。
$ErrorActionPreference = 'Stop'
$pwsh = [System.Diagnostics.Process]::GetCurrentProcess().MainModule.FileName
$root = Join-Path ([System.IO.Path]::GetTempPath()) ('phasechord-ocd-test-' + [guid]::NewGuid().ToString('N'))
$saved = @{}
foreach ($name in @('OPENOCD', 'ELF', 'OCD_TEST_CAPTURE', 'OCD_TEST_EXIT')) {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
}

function Assert-True([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}

try {
    $tools = Join-Path $root 'tools'
    New-Item -ItemType Directory -Path $tools -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../../tools/ocd.ps1') -Destination $tools
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../../tools/openocd.cfg') -Destination $tools
    $script = Join-Path $tools 'ocd.ps1'
    foreach ($preset in @('Debug', 'Release')) {
        $build = Join-Path $root "build/$preset"
        New-Item -ItemType Directory -Path $build -Force | Out-Null
        Set-Content -LiteralPath (Join-Path $build 'phasechord.elf') -Value "test $preset"
    }
    $mock = Join-Path $root 'openocd.ps1'
    @'
[System.IO.File]::WriteAllText($env:OCD_TEST_CAPTURE, (ConvertTo-Json -InputObject @($args) -Compress))
$global:LASTEXITCODE = [int]$env:OCD_TEST_EXIT
'@ | Set-Content -LiteralPath $mock -Encoding utf8
    $env:OPENOCD = $mock
    $env:ELF = ''
    $env:OCD_TEST_CAPTURE = Join-Path $root 'arguments.json'
    $env:OCD_TEST_EXIT = '0'

    function Invoke-Test([string[]]$Arguments, [int]$Expected = 0) {
        if (Test-Path -LiteralPath $env:OCD_TEST_CAPTURE) { Remove-Item -LiteralPath $env:OCD_TEST_CAPTURE }
        $output = & $pwsh -NoProfile -File $script @Arguments 2>&1
        Assert-True ($LASTEXITCODE -eq $Expected) ("退出码应为 $Expected，实际 $LASTEXITCODE。$output")
        if (Test-Path -LiteralPath $env:OCD_TEST_CAPTURE) {
            return @(Get-Content -LiteralPath $env:OCD_TEST_CAPTURE -Raw | ConvertFrom-Json)
        }
        return @()
    }

    $arguments = Invoke-Test @('flash')
    Assert-True ($arguments[0] -eq '-f' -and $arguments[1] -eq (Join-Path $tools 'openocd.cfg')) '没有复用既有 OpenOCD 配置。'
    Assert-True ($arguments[-1] -match 'build/Release/phasechord\.elf".*verify reset exit$') '默认 ELF 不是 Release。'
    $debug = Join-Path $root 'build/Debug/phasechord.elf'
    $arguments = Invoke-Test @('flash', $debug)
    Assert-True ($arguments[-1] -match 'build/Debug/phasechord\.elf"') '显式 Debug 路径未保留。'
    $env:ELF = $debug
    $arguments = Invoke-Test @('flash')
    Assert-True ($arguments[-1] -match 'build/Debug/phasechord\.elf"') 'ELF 环境变量未保留为显式选择。'
    $arguments = Invoke-Test @('flash', (Join-Path $root 'build/Release/phasechord.elf'))
    Assert-True ($arguments[-1] -match 'build/Release/phasechord\.elf"') '显式 ELF 路径未覆盖环境变量。'
    $env:ELF = ''
    $quoted = Join-Path $root 'dollar$[candidate].elf'
    Set-Content -LiteralPath $quoted -Value 'test'
    $arguments = Invoke-Test @('flash', $quoted)
    Assert-True ($arguments[-1].Contains('\$') -and $arguments[-1].Contains('\[')) 'ELF 路径的 Tcl 替换字符未转义。'
    $env:OCD_TEST_EXIT = '7'
    Invoke-Test @('flash') 7 | Out-Null
    $env:OCD_TEST_EXIT = '0'
    $env:OPENOCD = Join-Path $root 'missing-openocd'
    Invoke-Test @('probe', '-Address', '0x20000000', '-OpenOcd', $mock) | Out-Null
    $env:OPENOCD = $mock
    $arguments = Invoke-Test @('probe', '-Address', '0x20000000', '-Words', '64')
    Assert-True ($arguments[-1] -eq 'init; echo [mdw 0x20000000 64]; shutdown') 'probe 未按只读命令连接。'
    Assert-True ($arguments[-1] -notmatch 'halt|reset|resume|clear|flash') 'probe 改变了现场。'
    $arguments = Invoke-Test @('probe', '-Address', '0x10000000')
    Assert-True ($arguments[-1] -eq 'init; echo [mdw 0x10000000 1]; shutdown') 'CCM 地址未被接受。'
    foreach ($address in @('0x20000001', '0x08000000', '0x20008000', '0x20000000;reset')) {
        $arguments = Invoke-Test @('probe', '-Address', $address) 1
        Assert-True ($arguments.Count -eq 0) "非法 probe 地址仍调用了 OpenOCD：$address"
    }
    $arguments = Invoke-Test @('probe', '-Address', '0x20007ffc', '-Words', '2') 1
    Assert-True ($arguments.Count -eq 0) 'probe 越过 SRAM 末尾仍调用了 OpenOCD。'
    foreach ($words in @('0', '1025')) {
        $arguments = Invoke-Test @('probe', '-Address', '0x20000000', '-Words', $words) 1
        Assert-True ($arguments.Count -eq 0) '非法探针字数仍调用了 OpenOCD。'
    }
    $arguments = Invoke-Test @('flash', (Join-Path $root 'missing.elf')) 1
    Assert-True ($arguments.Count -eq 0) '不存在的 ELF 仍调用了 OpenOCD。'
    Write-Host 'OpenOCD path/probe tests passed.'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name]) }
    if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
