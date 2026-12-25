#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build/deps

pin_checkout() {
    local directory="$1" url="$2" commit="$3"
    if [[ ! -e "$directory" ]]; then
        git init -q "$directory"
        git -C "$directory" remote add origin "$url"
        git -C "$directory" fetch --depth 1 origin "$commit"
        git -C "$directory" checkout -q --detach FETCH_HEAD
    fi
    if [[ "$(git -C "$directory" rev-parse HEAD)" != "$commit" ]]; then
        echo "Expected revision $commit in $directory." >&2
        exit 1
    fi
}

pin_checkout upstream https://github.com/dodoflump/K2XPC.git 617862df61c3c2b03d498a297ff4953eca6f1e4b
pin_checkout build/deps/simde https://github.com/simd-everywhere/simde.git 587e10c1bffef68b7d8691f8d35f1dbb7bb2568c
mac_source=${K2X_MAC_SOURCE:-build/deps/K2XMac}
pin_checkout "$mac_source" https://github.com/sub0x0ne/K2XMac.git 1b690992bf2845c47cbbd1fb31847c67f9289f76
if [[ ! -d build/deps/MoltenVK/MoltenVK/dynamic/MoltenVK.xcframework ]]; then
    (
        cd build/deps
        curl -fL --retry 2 -o mvk.tar https://github.com/KhronosGroup/MoltenVK/releases/download/v1.4.2/MoltenVK-all.tar
        echo "562a15a29bc358446a56a4091c5f7e08f604184187c1d34f712148b61ef17276  mvk.tar" | shasum -a 256 -c -
        tar -xf mvk.tar
    )
fi

xcrun clang++ -std=c++20 -arch arm64 upstream/tools/ppurecomp/*.cpp -o build/ppurecomp
"${PYTHON:-python3}" Apple/Tools/headers.py
