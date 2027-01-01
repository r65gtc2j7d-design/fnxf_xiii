# Installing

There is no ready-made program here. The built NRO contains the game's own code, converted, so it cannot be shared: you build it from your own copy of the game.

You need a Switch that runs homebrew, and the Xbox 360 release of the game (Title ID `535107E4`, Media ID `602A3E5A`).

## 1. Build on a Windows PC

1. Install the tools listed in the [README](README.md#tools-windows). For the included profiles to fit, use devkitA64 GCC 16.2.0.
2. Download this repository: **Code**, then **Download ZIP**, and extract it.
3. Put your own `default.xex` (Disc 1) into `app/assets/`.
4. Run `pgo_use_switch_o3_lto_batched.bat`. The program is `out/fnxf_xiii/fnxf_xiii_o3_lto.nro`.

## 2. Copy to the SD card

1. Copy the folder `out/fnxf_xiii` into `/switch/`.
2. Copy this repository's `shaders` folder into `/switch/fnxf_xiii/`.
3. Copy your game's files into `/switch/fnxf_xiii/assets/`, as shown in the README ([Game data](README.md#game-data)).
4. Optional: copy one of the settings files into `/switch/fnxf_xiii/`:
   - `profiles/stable_30fps/fnxf_xiii_settings.ini`: stable 30 FPS, 1280x720
   - `profiles/60_shown_frame_generation/fnxf_xiii_settings.ini`: 30 FPS computed, 60 images shown, 1280x720

`profiles/fourth_core/fnxf_xiii.toml` is only for a HOME menu forwarder that allows the fourth core. The FPS in the README were measured with it.

## 3. Start

1. Open the homebrew menu through a game (hold R while the game starts), not through the album, and start `fnxf_xiii_o3_lto`.
2. The first start compiles the shaders: about 45 minutes. Keep the console plugged in.
3. Hold A while the game starts to open the settings. In play, press both sticks together.

## Coming from 1.0.2

Replace the `.nro` and `.sym` files and keep `assets`. The shaders are compiled again at the first start. Back up your save first.

Tested in chapter 1 only, on one console.
