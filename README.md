# Samurai II Android NX

An unofficial Nintendo Switch wrapper for the ARMv7 Android release of **Samurai II: Vengeance**. It runs the original Android libraries in a 32-bit Horizon application and translates OpenGL ES to deko3D.

You supply your own game APK. This repository and its release ZIP contain the port and installation tools. The setup script produces your private game data from your APK, including the Switch shader cache and the optional upscaled prop texture.

## Install

1. Download and unpack `samurai-ii-android-nx-v0.1.0.zip`. Use a PC with Python 3.11 or newer and Docker running in Linux-container mode.
2. From the extracted folder, run:

   ```powershell
   python -m pip install -r requirements.txt
   python setup.py "C:/path/to/your/SamuraiII.apk"
   ```

3. On the SD card, merge the ZIP's `switch` folder and the generated `dist/switch` folder. Both belong at the root of the card. Keep the contents of the generated folder private.
4. Install `Samurai II Android NX [01005A4D55520000].nsp` using the title installer on your Atmosphère setup. Start **Samurai II Android NX** from HOME. The forwarder starts the AArch32 executable at `sdmc:/switch/samurai_ii_android/samurai_ii_android.nro`. The standard 64-bit hbmenu loader cannot launch this executable.

## Supported game APK

| Field | Value |
| --- | --- |
| Game version | Android 1.5.0, ARMv7 |
| APK size | 55,427,916 bytes |
| SHA-256 | `e1fd964849561ced8fc377c0f45772146d840578e44c9c214782ef2c98c851f6` |

The wrapper depends on this specific library build. Setup verifies the fingerprint before extracting anything. If the file differs, use the supported build from your own files.

## Controls

| Input | Action |
| --- | --- |
| Left stick | Move, or move the pointer while it is visible |
| Y / X / B | Light attack / heavy attack / roll |
| L / Plus | Shop / pause |
| L3 / ZR | Toggle pointer / click |
| Minus | Toggle 16:9 and 4:3 |
| R3 | Cheats menu |
| ZL + Y / ZL + X | Split / behead a nearby enemy after enabling Special Combos |

Use the D-pad or left stick to navigate Cheats, A to select, and B or R3 to close. The main menu shows the port controls.

The pointer also appears by itself while the pause menu or the shop is open. There, A clicks as well as ZR.

Docked output is 1920×1080 and handheld output is 1280×720. The game renders above the output size, at 2560×1440 docked and 1920×1080 handheld, and is filtered down when presented. This supersampling smooths edges, because the GLES layer offers the game no multisampled surface. Mipmapped textures use 16× anisotropic filtering. To render at the output size instead, create an empty file named `native_resolution` in `switch/samurai_ii_android`. Restart after switching modes. Setup creates a sharpened 512×512 version of the 256×256 barrel and prop atlas. Pass `--original-textures` if you prefer the original atlas.

## Saves

Unity keeps the save in PlayerPrefs, which the port stores in `switch/samurai_ii_android/data/app/shared_prefs.txt`. Resume continues the campaign from that file after a restart. Versions before 0.2.0 did not keep saves, so start a new campaign once after updating.

## Troubleshooting

The port writes `boot.log`, `game.log` and `loader.log` in `switch/samurai_ii_android`. A failure may also produce `crash.log` or `gpu_error.txt`. Include the relevant logs and the scene where the problem occurred when reporting an issue.

If you have a `shader_miss` folder from your Switch, rerun setup with `--seen path/to/shader_miss --output path/to/new-data` and replace `shaders.pak` on the card. Shader dumps are generated from your game and stay with your private data.

## Build the wrapper

Build with the [vita2hos devcontainer](https://github.com/xerpi/vita2hos) and install the AArch32 [libnx32 fork](https://github.com/aks796/libnx32) under `third_party/libnx32/prefix`. Mount this repo at `/work` in the toolchain image and run `make -j4` and `make -f Makefile.loader`. The port NRO is in `build/` and the forwarder NSO is in `build_loader/`.

To package the forwarder, name the NSO `exefs/main`, generate `exefs/main.npdm` with `npdmtool config/loader.json exefs/main.npdm`, and create `control/control.nacp` with `nacptool`. Copy `icon.jpg` to `control/icon_AmericanEnglish.dat`. Package these directories with hacBrewPack using title ID `01005A4D55520000` and your own keyset.

## Credits

Samurai II: Vengeance is by MADFINGER Games. The Switch runtime uses the Android32 work from [mc3_nx](https://github.com/Kaays/mc3_nx), the libnx32 fork, deko3D, and stb_vorbis. Third-party notices are included with the relevant source. Release layout and private game-data setup were inspired by [Call of Duty: Strike Team NX](https://github.com/Zumoly/cod-strike-team-nx).
