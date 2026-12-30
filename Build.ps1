param(
    [string]$ToolchainBin = $env:ARM_GCC_BIN,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'build')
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
$elf = Join-Path $OutputDirectory 'Zota-BI.elf'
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
    '-T',
    (Join-Path $PSScriptRoot 'Linker\stm32f103retx_flash.ld'),
    '-Wl,--gc-sections',
    "-Wl,-Map=$(Join-Path $OutputDirectory 'Zota-BI.map')",
    '-nostdlib',
    (Join-Path $PSScriptRoot 'Src\main.c'),
    (Join-Path $PSScriptRoot 'Src\uart_protocol.c'),
    (Join-Path $PSScriptRoot 'Src\lcd_ks0108.c'),
    (Join-Path $PSScriptRoot 'Src\display.c'),
    (Join-Path $PSScriptRoot 'Startup\startup_stm32f103retx.s'),
    '-Wl,--start-group',
    '-lgcc',
    '-Wl,--end-group',
    '-o',
    $elf
)

& $gcc @commonArgs
if ($LASTEXITCODE -ne 0) {
    throw "GNU Arm compiler/linker failed with exit code $LASTEXITCODE."
}

& $objcopy -O binary $elf (Join-Path $OutputDirectory 'Zota-BI.bin')
if ($LASTEXITCODE -ne 0) {
    throw "GNU Arm objcopy (BIN) failed with exit code $LASTEXITCODE."
}

& $objcopy -O ihex $elf (Join-Path $OutputDirectory 'Zota-BI.hex')
if ($LASTEXITCODE -ne 0) {
    throw "GNU Arm objcopy (HEX) failed with exit code $LASTEXITCODE."
}

& $size $elf
if ($LASTEXITCODE -ne 0) {
    throw "GNU Arm size failed with exit code $LASTEXITCODE."
}
