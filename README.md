# FNXF XIII
Static Recompilation of FINAL FANTASY XIII for Nintendo Switch

**Performance version of [recomp-nx/fnxf_xiii](https://github.com/recomp-nx/fnxf_xiii) 1.0.2:** about twice the FPS in the chapter 1 fight, with the same
picture settings. The port itself is the work of recomp-nx. The changes of this version were written by Claude (Anthropic's AI model) and tested on a real Switch.

> **Everything was tested in chapter 1 only, on one console.** Chapter 8 and other busy scenes still need checking.

- **[How to install](INSTALL.md)**
- [Gains](#performance)
- [Recommended profiles](#recommended-profiles)
- [Main optimizations](#main-optimizations)
- [Every change, its option, how it was checked and its gain](IMPROVEMENTS.md)
- [Building](#building)

No game files and no built program are in this repository.

To contribute to the original project, you can send its author `fnxf_xiii_variants.txt`, `fnxf_xiii_uam_paths.txt`  `pipeline_list.txt` from `fnxf_xiii/shaders` folder after playing some part of game, the best would be if you would send it after finishing whole game.

## Additions over the Xbox 360 release

A settings menu at the first start (smash A button after launching homebrew to show it again), with separate graphics settings for handheld and docked:

- Language: English, German, French, Spanish, Italian, and the language packs in `/switch/fnxf_xiii/lang` (below)
- Frame interval: 1 to 4 display refreshes a frame (2, the default, is 30 FPS; 1 is 60 FPS at 60 Hz)
- Resolution of the 3D scene: 1024x576 (the game's own, the default), 1280x720, 1600x900, 1920x1080
- Anti-aliasing: off, MSAA 2x (the game's own, the default), MSAA 4x, MSAA 8x or FSR 3.1
- Upscaler: Lanczos (the default) or FSR 1
- Dynamic resolution
- The list of achievements

Additional improvements:
- A popup when an achievement is unlocked
- 1920x1080 output when docked on a 1080p TV
- The Switch's buttons in the game's interface
- Removed two first popups about selecting user and mass storage device, removed mass storage device option from save menu

Added by this version:
- The settings menu during the game: press both sticks together, B closes it and saves. It lists only what can be changed while playing
- A 40 FPS setting: pictures stay 1 and 2 refreshes in turn on a 60 Hz screen, smoother than 30 but not perfectly even
- Frame generation (off by default): 60 pictures shown a second for 30 computed. Choose it once in the boot menu, then it can be turned on and off in play. It needs a 1280x720 scene and frame interval 2
- Many CPU, GPU and audio optimizations, with the same picture settings

## Performance

Measured in chapter 1 only, on one console, at standard handheld clocks (1020 MHz CPU, 460 MHz GPU, memory at 1600 MHz on that console), 1024x576,
MSAA 2x, Lanczos, no FPS limit:

| | Original options | This version | |
|---|---|---|---|
| Fight, average | 24.1 FPS | 47.5 FPS | x1.97 |
| Fight, 1 % low | 16.1 FPS | 35.0 FPS | x2.2 |
| Corridor | 37.5 FPS | 60 FPS (the limit) | at least x1.6 |

"Original options" is the first build of this version with every new option off. It is close to 1.0.2, but the released 1.0.2 was not measured with the same tool.

The right column uses the fourth core and the sound updates on another core, both off by default (together +8.6 % in the fight, measured on an
earlier version: 37.4 to 40.6 FPS). They need a launcher whose NPDM allows cores 0 to 3, and these lines in `/switch/fnxf_xiii/fnxf_xiii.toml`:

```
switch_audio_thread_cores = 8
switch_guest_thread_cores = "829E0338:4,82795650:E,82793F78:F"
fnxf_xiii_job_split = true
```

### Recommended profiles

Both in handheld mode at 1280x720, MSAA 2x, dynamic resolution off, without overclock, with the fourth core:

| Profile | Settings | Measured in chapter 1 |
|---|---|---|
| **Stable 30 FPS** | frame interval 2, frame generation off | 30 FPS held, about 23.6 ms of GPU time per image in fights (the limit is 33.3) |
| **60 images shown per second** | frame interval 2, frame generation on | 30 FPS computed and 60 images shown, 29 to 30 ms of GPU time in fights |

With frame generation the game still computes 30 images per second, and about 17 ms of delay is added (estimated). In fights about 5 % of the images go
over the GPU limit, so some judder remains when the camera turns fast or a fight starts.

Ready-made settings files for both are in [`profiles`](profiles).

### Main optimizations

- **Recompiled code:** arguments and vector registers kept in registers, the game's constants built into the code, fewer floating-point mode changes, the game's own prefetches restored, new PGO profiles
- **Native code:** fight maths (animation, bones, ray against box), task queue, effect queue, scene drawing loops, game locks
- **Threads:** core 0 lent to the helper threads while the main thread waits, lighter event waits, optional fourth core
- **Audio:** faster mixing and reverb, a cache of decoded sounds
- **GPU:** compressed MSAA targets, shadow cascades drawn straight into the texture the game reads, fewer depth and MSAA copies
- **Stalls:** the render thread no longer reads the SD card every second

Resolution, MSAA, shadows, draw distance, effects and game speed are unchanged. Options that are not proven identical are off by default.

## Required game files

The Xbox 360 release with Title ID `535107E4` and Media ID `602A3E5A`.

Its texts are in English, German, French, Spanish and Italian. More languages through language packs, more below.

There is no built NRO here: build it with the steps below and your own `default.xex`.

## Tools (Windows)
```
    winget install Kitware.CMake
    winget install Ninja-build.Ninja
    winget install Python.Python.3.14
    winget install LLVM.LLVM --version 20.1.0
    winget install Microsoft.VisualStudio.BuildTools --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
```

Git (`winget install Git.Git`) is needed only by `build_ppc_tests.bat`.

devkitPro is not in winget. Install it with its installer (https://github.com/devkitPro/installer/releases,
"Switch Development"), then in the devkitPro MSYS2 shell:

    pacman -S switch-dev switch-zlib switch-zstd

Set `DEVKITPRO` to devkitPro's folder in Windows `PATH` variables.

## Building

1. Put `default.xex` from Disc 1 into `app/assets/`.
2. Run `build_switch_batched.bat`. The result is the folder `out/fnxf_xiii`.
3. Copy `fnxf_xiii` to the SD card's `/switch` and from root of repository copy `shaders` folder to `fnxf_xiii`.

## Game data

On the SD card, into `/switch/fnxf_xiii/assets`:

1. Copy the contents of Disc 1.
2. Copy the contents of Disc 2, skipping every file that is already there under the same name.
2. Copy the contents of Disc 3, skipping every file that is already there under the same name.

Full file tree expected:
```
switch
└── fnxf_xiii
    ├── assets
    │   ├── default.xex
    │   ├── nxeart
    │   └── white_data
    │       ├── img.key
    │       ├── movie
    │       │   ├── z000_us.x360.wmp
    │       │   ├── z002_us.x360.wmp
    │       │   ├── z003_us.x360.wmp
    │       │   ├── z004_us.x360.wmp
    │       │   ├── z006_us.x360.wmp
    │       │   ├── z008_us.x360.wmp
    │       │   ├── z010_us.x360.wmp
    │       │   ├── z015_us.x360.wmp
    │       │   ├── z016_us.x360.wmp
    │       │   ├── z017_us.x360.wmp
    │       │   ├── z018_us.x360.wmp
    │       │   ├── z019_us.x360.wmp
    │       │   ├── z020_us.x360.wmp
    │       │   ├── z021_us.x360.wmp
    │       │   ├── z022_us.x360.wmp
    │       │   ├── z024_us.x360.wmp
    │       │   ├── z027_us.x360.wmp
    │       │   └── z029_us.x360.wmp
    │       ├── sys
    │       │   ├── filelist_scru.x360.bin
    │       │   ├── filelistu.x360.bin
    │       │   ├── white_imgu.x360.bin
    │       │   └── white_scru.x360.bin
    │       └── zone
    │           ├── white_z000u_img2.x360.bin
    │           ├── white_z002u_img.x360.bin
    │           ├── white_z002u_img2.x360.bin
    │           ├── white_z003u_img.x360.bin
    │           ├── white_z003u_img2.x360.bin
    │           ├── white_z004u_img.x360.bin
    │           ├── white_z004u_img2.x360.bin
    │           ├── white_z006u_img.x360.bin
    │           ├── white_z006u_img2.x360.bin
    │           ├── white_z008u_img.x360.bin
    │           ├── white_z008u_img2.x360.bin
    │           ├── white_z010u_img.x360.bin
    │           ├── white_z010u_img2.x360.bin
    │           ├── white_z015u_img.x360.bin
    │           ├── white_z015u_img2.x360.bin
    │           ├── white_z016u_img.x360.bin
    │           ├── white_z016u_img2.x360.bin
    │           ├── white_z017u_img.x360.bin
    │           ├── white_z017u_img2.x360.bin
    │           ├── white_z018u_img.x360.bin
    │           ├── white_z018u_img2.x360.bin
    │           ├── white_z019u_img.x360.bin
    │           ├── white_z019u_img2.x360.bin
    │           ├── white_z020u_img.x360.bin
    │           ├── white_z020u_img2.x360.bin
    │           ├── white_z021u_img.x360.bin
    │           ├── white_z021u_img2.x360.bin
    │           ├── white_z022u_img.x360.bin
    │           ├── white_z022u_img2.x360.bin
    │           ├── white_z023u_img.x360.bin
    │           ├── white_z023u_img2.x360.bin
    │           ├── white_z024u_img.x360.bin
    │           ├── white_z024u_img2.x360.bin
    │           ├── white_z026u_img.x360.bin
    │           ├── white_z026u_img2.x360.bin
    │           ├── white_z027u_img.x360.bin
    │           ├── white_z027u_img2.x360.bin
    │           ├── white_z029u_img.x360.bin
    │           ├── white_z029u_img2.x360.bin
    │           ├── white_z030u_img.x360.bin
    │           ├── white_z030u_img2.x360.bin
    │           ├── white_z105u_img.x360.bin
    │           ├── white_z105u_img2.x360.bin
    │           ├── white_z106u_img.x360.bin
    │           └── white_z106u_img2.x360.bin
    ├── fnxf_xiii_o3_lto.nro
    ├── fnxf_xiii_o3_lto.sym
    ├── lang
    │   └── pl.zip
    └── shaders
        ├── fnxf_xiii_uam_paths_release.txt
        ├── fnxf_xiii_variants_release.txt
        └── pipeline_list_release.txt
```

The first start compiles the game's shaders on the console. It should take 30-40 minutes to finish. Game will push additional shaders via executable on first run, it is advised to go to gameplay part, immediately close game and boot game again. You should get additional 400 shaders precompiled. 

## Language packs

The port can show the game in a language the Xbox 360 release does not have. A language pack is one zip file in `/switch/fnxf_xiii/lang` on the SD card (for example `lang/pl.zip`). Every pack there is listed in the settings menu's Language row. The pack replaces the game's texts, any text the pack does not have come from its base language. Nothing of the game's files is changed: the pack is applied as the game reads them.

What a pack holds (only `language.ini` is required):

- `language.ini`: the language's name as the menu shows it (`name`), the game's language under it (`base`: english, german, french, spanish or italian), `credits`, and in `[port]` the port's own texts (settings menu, shader compilation screen) in that language
- `texts/`: the game's texts
- `glyphs/`: letters the game's fonts lack, as pictures (`glyphs.ini`: which character each one replaces, a PNG per font size)
- `images/`: translated pictures (location titles, tutorials, the title logo...) in place of the game's textures (`images.ini`: which texture each PNG replaces, by a hash of its data)
- `layouts/`: changes to the interface's layouts, where a translated picture needs more room (`layouts.ini`)
- `achievements.toml`: the achievements' names and descriptions for the achievement popup and the settings menu

The tools in `tools/` make the parts of a pack from the game's files (extracted from the game's archives, for example with WhiteBinTools): `ztr_to_texts.py` (texts), `font_export.py` (the fonts' letters, to draw new ones), `texture_export.py` (textures as PNGs, with the lines of `images.ini`), `lang_image_parts.py` (a translated picture cut down to the parts that changed) and `layout_diff.py` (a translation's layout changes). Each one describes its use at its top. They were done based on Polish fantranslation for PS3 release, other fantranslations may have used different approach that will need additional code to support it.

## Included language packs

- Polish -  made from the fan translation by the CosmoFF group ([www.balamb.pl](https://www.balamb.pl)): Robin and Em, with technical help from Albeoris and Jindrich "Kruci" Tomek ([rk-translations.cz](https://www.rk-translations.cz)), made with FluffyQuack's import/export tool. It is converted from their PlayStation 3 release 1.0.1 (6 January 2022): texts, the Polish letters of the fonts, translated pictures and layouts. The achievements, boot menu and shader compiler texts were made by Claude. The pack is in this repository with the translators' permission. Support the translators:<br>[!["Buy Me A Coffee"](https://www.buymeacoffee.com/assets/img/custom_images/orange_img.png)](https://buycoffee.to/ogrodbalamb)  [![Donate](https://img.shields.io/badge/Donate-PayPal-green.svg)](https://paypal.me/balambpl)

## Best performance

1. Build with `build_switch_batched.bat`, start it on the console and let the shader pre-pass finish.
2. Build with `pgo_generate_switch_batched.bat` and start `fnxf_xiii_pgo.nro` on the console.
3. Play game in this order (first standard run, then pgo run doing exactly the same):
    1. Skip intro video
    2. Start new game
    3. Wait for video to go past "Final Fantasy XIII" logo, skip video.
    4. Play whole cutscene, fight enemy, play whole cutscene, fight enemy, play whole cutscene.
    5. Move forward, engage in fight with first enemy but don't fight, your companion will win anyway.
    6. Move forward, engage in fight with next enemy and fight normally.
    7. After getting back from second battle, close game. 
4. Copy the `run_*.fxpg` files from the SD card's `/switch/fnxf_xiii/pgo` to `pgo/` in the project's root.
5. Build with `pgo_use_switch_o3_lto_batched.bat`. The final NRO is `out/fnxf_xiii/fnxf_xiii_o3_lto.nro`.

`pgo/` already holds the profiles of this version, made with devkitA64 GCC 16.2.0: with the same GCC, step 5 alone is enough.

## Third-party code

- [reNut](https://github.com/masterspike52/reNut): the project this one started from, and its renderer
- [renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base): optimization passes
- [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) (`sdk/` is a fork of it), itself derived from [Xenia](https://github.com/xenia-project/xenia)
- [XenosRecomp](https://github.com/hedge-dev/XenosRecomp) (reblue's fork): shader translation (modified version is stored in this repository)
- [plume](https://github.com/renderbag/plume): the rendering back end (modified version is stored in this repository)
- [uam](https://github.com/devkitPro/uam), with Mesa's GLSL compiler: the deko3d shader compiler (modified version is stored in this repository)
- AMD FidelityFX Super Resolution 3.1 (modded version) and 1.0
- Frame generation (off by default): our own passes, after AMD FidelityFX Frame Interpolation and Optical Flow (MIT)
- PowerPC instruction tests of [Xenia Canary](https://github.com/xenia-canary/xenia-canary)
- FFmpeg, fmt, spdlog, toml++, inja, nlohmann/json, CLI11, SIMDe, libmspack, o1heap, xxHash, zstd, stb, utfcpp,
  tiny-AES-c, aes_128, smol-v, volk, Vulkan-Headers, VulkanMemoryAllocator
- devkitPro's devkitA64, libnx and deko3d (not in this repository)

Each keeps its own licence in its folder.

## Thanks

- [@ChanseyIsTheBest](https://github.com/ChanseyIsTheBest) for helping with first steps into porting this game
- [@masterspike52](https://github.com/masterspike52) for reNut
- Tom Clay and the ReXGlue contributors
- the [@Xenia](https://github.com/xenia-project/xenia) and [@Xenia Canary](https://github.com/xenia-canary) teams
- [@hedge-dev](https://github.com/hedge-dev) for XenonRecomp and XenosRecomp
- [@renderbag](https://github.com/renderbag) for plume
- [@fincs](https://github.com/fincs) for deko3d and uam
- [@devkitPro](https://github.com/devkitPro) and switchbrew for devkitA64 and libnx
- [@StevenSND](https://github.com/StevensND) for the Horizon layer of the ReXGlue fork
- AMD for FidelityFX Super Resolution, Frame Interpolation and Optical Flow
- the CosmoFF group for the Polish translation
- Claude for porting this
