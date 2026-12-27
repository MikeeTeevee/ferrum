$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
New-Item -ItemType Directory -Force "$root\build" | Out-Null
python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -DTAPE_HOST "-I$root\tape" `
    "$root\test\host_test.c" "$root\tape\tape.c" "$root\tape\cassette.c" "$root\tape\tape_ui.c" "$root\tape\pads_b.c" `
    -o "$root\build\host_test.exe" -lm
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& "$root\build\host_test.exe" "$root\build\tape_demo.wav" "$root\build"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
foreach ($profile in 'host','device') {
    $defines = @('-DTAPE_HOST')
    if ($profile -eq 'device') { $defines += '-DTAPE_DEVICE' }
    python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter @defines "-I$root\tape" `
        "$root\test\effects_sleep.c" "$root\tape\tape.c" -o "$root\build\effects_sleep_$profile.exe"
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    & "$root\build\effects_sleep_$profile.exe"
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -DTAPE_HOST -DTAPE_DEVICE "-I$root\tape" `
    "$root\test\device_synth_cache.c" "$root\tape\tape.c" -o "$root\build\device_synth_cache.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& "$root\build\device_synth_cache.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter `
    -DTAPE_HOST -DTAPE_DEVICE -DFM1_HOST_TEST -D__wasm__ `
    "-I$root\tape" "-I$root\reference\fm1_open\sdk\include" `
    "-I$root\reference\fm1_open\app" "-I$root\reference\fm1_open\app\synth" `
    "$root\test\device_app_test.c" "$root\tape\tape.c" "$root\tape\tape_ui.c" `
    "$root\tape\cassette.c" "$root\tape\pads_b.c" -o "$root\build\device_app_test.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& "$root\build\device_app_test.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -DTAPE_HOST "-I$root\tape" `
    "$root\test\synth_wave_equivalence.c" "$root\tape\tape.c" -o "$root\build\synth_wave_host.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -DTAPE_HOST -DTAPE_DEVICE "-I$root\tape" `
    "$root\test\synth_wave_equivalence.c" "$root\tape\tape.c" -o "$root\build\synth_wave_device.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$hostWaves = & "$root\build\synth_wave_host.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$deviceWaves = & "$root\build\synth_wave_device.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if (Compare-Object $hostWaves $deviceWaves -SyncWindow 0) { throw 'Device waveform generation differs from host.' }
Write-Host 'Chunked synth waveforms match host.'
foreach ($profile in 'host','device') {
    $defines = @('-DTAPE_HOST')
    if ($profile -eq 'device') { $defines += '-DTAPE_DEVICE' }
    python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter @defines "-I$root\tape" `
        "$root\test\device_pad_window.c" "$root\tape\tape.c" -o "$root\build\pad_window_$profile.exe"
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
$hostPads = & "$root\build\pad_window_host.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$devicePads = & "$root\build\pad_window_device.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if (Compare-Object $hostPads $devicePads -SyncWindow 0) { throw 'Device source windows changed pad playback.' }
Write-Host 'Device source windows match host playback (36 pitch/rate/transport cases).'
python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -DTAPE_HOST "-I$root\tape" `
    "$root\test\synth_envelope_test.c" -o "$root\build\synth_envelope_test.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& "$root\build\synth_envelope_test.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -DTAPE_HOST "-I$root\tape" `
    "$root\test\synth_phase_equivalence.c" -o "$root\build\synth_phase_equivalence.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& "$root\build\synth_phase_equivalence.exe"
exit $LASTEXITCODE
