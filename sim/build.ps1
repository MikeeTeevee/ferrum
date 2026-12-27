$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
python -m ziglang cc -target wasm32-freestanding -O2 -std=c11 -DTAPE_HOST -mbulk-memory "-I$root\sim\include" "-I$root\tape" `
    "$root\sim\sim.c" "$root\tape\tape.c" "$root\tape\cassette.c" "$root\tape\tape_ui.c" "$root\tape\pads_b.c" `
    -nostdlib '-Wl,--no-entry' '-Wl,--initial-memory=12582912' '-Wl,-z,stack-size=262144' `
    -o "$root\sim\tape.wasm"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
Write-Host "built sim\tape.wasm"
