#!/bin/bash
set -euo pipefail
umask 077
cd "$(dirname "$0")/../.."
export PATH="$PWD/build/deps/tools/bin:$PATH"
export PYTHONDONTWRITEBYTECODE=1
case "${1:-}" in
    --prepare-disc)
        work=${K2X_DISC_WORK:-"$HOME/Documents/Killzone/K2XiOS-Work"}
        disc=${K2X_DISC:-"$HOME/Documents/Killzone/BCES00081 Disc"}
        exec "${PYTHON:-python3}" Apple/Runtime/prepare_disc.py "$work" "$disc" "${JOBS:-4}"
        ;;
    --disc-only|--disc-simulator|--disc-device)
        mode=$1
        shift

        work=${K2X_DISC_WORK:-"$HOME/Documents/Killzone/K2XiOS-Work"}
        if [[ ! -f "$work/ppu/ppu_table.cpp" || ! -f "$work/spu/registry.cpp" || ! -f "$work/Guards.cpp" || ! -f "$work/Font.cpp" || ! -f "$work/savedata.cpp" ]]; then
            echo "Prepare the EU disc build with $0 --prepare-disc." >&2
            exit 2
        fi
        if [[ "$mode" != --disc-only ]]; then
            platform=sim
            sdk=iphonesimulator
            destination='generic/platform=iOS Simulator'
            signing=(CODE_SIGNING_ALLOWED=NO)
            if [[ "$mode" == --disc-device ]]; then
                platform=ios
                sdk=iphoneos
                destination='generic/platform=iOS'
                signing=(DEVELOPMENT_TEAM="${DEVELOPMENT_TEAM:?Set your local Apple development team}" -allowProvisioningUpdates)
            fi
            mkdir -p build/rsx
            (cd build/rsx && "${PYTHON:-python3}" ../../Apple/RSX/prepare.py &&
                "${PYTHON:-python3}" ../../Apple/RSX/shaders.py)
            cmake -S Apple/Translation -B "$work/$platform" -DCMAKE_SYSTEM_NAME=iOS \
                -DCMAKE_BUILD_TYPE=Release \
                -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_SYSROOT="$sdk" \
                -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
                "-DK2X_RSX_GENERATED=$PWD/build/rsx"
            cmake --build "$work/$platform" --target startup -j "${JOBS:-6}"
            cp Apple/Runtime/DiscMobile.mm Apple/Runtime/disc-mobile.yml "$work/"
            if [[ ! -e "$work/MoltenVK.xcframework" ]]; then
                ln -s "$PWD/build/deps/MoltenVK/MoltenVK/dynamic/MoltenVK.xcframework" "$work/MoltenVK.xcframework"
            fi
            xcodegen generate --spec "$work/disc-mobile.yml"
            xcodebuild -project "$work/K2XiOS.xcodeproj" -scheme K2XiOS -configuration Release \
                -destination "$destination" -derivedDataPath "$work/Signed" \
                "K2X_RSX_HEADERS=$PWD/Apple/RSX" "K2X_DISC_RUNTIME=$work/$platform/startup/libstartup.a" \
                "K2X_RSX_RUNTIME=$work/$platform/startup/rsx/libk2x_rsx.a" "${signing[@]}" ARCHS=arm64 build
            app="$work/Signed/Build/Products/Release-$sdk/K2XiOS.app"
            if [[ "$mode" == --disc-simulator ]]; then
                codesign --force --sign - "$app/Frameworks/MoltenVK.framework"
                codesign --force --sign - "$app"
            fi
            codesign --verify --deep --strict "$app"
            printf '%s\n' "$app"
            exit 0
        fi
        ;;
    *)
        echo "Usage: $0 --prepare-disc | --disc-only | --disc-simulator | --disc-device" >&2
        exit 2
        ;;
esac
cmake -S Apple/Translation -B "$work/mac"
if [[ "${1:-}" == "--scheduler-test" ]]; then
    cmake --build "$work/mac" --target scheduler_check -j "${JOBS:-4}"
    exec "$work/mac/startup/scheduler_check"
fi
Apple/Tools/run-rsx.sh --library
cmake --build "$work/mac" --target startup -j "${JOBS:-4}"
if [[ "${1:-}" == "--graphics-test" || "${1:-}" == "--graphics-window" ]]; then
    exec "$work/mac/startup/startup" "$1"
fi
"${PYTHON:-python3}" Apple/Runtime/run.py "$work" "$@"
