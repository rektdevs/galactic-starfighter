#!/usr/bin/env bash
# Compiles game.cpp to WebAssembly and bakes it into a single index.html.
# Needs clang with the wasm32 target and wasm-ld (e.g. `apt install clang lld`).
set -euo pipefail
cd "$(dirname "$0")"

clang++ --target=wasm32 -O2 -nostdlib -fno-builtin -fno-exceptions -fno-rtti -mnontrapping-fptoint -Wall \
        -Wl,--no-entry -Wl,--strip-all -o game.wasm game.cpp

python3 - <<'EOF'
import base64
wasm = open('game.wasm', 'rb').read()
html = open('shell.html').read()
html = html.replace('__WASM_B64__', base64.b64encode(wasm).decode())
html = html.replace('__WASM_SIZE__', f'{round(len(wasm) / 1024)} KB')
open('index.html', 'w').write(html)
print(f'game.wasm: {len(wasm)} bytes -> index.html')
EOF
