<#
.SYNOPSIS
    Diagnostic build: medium-density (20K SRAM) variant of the firmware.

.DESCRIPTION
    Normally the board is flashed with build\Zota-BI.hex produced by Build.ps1.
    On cheap "RET6" boards the chip is sometimes a medium-density part or a
    clone (F103RB/RC marking) with only 20K of RAM. The initial stack pointer
    0x20010000 then lies outside the physical RAM, the first push in
    Reset_Handler triggers a HardFault, and Default_Handler is a `b .` loop -
    total silence. This build links the real firmware (main.c + drivers) with
    RAM = 20K, so the initial stack pointer is 0x20005000.

      main20k      - the real firmware (main.c + drivers) with RAM = 20K.

    Output goes to build-diag\ so that build\Zota-BI.hex stays untouched.
#>
param(
    [string]$ToolchainBin = $env:ARM_GCC_BIN,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'build-diag')
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($ToolchainBin)) {
    $gccCommand = Get-Command arm-none-eabi-gcc.exe -ErrorAction SilentlyContinue
    if ($null -ne $gccCommand) {
        $ToolchainBin = Split-Path -Parent $gccCommand.Source
    }
}

if ([string]::IsNullOrWhiteSpace($ToolchainBin)) {
    $pluginRoot = 'C:\ST\STM32CubeIDE_2.0.0\STM32CubeIDE\plugins'
    if (Test-Path -LiteralPath $pluginRoot) {
        $toolchainPlugin = Get-ChildItem -LiteralPath $pluginRoot -Directory |
            Where-Object { $_.Name -like 'com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.*' } |
            Select-Object -First 1
        if ($null -ne $toolchainPlugin) {
            $ToolchainBin = Join-Path $toolchainPlugin.FullName 'tools\bin'
        }
    }
}

if ([string]::IsNullOrWhiteSpace($ToolchainBin)) {
    throw 'Set ARM_GCC_BIN or pass -ToolchainBin for the GNU Arm Embedded toolchain.'
}

$gcc = Join-Path $ToolchainBin 'arm-none-eabi-gcc.exe'
$objcopy = Join-Path $ToolchainBin 'arm-none-eabi-objcopy.exe'
$size = Join-Path $ToolchainBin 'arm-none-eabi-size.exe'
foreach ($tool in @($gcc, $objcopy, $size)) {
    if (-not (Test-Path -LiteralPath $tool)) {
        throw "Required GNU Arm tool not found: $tool"
    }
}

New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null

$commonArgs = @(
    '-mcpu=cortex-m3',
    '-mthumb',
    '-std=c11',
    '-Os',
    '-ffreestanding',
    '-ffunction-sections',
    '-fdata-sections',
    '-fno-common',
    '-Wall',
    '-Wextra',
    '-Werror',
    "-I$(Join-Path $PSScriptRoot 'Src')",
    '-Wl,--gc-sections',
    '-nostdlib'
)

$startup = Join-Path $PSScriptRoot 'Startup\startup_stm32f103retx.s'
$ram20k = Join-Path $PSScriptRoot 'Linker\stm32f103_flash_ram20k.ld'
$mainSources = @(
    (Join-Path $PSScriptRoot 'Src\main.c'),
    (Join-Path $PSScriptRoot 'Src\uart_protocol.c'),
    (Join-Path $PSScriptRoot 'Src\lcd_ks0108.c'),
    (Join-Path $PSScriptRoot 'Src\display.c')
)

$targets = @(
    [pscustomobject]@{
        Name    = 'main20k'
        Sources = ($mainSources + $startup)
        Linker  = $ram20k
    }
)

foreach ($target in $targets) {
    $elf = Join-Path $OutputDirectory ("Zota-BI-{0}.elf" -f $target.Name)
    Write-Host ("Building {0} -> {1}" -f $target.Name, $elf)

    & $gcc @commonArgs '-T' $target.Linker `
        "-Wl,-Map=$($elf -replace '\.elf$', '.map')" `
        @($target.Sources) `
        '-Wl,--start-group' '-lgcc' '-Wl,--end-group' `
        '-o' $elf
    if ($LASTEXITCODE -ne 0) {
        throw "Build of '$($target.Name)' failed with exit code $LASTEXITCODE."
    }

    & $objcopy -O ihex $elf ($elf -replace '\.elf$', '.hex')
    if ($LASTEXITCODE -ne 0) {
        throw "objcopy (HEX) for '$($target.Name)' failed with exit code $LASTEXITCODE."
    }

    & $size $elf
    if ($LASTEXITCODE -ne 0) {
        throw "size for '$($target.Name)' failed with exit code $LASTEXITCODE."
    }
}

Write-Host ''
Write-Host "Artifacts in: $OutputDirectory"
