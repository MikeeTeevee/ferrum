$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
New-Item -ItemType Directory -Force "$root\build" | Out-Null
python -m ziglang cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -DTAPE_HOST "-I$root\tape" `
    "$root\test\host_test.c" "$root\tape\tape.c" "$root\tape\cassette.c" "$root\tape\tape_ui.c" `
    -o "$root\build\host_test.exe" -lm
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& "$root\build\host_test.exe" "$root\build\tape_demo.wav" "$root\build"
exit $LASTEXITCODE
