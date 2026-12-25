#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
export PATH="$PWD/build/deps/tools/bin:$PATH"
mkdir -p build/rsx
cd build/rsx
"${PYTHON:-python3}" ../../Apple/RSX/prepare.py
"${PYTHON:-python3}" ../../Apple/RSX/shaders.py
cmake -S ../../Apple/RSX -B .
if [[ "${1:-}" == "--library" ]]; then
    cmake --build . --target k2x_rsx -j "${JOBS:-6}"
    exit 0
fi
cmake --build . -j "${JOBS:-6}"
ctest --output-on-failure --timeout 60
