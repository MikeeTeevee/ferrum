#requires -Version 5.1
<#
Builds Ferrum as FM-1 firmware. Forks the reference app into build\device,
adds the tape sources, routes the audio block and control task to Ferrum and
runs the reference Build.ps1 (SRAM/BLE/USB/flash checks included).
  powershell -ExecutionPolicy Bypass -File device\build.ps1 -Toolchain C:\JL\pi32
  add -Package -SourceUrl https://... (public source archive of this exact build) for a .fwsc
#>
param([string]$Toolchain = $env:FM1_PI32_TOOLCHAIN, [int]$Diag = 0, [switch]$Package, [string]$SourceUrl = $env:FM1_SOURCE_URL)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$ref = Join-Path $repo 'reference\fm1_open'
$work = Join-Path $repo 'build\device\fm1_open'
if (!(Test-Path -LiteralPath (Join-Path $ref 'sdk\Build.ps1'))) { throw 'reference\fm1_open is missing.' }
if (!$Toolchain) { throw 'Pass -Toolchain (the pi32 directory) or set FM1_PI32_TOOLCHAIN.' }

if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
New-Item -ItemType Directory -Path $work -Force | Out-Null
robocopy $ref $work /E /XD build /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw 'Copying the reference tree failed.' }

foreach ($f in 'tape.c','tape.h','tape_ui.c','tape_ui.h','tape_app.c','cassette.c','cassette.h','pads_b.c','pads_b.h','ferrum_wordmark.h') {
    Copy-Item (Join-Path $repo "tape\$f") (Join-Path $work "app\$f")
}
function Patch($path, $pattern, $replacement) {
    $text = [IO.File]::ReadAllText($path)
    $new = [regex]::Replace($text, $pattern, $replacement)
    if ($new -ceq $text) { throw "Patch did not apply: $path" }
    [IO.File]::WriteAllText($path, $new)
}
if ($Diag) { Patch (Join-Path $work 'app\tape.h') '^' "#define FERRUM_DIAG $Diag`r`n" }
# Reduced-RAM profile for the stock FM-1.
Patch (Join-Path $work 'app\tape.h') '^' "#define TAPE_DEVICE 1`r`n"
# Audio block: Ferrum replaces the instrument engine.
$audio = Join-Path $work 'app\board\audio.c'
Patch $audio 'fm1_engine_render\(rendered, FM1_BLOCK_FRAMES\)' 'tape_app_render(rendered)'
Patch $audio '(FM1_AUDIO_CODE __attribute__\(\(interrupt)' "int tape_app_render(int32_t *out);`r`nextern volatile uint32_t ferrum_rtmax, ferrum_btk;`r`n`$1"
Patch $audio 'if \(tape_app_render\(rendered\) != 0\) \{' "uint32_t rt0 = FM1_AUDIO_TIMER_COUNT;`r`n    int rr = tape_app_render(rendered);`r`n    uint32_t rt = elapsed(rt0, FM1_AUDIO_TIMER_COUNT);`r`n    if (rt > ferrum_rtmax) ferrum_rtmax = rt;`r`n    ferrum_btk = block_ticks;`r`n    if (rr != 0) {"
# Control task: Ferrum replaces the groove screen.
$screen = Join-Path $work 'app\screen.c'
Patch $screen '(void groove_screen_init\(void\)\s*\{)' "void tape_app_init(void);`r`nvoid tape_app_step(void);`r`n`$1`r`n    tape_app_init();`r`n    return;"
Patch $screen '(void groove_screen_control\(void\)\s*\{)' "`$1`r`n    tape_app_step();`r`n    return;"

$mode = @(if ($Package) { '-Package'; '-SourceUrl'; $SourceUrl } else { '-FirmwareOnly' })
& powershell -ExecutionPolicy Bypass -File (Join-Path $work 'sdk\Build.ps1') @mode -Toolchain $Toolchain
if ($LASTEXITCODE) { throw 'Firmware build failed.' }
$report = Get-Content -LiteralPath (Join-Path $work 'build\dx7\firmware-report.json') -Raw | ConvertFrom-Json
if ($report.runtime_heap_bytes -lt 98304) {
    Remove-Item -LiteralPath (Join-Path $work 'build\dx7\generated\FM1_OFFICIAL_OPEN.fwsc') -Force
    throw "Ferrum needs at least 96 KiB runtime heap for device startup; this build leaves $($report.runtime_heap_bytes) bytes. Do not flash it."
}
Write-Host "Ferrum runtime heap: $($report.runtime_heap_bytes) bytes (96 KiB minimum)"
Write-Host "Ferrum firmware: $(Join-Path $work 'build\dx7\sdk.elf')"
