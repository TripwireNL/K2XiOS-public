# K2XiOS

K2XiOS is an Apple Silicon runtime project for running the locally supplied EU Killzone 2 disc build on iPhone and iPad. This is a private development checkout. The Corinth River opening has been played with the GameSir G8 on iPhone 16 Pro Max and with touch controls on the ARM64 iOS simulator. A full mission playthrough, iPad testing, and release packaging are pending.

## Play the opening mission

After the title screen, tap **Start**, open **Campaign**, and choose **Continue** or **New Campaign**. The first mission opens with a scripted sequence aboard the ship before it gives you control. Drag the left stick to move and the right stick to look. **Select** and **Back** correspond to Cross and Circle on the PS3 pad. **Start** opens the pause menu.

Connect a standard iOS game controller to use the original PS3 button layout. On the GameSir G8 and Xbox-style pads, **A / B / X / Y** map to **Cross / Circle / Square / Triangle**. **Menu** maps to Start and **View** maps to Select when exposed by iOS. The first gamepad input hides the touch controls. Tap the game view or disconnect the pad to bring them back.

The iOS build currently uses a workaround that disables the disc's depth-based color grading pass. Metal devices without native depth-bounds testing also skip depth-bounds culling. Frame rate varies by scene and is below the original target in the opening level. Keep the app in the foreground during play.

The iOS build renders the 3D scene at 960×540 by default. In the Corinth River opening on iPhone 16 Pro Max, the optimized 540p build averaged about 14 fps across 180 comparable frames, up from about 9 fps on the previous 720p build. Set `K2X_RENDER_HEIGHT=720` in the Xcode scheme environment to render at 1280×720.

## Build from source

Use an Apple Silicon Mac with Xcode, Python 3, CMake 3.25+, XcodeGen, and `glslangValidator`. The app targets iOS and iPadOS 17 or later. The build downloads pinned source/tool dependencies and MoltenVK.

Use your own standalone EU disc files for **BCES00081, version 01.01**. Set `K2X_DISC` to the directory containing `PS3_GAME`. That directory must include `PS3_GAME/USRDIR/EBOOT.elf` and `PS3_GAME/USRDIR/data_ps3.psarc`. Set `K2X_DISC_WORK` to a private build directory outside the checkout.

```sh
export K2X_DISC="/absolute/path/to/your/disc"
export K2X_DISC_WORK="/absolute/path/outside/this/repo/K2XiOS-Work"
bash Apple/Tools/bootstrap.sh
Apple/Tools/run-runtime.sh --prepare-disc
```

### Run on an iPhone or iPad

Sign in to your Apple development team in Xcode, connect the device, and enable Developer Mode if prompted. Set `DEVELOPMENT_TEAM` to your team ID and `K2X_DEVICE` to the device identifier shown by `xcrun devicectl list devices`. If Xcode cannot register the default bundle identifier for your team, choose a unique `PRODUCT_BUNDLE_IDENTIFIER` in [disc-mobile.yml](Apple/Runtime/disc-mobile.yml) and use that value in `K2X_BUNDLE_ID` below.

```sh
export DEVELOPMENT_TEAM="YOUR_TEAM_ID"
export K2X_DEVICE="YOUR_DEVICE_IDENTIFIER"
K2X_BUNDLE_ID=local.k2xapple.disc

Apple/Tools/run-runtime.sh --disc-device
xcrun devicectl device install app --device "$K2X_DEVICE" \
  "$K2X_DISC_WORK/Signed/Build/Products/Release-iphoneos/K2XiOS.app"
xcrun devicectl device copy to --device "$K2X_DEVICE" \
  --domain-type appDataContainer --domain-identifier "$K2X_BUNDLE_ID" \
  --source "$K2X_DISC/PS3_GAME" --destination Documents/Disc/PS3_GAME \
  --timeout 3600
xcrun devicectl device process launch --device "$K2X_DEVICE" "$K2X_BUNDLE_ID"
```

### Run in Simulator

Boot an iOS simulator in Xcode and set `K2X_SIMULATOR` to its identifier from `xcrun simctl list devices booted`. Use the same `K2X_BUNDLE_ID` as the build.

```sh
K2X_SIMULATOR="YOUR_SIMULATOR_IDENTIFIER"
K2X_BUNDLE_ID=local.k2xapple.disc

Apple/Tools/run-runtime.sh --disc-simulator
xcrun simctl install "$K2X_SIMULATOR" \
  "$K2X_DISC_WORK/Signed/Build/Products/Release-iphonesimulator/K2XiOS.app"
K2X_DATA=$(xcrun simctl get_app_container "$K2X_SIMULATOR" "$K2X_BUNDLE_ID" data)
mkdir -p "$K2X_DATA/Documents/Disc"
ditto "$K2X_DISC/PS3_GAME" "$K2X_DATA/Documents/Disc/PS3_GAME"
xcrun simctl launch "$K2X_SIMULATOR" "$K2X_BUNDLE_ID"
```

Saves live under `Documents/DiscProfile`. If the app stops on startup, check `Documents/startup.log` in its data container.

### Run the optional local checks

```sh
Apple/Tools/run-runtime.sh --disc-only --self-test
Apple/Tools/run-rsx.sh
```

## Source layout

- `Apple/Runtime` contains the iOS app and guest hardware and system services.
- `Apple/Translation` configures the build of the locally generated guest translation.
- `Apple/RSX` adapts the Vulkan renderer to Metal through MoltenVK.
- `Apple/Tools` prepares dependencies and builds and tests the project.

Keep disc files, translated game code, shader data, signed packages, logs, and saves local. Build dependencies include [K2XPC](https://github.com/dodoflump/K2XPC), [K2XMac](https://github.com/sub0x0ne/K2XMac), [SIMDe](https://github.com/simd-everywhere/simde), and [MoltenVK](https://github.com/KhronosGroup/MoltenVK). Confirm third-party redistribution terms when planning a release.

## Acknowledgments

Thank you to the K2XPC contributors for the PowerPC and SPU recompilers, the RSX renderer, and the Windows runtime. Thank you to the K2XMac contributors for bringing that work to Apple Silicon and developing the macOS runtime code that K2XiOS builds on.
