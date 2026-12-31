# RetroArch Shaders for ReShade (HDR fork)

> **Unofficial fork** of [reshade-retroarch](https://github.com/Jorl17/reshade-retroarch) by
> João Ricardo Lourenço, who made the add-on. This fork adds HDR output on Direct3D 11 and 12,
> for shaders such as Sony Megatron. It is not affiliated with or endorsed by the original
> project, the shader authors, or ReShade. Please report problems with it here, not there.
>
> **Pre-release:** tried in one real HDR game so far (Mina the Hollower with a RenoDX mod).

A ReShade add-on that runs **unmodified RetroArch shader presets** (`.slangp`) on
Direct3D 11, Direct3D 12, OpenGL and Vulkan games (Direct3D 9: experimental), through
[librashader](https://github.com/SnowflakePowered/librashader).

Re-releases of old games usually scale a low-resolution picture up to your screen. A CRT
shader needs the original picture, or scanlines and masks come out at the wrong scale.
The add-on finds the native picture inside the frame (for example 424×240 inside 4K),
runs the preset on it, and puts the result back. Pixels outside the game picture, such
as HD side art, are left alone.

## Install

1. Install [ReShade](https://reshade.me) **with full add-on support** for the game
   (tested with ReShade 6.8.0).
2. Download `RetroArchShaders-<version>.zip` from
   [Releases](../../releases) and extract it into
   the game's folder, next to its `.exe`.
3. Put shaders in `retroarch-shaders\`, for example the
   [libretro slang-shaders](https://github.com/libretro/slang-shaders). An installed
   RetroArch (default folder, `%APPDATA%\RetroArch` or Steam) is found automatically.
4. **Direct3D 12 games only:** also add Microsoft's DirectX Shader Compiler, which is not
   included. Download `dxc_<date>.zip` from
   [Microsoft's DirectXShaderCompiler releases](https://github.com/microsoft/DirectXShaderCompiler/releases)
   and copy `bin\x64\dxcompiler.dll` and `bin\x64\dxil.dll` next to
   `RetroArchShaders.addon64`. Without them the add-on leaves Direct3D 12 games untouched
   and shows a message. (Not sure which API your game uses? The RetroArch Shaders window
   shows a message if these files are needed.)

The add-on also needs two Microsoft runtimes that most PCs with games already have. If
the window shows that one is missing, install it:
[DirectX End-User Runtime](https://www.microsoft.com/en-us/download/details.aspx?id=35)
and [Visual C++ Redistributable (x64)](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist).

## Use

Press **Home** and open the **RetroArch Shaders** window (a tab next to Home, or a
separate window if you have used ReShade in this game before).

- **Shader:** filter, select a preset, press **Use for this ReShade preset**.
- **Shader parameters:** sliders apply live. **Save to this ReShade preset** keeps them,
  **Revert** goes back.
- **Game resolution:** leave on **Detect automatically** unless the detected resolution
  is wrong (see [FAQ](#faq)).

Each ReShade preset gets its own shader, so switching ReShade presets switches shaders.
Set ReShade's **Next/Previous preset key** to do that in game, and **Effect toggle key**
to turn it off.

The choice is stored as `<preset>.slangp` next to the ReShade preset's `.ini`: an
ordinary RetroArch preset referencing the one you picked, plus your changed parameters.

```ini
#reference "../retroarch-shaders/slang-shaders/crt/crt-royale.slangp"
diffusion_weight = "0.010000"
```

You can write these by hand or drop one in while the game runs.

To search more folders, add them to `ReShade.ini`:

```ini
[RetroArchShaders]
ShaderPaths=D:\my-shaders;E:\more-shaders
```

## Resolution modes

| Mode | What it does |
|---|---|
| **Detect automatically** | Finds the native resolution and where the picture sits, and follows resizes, resolution changes and 4:3/16:9 toggles. During menus, fades and title cards, the last good grid stays in use. |
| **Fixed** | Uses the width × height you type for the whole frame. |
| **Whole frame** | Runs the shader on the whole frame as it is. |

The window shows the grid in use, for example
`Running on 424x240 in 3840x2160 at (0,0), match 100%`.

## FAQ

### The effect covers only a box, or part of the screen has black lines

The detected picture is only part of the game's picture, usually because a menu or title
card covered the rest. The add-on checks for this, but if it still happens in your game,
set the resolution by hand: **Game resolution → Fixed**, then type the native **Width**
and **Height**.

To find them, look at the `Running on ...` line during normal gameplay: `424x240` means
width 424, height 240. Common values: Mega Drive 320×224, SNES 256×224, NES 256×240,
Sonic Origins widescreen 424×240.

Only use Fixed when the game fills the screen at a single resolution. For games with
bars at the sides, stay on automatic and press **Detect again**.

### Blurry picture, or scanlines at the wrong size

The resolution in use is wrong. Same fix as above.

### Does it work with HDR?

- **HDR screen, SDR game:** yes. This is the usual case: Windows shows the game's normal
  picture on the HDR screen, and the add-on works on that picture.
- **HDR content** (the game's own HDR option, a RenoDX or Luma mod, or ReShade AutoHDR):
  yes, on Direct3D 11 and 12. The picture stays HDR. The add-on never turns HDR on itself.

HDR shaders such as Sony Megatron (`hdr/` in slang-shaders) write HDR directly. Shaders
made for SDR also work: the add-on shows them an SDR version of the picture and turns the
result back into HDR.

An **HDR** section appears in the window while the game's output is HDR:

- **Game peak brightness** and **Game paper white**: enter the values you use in the game or
  in the HDR mod. RenoDX calls paper white "Game Brightness".
- **Output white:** raise it above the paper white to make up for the light that masks and
  scanlines take. By default, brightness stays the same.
- **SDR shader conversion:** *Linear* works like RetroArch and keeps scanlines and masks at
  their right strength. *Curve* shows the shader a brighter picture, but highlights lose more
  light to the shader.

- **Advanced:** *SDR gamma*, and *Shader output*. If an SDR shader looks badly wrong (the
  Scanline Classic presets, for example), set *Shader output* to **SDR**: those presets
  declare an HDR format but write SDR.

HDR shaders get their brightness settings (`hcrt_max_nits` and so on) from this section, so
those sliders are greyed out. Your own values for them are kept for SDR.

**With ReShade AutoHDR:** set **Picture from the game** to **SDR** and turn the AutoHDR
*effect* off (keep its add-on, which switches the output to HDR). Otherwise the picture is
converted twice.

### My game uses Direct3D 12 and nothing happens

The window (and `ReShade.log`) shows `Direct3D 12 needs dxcompiler.dll and dxil.dll`.
librashader needs Microsoft's DirectX Shader Compiler to run shaders on Direct3D 12, and
it is not included with the add-on: Microsoft's licence for `dxil.dll` has conditions on
redistributing it, so you download it from Microsoft yourself. See step 4 of
[Install](#install).

### How do I report a detection problem?

In ReShade's Settings, turn on **Save before and after images**, take a screenshot while
it happens, and include the `Before.png`.

## Troubleshooting

The RetroArch Shaders window and `ReShade.log` show what is happening.

| Message | Fix |
|---|---|
| `librashader.dll not found` | Put `librashader.dll` next to `RetroArchShaders.addon64`. |
| `librashader.dll could not be loaded: install ...` | Install the runtime in the message (links under [Install](#install)). |
| `Paused: ReShade is not rendering effects` | Effects are toggled off, or `reshade-shaders\Shaders\RetroArchShaders.fx` is missing. |
| `Waiting: looking for the game's pixels` | Needs a scene with detail. Use **Fixed** if it never finds one. |
| `unsupported back buffer format ... for this HDR output` | The game's HDR format is not HDR10 or scRGB. Turn the game's HDR option off. |
| Red error under the shader name | The preset failed to load. Check it in RetroArch. |
| `HDR output is not supported yet` | The game uses an HDR format or a graphics API that the add-on cannot use for HDR (see Limitations). Turn the game's HDR option off. |
| `Direct3D 12 needs dxcompiler.dll and dxil.dll` | Add Microsoft's DirectX Shader Compiler: step 4 of [Install](#install). |
| `... is not supported yet` | The game uses a graphics API the add-on does not support yet (see Limitations). |
| `Vulkan: could not find ...` or `Vulkan: the game's Vulkan queue could be in several ...` | The add-on could not find what it needs on the game's GPU (see Limitations). Please report it with `ReShade.log`. |

## Limitations

- No Direct3D 10 (librashader does not support it).
- Direct3D 9 is experimental: some presets do not load, and some look different
  (crt-royale comes out much darker, for example).
- On Direct3D 12, some presets look slightly different (crt-royale's glow, for example).
- On Vulkan, a few recent games may not work correctly. When the add-on cannot work with a
  game, it leaves it untouched and shows why.
- On Vulkan, each preset reload uses a little GPU memory that is only freed when the game
  closes.
- HDR content works only on Direct3D 11 and 12, as HDR10 or scRGB.
- Megatron v1 in its default "colour accurate" mode, and Adamant, are dimmer than the game by
  design. Raise **Output white** to make up for it.
- Megatron v1 also shows very bright, saturated colours (fire, neon) dimmer and slightly
  shifted. Megatron v2 does not have this limit.
- Automatic detection needs sharp pixels. For smoothly upscaled games, use **Fixed**.
- Bezel shaders only cover the game area.

## Build and test

Needs Visual Studio 2022 (or Build Tools) with C++, and Python 3 with `numpy` and
`Pillow` for tests.

```
build.bat
python tools/package.py
```

`build.bat` builds into `out\build\`. `tools/package.py` makes the release zip and
fetches the pinned `librashader.dll`.

| Test | Checks |
|---|---|
| `python tests/make_synthetic.py --procedural out/s` then `out/build/detect_test out/s/manifest.txt` | Detection on generated frames. |
| `out/build/detect_test --rules` | Which detections may replace the grid in use. |
| `python tests/host_selftest.py` | The test host (a stand-in game for D3D9/10/11/12, OpenGL and Vulkan) shows its pictures byte for byte on every API and format. |
| `out/build/files_test`, `out/build/params_test` | Preset files, discovery, saving parameters. |
| `python tests/e2e.py ...` | The add-on inside real ReShade, on each graphics API. |
| `python tests/e2e_hdr.py ...` | The same with HDR output: brightness in nits, on Direct3D 11 and 12. |
| `python tests/hdr_shaders.py ...` | The HDR conversion shaders, rendered offline. |
| `out/build/hdr_test` | HDR maths and settings, and which shaders count as HDR. |
| `python tests/compat_sweep.py ...` | Loads every preset in a shader folder. |

### What CI runs

CI runs the tests above except `params_test`, `compat_sweep.py`, `hdr_shaders.py` and
`e2e_hdr.py`, and runs `e2e.py` only on OpenGL: CI machines have no
GPU, and ReShade does not run on the software Direct3D and Vulkan drivers there. Before a
release, run the end-to-end tests on a PC with a GPU, from a normal prompt (the Vulkan part
does not work as administrator):

```
python tests/e2e.py --reshade <ReShade64.dll> --librashader <librashader.dll> --shaders <slang-shaders> --preset <preset> --native <native.png>
```

`tests/ci_deps.py <folder>` downloads what CI uses (pinned versions).

### Vulkan validation layer

`tests/e2e.py --vulkan-validation <folder>` also checks every Vulkan call with Khronos'
validation layer, which reports incorrect use of Vulkan, even where drivers accept it. The layer
comes with the [Vulkan SDK](https://vulkan.lunarg.com/sdk/home). To get it without
installing anything, run the SDK installer with `copy_only=1`; it then only copies the
files:

```
vulkansdk-windows-X64-1.4.363.0.exe --root C:\VulkanSDK\1.4.363.0 --accept-licenses --default-answer --confirm-command install copy_only=1
```

Then pass `--vulkan-validation C:\VulkanSDK\1.4.363.0\Bin`.

[docs/assumptions.md](docs/assumptions.md) lists what the add-on relies on in ReShade,
librashader and the graphics APIs beyond their documentation, and how each is checked.
Re-run the end-to-end tests on every API after updating ReShade or librashader.

## Licence

MIT. `librashader.dll` is MPL-2.0 and shipped unmodified; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Shaders are not included.
