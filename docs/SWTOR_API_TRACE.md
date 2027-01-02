# SWTOR's Direct3D 9 calls

What one captured session of the game asks of Direct3D 9, and what that means for the port. Counted
on 2026-12-25 from `apitrace/swtor.trace`, recorded the same day with apitrace 14.0 on Microsoft's
Direct3D 9 and an RTX 4080.

**Do not share the trace.** Besides game data, its header holds the game's command line with the
account name and the login token. `apitrace dump` prints that header in its first two lines. The
folder `apitrace/` is ignored by git. This file has only counts, API values and shader names.

## What was captured

| | |
| --- | --- |
| Trace file | 1,565,565,010 bytes, 5.27 GB uncompressed |
| Calls | 53,795,743 |
| Frames (`Present`) | 4,934 |
| Length | about 3 min 17 s, from the times of the file; the trace has no time stamps |
| Frames 0 to about 700 | start, loading, one screen with depth of field (frames 511 to 585) |
| From about frame 700 | the 3D world, with the interface; a second load around frame 1755 to 1800 |

**Everything up to "Still unknown" is about this first capture.** A second one, with resets, full screen, other
graphics options and anisotropic filtering, is in "Second capture" at the end; it corrects several "never used" below.

One session, one resolution (3440x1440) and one set of graphics options: 4x MSAA on, shadows and
ambient occlusion on. "Not used" below means not used in this session.

## Summary

- The device is a plain `IDirect3DDevice9` with hardware vertex processing. Software vertex
  processing is not needed.
- All 1,755 shaders of the dump are created, and **172 more that are not in it**: the shaders of the
  interface library, embedded in `swtor.exe`. They make 40 % of all draws. The port's translator
  converts all 172.
- The 16 shaders with `if !b` are created and never drawn in this session.
- The fixed-function pipeline is used in every phase of the session, and every full-screen pass uses
  transformed vertices, which bypass the vertex shader.
- No format hack is used or asked for: no `INTZ`, `NULL`, `RESZ`, `ATOC`, `ATI2` or similar.
- DXVK has no profile for SWTOR any more. It had one option, removed in October 2024.
- The game never asks for anisotropic filtering, and its 4x MSAA does not reach `texkill` edges.

## How to analyze a capture

Run from the repository root in Git Bash, with apitrace's `bin` folder in `PATH`. `<out>` is a folder
outside of the repository. In PowerShell 5 a pipe would damage the binary data.

```sh
apitrace pickle apitrace/swtor.trace | \
    python -I tools/swtor/analyze_trace.py collect -o <out>/stats.json --frames 1200,2450,3950
python -I tools/swtor/analyze_trace.py report <out>/stats.json                    # everything
python -I tools/swtor/analyze_trace.py report <out>/stats.json --section details  # the passes
apitrace dump --color=never --calls=529 apitrace/swtor.trace | tail -n +3         # single calls
```

- The first command takes 5 to 6 minutes. `report` has the sections `frames`, `shaders`, `states`,
  `textures`, `counts` and `details`; `--limit` sets the number of rows.
- `apitrace pickle` was chosen over `apitrace dump` because it hands over the arguments as values and
  the shaders as bytecode. `dump` prints shaders as disassembly.
- The script's docstring defines the terms used here (frame, redundant, pipeline, small copy).

## How to replay it

The trace replays on Microsoft's Direct3D 9, all 4,934 frames, exit code 0.

```sh
d3dretrace -b --headless apitrace/swtor.trace                         # speed only
d3dretrace --headless -s <out>/a/f -S 4511252,17507591 apitrace/swtor.trace   # frames as PNG
python -I tools/swtor/compare_frames.py <out>/a <out>/b               # compare two replays
```

| Run | Time | Messages |
| --- | --- | --- |
| `-b`, whole trace | 117 s for the frames (42 per second), 128 s in total | none |
| With error checks and 6 snapshots, whole trace | 80 s and 55 s | no errors or warnings about calls |
| `-v -D 300000`, stops after call 300,000 and prints the state | 40 s | none |

The times differ that much because other work ran on the machine; they are not a benchmark.

- `-S` takes call numbers. Calls that end a frame: 395056 (frame 560), 4511252 (1200), 17507591
  (2450), 33657382 (3500), 40218149 (3950), 52201731 (4800). There is no option to stop after a
  frame; `-D <call>` stops at a call. `--headless` hides the window.
- `-b` turns error checks and warnings off, so leave it out when testing a DLL. `d3dretrace` warns
  about a call that fails now, and does not repeat calls that failed in the trace.
- `d3dretrace` takes the name of the game, for which Nvidia's driver has a profile that changes Microsoft's
  picture. `tools/swtor/replay_trace.py` avoids that; see "Trace replay" in `docs/D3D9_HANDOFF.md`.
- **Choosing the `d3d9.dll`:** `d3dretrace` calls `LoadLibraryA("d3d9.dll")`, so the folder of the
  program comes first. Copy `d3dretrace.exe` and `D3Dcompiler_47.dll` from apitrace's `bin` into an
  empty folder, put the `d3d9.dll` to test next to them and start that copy. Tested with a copy of
  the system's DLL: the process loaded the one in its own folder. `--driver=<module>` does not work
  for Direct3D 9.
- **Do not put `d3d9.dll` into apitrace's `bin`**, and do not take the one in `lib/wrappers`: that is
  the recorder.

### As an end-to-end test

Two replays with Microsoft's implementation, compared with `compare_frames.py`:

| Frame | Pixels that differ | By more than 8 | Largest difference |
| --- | --- | --- | --- |
| 560 | 0 | 0 | 0 |
| 1200 | 239 (0.005 %) | 0 | 4 |
| 2450 | 2,556 (0.052 %) | 0 | 3 |
| 3500 | 1,014 (0.020 %) | 0 | 3 |
| 3950 | 1,099 (0.022 %) | 0 | 5 |
| 4800 | 1,057 (0.021 %) | 5 | 39 |

So a test cannot ask for equal pixels: Microsoft's own result is not stable. A tolerance has to be above
these values; how far ours may differ is to be decided when there is a DLL. Snapshots can show names of
people, so they stay out of the repository. The test has to skip when the trace is missing.

## 1. Device creation

| | |
| --- | --- |
| Interface | `Direct3DCreate9(32)`, 5 times, on three threads: 4 before `CreateDevice`, 1 after it. Never `Ex` |
| Device | one `CreateDevice` (call 529), default adapter, `D3DDEVTYPE_HAL` |
| Behavior flags | `D3DCREATE_HARDWARE_VERTEXPROCESSING` and nothing else |
| Back buffer | `A8R8G8B8` 3440x1440, count 1, `D3DMULTISAMPLE_4_SAMPLES`, quality 0 |
| Swap effect, window | `DISCARD`, windowed, refresh rate 0, flags 0 |
| Depth | `EnableAutoDepthStencil` with `D24S8`, therefore also 4x |
| Interval | `D3DPRESENT_INTERVAL_IMMEDIATE` |
| `Reset`, `TestCooperativeLevel`, `SetSoftwareVertexProcessing` | never called |
| `Present` | always without rectangles, window or region |
| Other exports of the DLL | `D3DPERF_SetOptions(1)`, once |

What it means:

- `d3d9_swvp_emu` can stay dropped, and so can the constant layout for software vertex processing.
- No `PUREDEVICE`: the `Get` functions have to work. `GetRenderState` is called 6,362 times,
  `GetViewport` 200,827 times.
- No `MULTITHREADED`. Every call on the device comes from one thread. Two other threads only use
  `IDirect3D9`, so the interface object must be safe to create and query on several threads.
- No `FPU_PRESERVE`; it does not matter for a 64-bit process.
- Creating and releasing the interface several times has to be cheap. DXVK's own log of the game shows
  Vulkan being set up twice before there is a device.
- The multisampled back buffer has to be resolved in `Present`.

## 2. Shaders

| | Vertex | Pixel |
| --- | --- | --- |
| Create calls | 4,617 | 4,733 |
| Distinct shaders | 294 | 1,633 |
| In the dump | 212 of 212 | 1,543 of 1,543 |
| **Not in the dump** | **82** | **90** |
| Used in draws | 48 (27 of the dump) | 75 (65 of the dump) |

- **All shaders are created at the start:** 1,755 in frame 0, 172 in frame 1, none later. Frame 0 has
  9,048 create calls for the dump's shaders, exactly the number of shaders in `shaders.bin`.
- **`ID3DXEffect` is used.** Each create in frame 0 is followed by `GetFunction` and `GetDevice`, and each
  texture load has D3DX's series of `CheckDeviceFormat` calls. D3DX runs in the game's process and needs
  nothing special from us.
- **The two wireframe shaders fail.** `vs_7fc25dd931ce219e` and `vs_904a1c001e83ff98` are created twice
  each and Microsoft returns `D3DERR_INVALIDCALL` all 4 times. The port has to fail in the same way, as
  upstream does for hardware vertex processing.
- **Boolean constants are used:** 348,240 `SetPixelShaderConstantB` (always from b0, 1 to 3 registers) and
  24,915 `SetVertexShaderConstantB` (b0).

### Shaders that are not in the dump

- 172 shaders, `vs_3_0` (228 to 784 bytes) and `ps_3_0` (124 to 1,108 bytes), compiled with HLSL
  Shader Compiler 9.30.8400.0; the dump's have 9.29.952.3111.
- The bytes of all 172 are in `swtor.exe`. Their constants are called `cxmul`, `cxadd`, `vfuniforms`,
  `texgen`, `srctex`. That fits Scaleform, whose layouts (`.gfx`) are in the asset dump. They draw the
  interface: 2,077,651 of 5,192,965 draws, with 21 of the vertex and 10 of the pixel shaders.
- All 172 go through the port's translator and give well-formed modules, with both float emulations
  (`dxbc_spirv_swtor_corpus_test`, optimized build, with `SWVK_SHADER_CORPUS`). Since then they have been
  extracted to `swtor_shader_dump/shaders_trace/` and compared with upstream at every level
  with 0 mismatches, validated with `spirv-val`, and built into pipelines on the real driver;
  all are Shader Model 3. See `docs/SWTOR_SHADER_CORPUS.md`.
- **The corpus should get them.** `analyze_trace.py extract` writes them to a folder:

  ```sh
  apitrace pickle --calls=0-60000 apitrace/swtor.trace | \
      python -I tools/swtor/analyze_trace.py extract -o <folder outside of the repository>
  ```

<details><summary>The 172 names</summary>

```text
vs_05657b4a569816c4  vs_057358fe1d3777de  vs_076fb0b7d0a13b57  vs_0f791350425c4b37
vs_0fbefce5e72380fe  vs_1072896fb8893b55  vs_128cfb637f17fcf1  vs_13b70a16b8adc2c1
vs_2034a7bbc7d963e6  vs_20d5b8bed199a945  vs_25d6f8a588f82569  vs_27cb1e03fef7f331
vs_280f24696b89014e  vs_2873bbd33eb7bdd1  vs_2e6aead58ad60ad8  vs_316de5767964528c
vs_3aa57d7c13d7035a  vs_409a60f283dd931a  vs_40c48f3fcded52f9  vs_41abdb04db5ac43c
vs_42b25e83275bbee2  vs_46545bebd2eb688c  vs_466cad7f01fc02de  vs_481eb781df0c1851
vs_4eaf5a4fedfe8f56  vs_4fe4ef5a7eae1bb4  vs_5184c7e7b90ba580  vs_51b4329f17835940
vs_545bb9bb0da33874  vs_54f704f2307b0e55  vs_5f60a1ae1c9d67f1  vs_5fbce4c167f4fca4
vs_6033b08293f05d36  vs_60cec396e77e12af  vs_663d02d83a8e0eaa  vs_663d9eaf5c78f34d
vs_698e221a96973ca9  vs_6d2d415b1c0c3382  vs_6e45c697005753ae  vs_6f3a2ea6c8b785f4
vs_755935dcea45e204  vs_75bba4d2fad0e287  vs_78d96edcc0cb8c23  vs_7d97b301c0d1b9ab
vs_7ee17f86b1e93d40  vs_802b7beae8a59003  vs_80b9a6b55f9f573e  vs_82144159ca59220c
vs_850f974aa8b8b03f  vs_85b2ed8969ec5dbb  vs_8818bb4f0fd7788b  vs_88f69f49e2a4f591
vs_8b187477dc7f5447  vs_8ea8695aa82e0ea0  vs_96a874d1457a7b26  vs_9d5f3c533b3e66bb
vs_9d662d0efa0a296b  vs_a5d7c4f6418e8d88  vs_a6ffff1ee9fe322b  vs_a7eca7062ed2ecd2
vs_ac10b9c0df740346  vs_ac4c27338afe6466  vs_ac8e06a82cb56560  vs_b0cbc3ed1b70d1b8
vs_b4cee872f6f6f600  vs_b71913fbbaf3430e  vs_bd5c10e6b25dd519  vs_be3e18e3c8651045
vs_c05850dfe9c3aaf2  vs_c8c92a6b480e080a  vs_caf2a5f4bb51ec23  vs_cc2e306ed7abf4ee
vs_cfc765e9385fe429  vs_ddbe6c8de7f92581  vs_e590e12f421865af  vs_e5a89a5a45316143
vs_e63a93299112f5d3  vs_e900ffe1b612708a  vs_f978433b55ebc940  vs_f98c845224e2b028
vs_f9bbf60f8423bdb3  vs_fd5c2ba3447048de  ps_016a48f0e2ab0992  ps_01730b969d5efa1d
ps_02cf9f8ef37f2a40  ps_0318fa4c64fd26c8  ps_041dee2394a29c99  ps_0b07fd8ee188f176
ps_0d92be266d96c7f0  ps_0e86f4c07880e6d2  ps_10da4dae478748bc  ps_1170e8d926ad8fa1
ps_1172f3357619d71e  ps_1183359ea6008452  ps_1292946292741b54  ps_21d5190cb0d652bb
ps_23632603649cf00b  ps_298f009caa075258  ps_2aa09d7b89a94a29  ps_2c7cc7fd4badb3f8
ps_2ed61b4d9d6d8fda  ps_2f8b435ea7f3de1f  ps_3687181eb5f8d641  ps_3b5a9b1a7331a5ff
ps_45abb494772d9df7  ps_469ca4eb1a9ccb6d  ps_46d60e97e5131041  ps_47c299c1f17b229f
ps_50a26bc7b0c7b691  ps_50d34aee292ab1d0  ps_58f574609ec59579  ps_59602c7383ff891f
ps_599175fca9b5387e  ps_5b2d02dd09b57cc7  ps_5b5dc58ea1b7d298  ps_5b61c798b8ff99ea
ps_5b9e2f299cfe8098  ps_5ee584b5cc0030b3  ps_61cd78c5140edd9a  ps_626c421d4ae1a933
ps_62ba7fccad6e3a7e  ps_6840ccb1d6e3dd23  ps_688ed8d5b74c41b6  ps_70a01b52c9d15130
ps_73503ea4f0de757f  ps_7350698aa8d0de95  ps_7383bbc51048eb47  ps_7c9de3717595ba98
ps_7cba60f6afd24c01  ps_841da736a12e650b  ps_8605ce36e9fbb47e  ps_877c86d8adb97f10
ps_8b858e8c5f5c861c  ps_9193c424e401cd72  ps_93c7f2f652b98f0a  ps_98391252aa643c09
ps_9accbcbfc5d3547a  ps_9bdf2a8d4c93773c  ps_a1e46a274d1b4b26  ps_a744065b4a23f1df
ps_a8c0480a5fecdfa3  ps_af308c5c91a55348  ps_b0bb4ce4b65b9729  ps_b2ae757b448f9159
ps_b2d99f8e0db8f211  ps_b5a2c923611b1c77  ps_b7969c3d400794f9  ps_b8b1df0ab787656f
ps_b933feceb97a47cb  ps_bbfb21219f3a3a83  ps_bc8bf95b916768f0  ps_bd98ed24648f8ee5
ps_c1ad751b1cc9cf3d  ps_c255413d0583d6e4  ps_ce2cfed6535f6f7c  ps_d75ab2728fb25fba
ps_db957b6280ef366c  ps_e34aa5c341a81144  ps_e500ac5f6dda80ea  ps_e715edbac968816d
ps_e859d392aec5d55b  ps_e983b66228fe8759  ps_ea26e2d08f8604b0  ps_eaee354c5906f696
ps_ef9e5fc8027ca971  ps_f0a472d21e9bb654  ps_f3fefbba4c2dfaa4  ps_f524c0342116e7fe
ps_f53d119f7057a9e0  ps_f8d88ada8bf10b91  ps_fc59d0b9fff5fbae  ps_fe7b5f5205faed76
```

</details>

### `if !b0`

All 16 shaders are created in frame 0. **None is used in a draw**, so there are no boolean values to report.
Both places in each of them test `b1` and `b9`; no shader tests `!b0` itself. Upstream's bug, which the port has
fixed, can only be seen where
the game shows an `AnimatedVFX` material, and this session has none.

### Fixed function and transformed vertices

| Draws | Vertex stage | Pixel stage | What |
| --- | --- | --- | --- |
| 3,465 | none | none | loading screens, `FLOAT3 POSITION, D3DCOLOR, FLOAT2 TEXCOORD`, to the back buffer |
| 3,363 | none, transformed vertices | none | FVF `0x104` (`XYZRHW`, `TEX1`), into textures of 256x256 and smaller |
| 14,799 | **bypassed** | SSAO and its two blur passes | 3 in every frame but the first |
| 4,925 | **bypassed** | `ColorLUTRemap` | color grading, 1 per frame |
| 233 | **bypassed** | depth of field, bloom | |

- **Bypassed:** a vertex shader is set (`vs_a4fb8fcda5ebf28c`), but the vertices are `XYZRHW`. Direct3D
  then skips the vertex shader. Upstream does that in `UseProgrammableVS`. If the port gets it wrong,
  ambient occlusion and color grading are gone.
- In the world, 669 of 3,934 frames have fixed-function draws, 5 each, about every seventh frame.
- Texture stages: `MODULATE`, `SELECTARG1` and `DISABLE`, with texture, diffuse and current as arguments.
  `D3DTSS_TEXCOORDINDEX` is only set to its default.
- `D3DRS_LIGHTING` is never set, so it is on for the loading screens. There are no lights and no normals;
  the color comes from `D3DRS_EMISSIVEMATERIALSOURCE` = `COLOR1`. **The lighting path has to work.**
- `SetTransform` sets view, projection and world 0 (14,107 calls).
- **The 12 single passes:** all 6 pixel shaders are created and none is drawn. What the game binds for the
  missing stage is still unknown; transformed vertices are likely, as for the other full-screen passes.

## 3. Formats and resources

### Textures (9,968 created)

| Format | Kind | Usage, pool | Count | |
| --- | --- | --- | --- | --- |
| DXT5 | 2D | 0, `DEFAULT` / `SYSTEMMEM` | 3,898 / 2,980 | nearly all with mips |
| DXT1 | 2D | 0, `DEFAULT` / `SYSTEMMEM` | 1,225 / 1,225 | nearly all with mips |
| A8R8G8B8 | 2D | `DYNAMIC`, `DEFAULT` | 136 | 126 with mips |
| X8R8G8B8 | 2D | 0, `DEFAULT` / `SYSTEMMEM` | 93 / 93 | one level |
| DXT5 | 2D | `DYNAMIC`, `DEFAULT` | 82 | one level |
| A8R8G8B8 | 2D | 0, `DEFAULT` / `SYSTEMMEM` | 50 / 48 | |
| DXT1 | cube | 0, `DEFAULT` / `SYSTEMMEM` | 31 / 31 | mips |
| A8R8G8B8 | 3D | `SYSTEMMEM` 39, `DYNAMIC` `SYSTEMMEM` 3, `DEFAULT` 1 | 43 | 32x32x32, color grading |
| A8R8G8B8 | 2D | `RENDERTARGET`, `DEFAULT` | 23 | one level |
| A8 | 2D | `DEFAULT` 4, `DYNAMIC` `DEFAULT` 2, `SYSTEMMEM` 2 | 8 | one level |
| R32F, D24S8 | 2D | target, `DEFAULT` | 1 each | 8192x4096, shadow map |

- By larger side, both pools: up to 64 pixels 4,752, up to 256 2,937, up to 1024 2,215, up to 2048 50,
  larger 14.
- One `CreateDepthStencilSurface`: `D24S8` 3440x1440 without multisampling. No `CreateRenderTarget` and no
  `CreateOffscreenPlainSurface`.
- **No `D3DPOOL_MANAGED` at all.**
- **No format hack.** The only codes that are not plain numbers are `DXT1` to `DXT5`.
- **BC7:** nothing with BC7 or a `DX10` code reaches Direct3D, neither in a create nor in a query. Whether one
  of the 39 files was loaded in this session is not known.

### What the game asks for

| Query | Asked | Microsoft's answer |
| --- | --- | --- |
| `CheckDeviceFormat`, 2D texture (40 formats) | `DXT1`-`DXT5`, `A8R8G8B8`, `X8R8G8B8`, `R5G6B5`, `X1R5G5B5`, `A1R5G5B5`, `A4R4G4B4`, `A8`, `L8`, `A8L8`, `L16`, `G16R16`, `A2R10G10B10`, `A2B10G10R10`, `A16B16G16R16`, `V8U8`, `V16U16`, `Q8W8V8U8`, `X8L8V8U8` | yes |
| | `R8G8B8`, `A8B8G8R8`, `X8B8G8R8`, `X4R4G4B4`, `R3G3B2`, `A8R3G3B2`, `P8`, `A8P8`, `A4L4`, `L6V5U5`, `A2W10V10U10`, `Q16W16V16U16`, `CxV8U8`, `UYVY`, `YUY2`, `RGBG`, `GRGB` | no |
| the same, cube texture | as above without `DXT2` to `DXT5`; `V8U8` and `X8L8V8U8` | the last two: no |
| the same, volume texture | `A8R8G8B8` / `R8G8B8` | yes / no |
| depth stencil, surface and texture | `D24S8` | yes |
| render target, cube texture | `R32F` | yes |
| `DYNAMIC`, 2D texture | `DXT1`, `DXT3`, `DXT5`, `A8`, `A8R8G8B8` | yes |
| `AUTOGENMIPMAP`, 2D texture | `A8R8G8B8` / `DXT1`, `DXT3`, `DXT5`, `A8` | yes / `D3DOK_NOAUTOGEN` |
| `CheckDepthStencilMatch` | `A8R8G8B8` with `D24S8` | yes |
| `CheckDeviceMultiSampleType`, `A8R8G8B8` and `D24S8`, windowed and not | none, 2, 4, 8 samples | yes, 1 quality level |
| the same, `A8R8G8B8` | 16 samples | no |
| `CheckDeviceType`, `EnumAdapterModes` | `X8R8G8B8` display, `A8R8G8B8` back buffer | yes |

`CheckDeviceFormatConversion`, `GetAvailableTextureMem` and the depth formats other than `D24S8` are never
asked for.

- 164,429 calls are `CheckDeviceFormat`, all but a few by D3DX: 36 to 40 for each texture it loads, up to
  3,920 in one frame. Upstream asks the Vulkan driver every time. **The adapter should cache the answers.**
- D3DX also calls `GetDeviceCaps` (8,806), `GetDirect3D` and `GetDisplayMode` (4,403 each).
- Upstream has a Vulkan format for 11 of the formats that Microsoft's driver refuses here: `A8B8G8R8`,
  `X8B8G8R8`, `X4R4G4B4`, `A4L4`, `L6V5U5`, `A2W10V10U10`, `Q16W16V16U16`, `UYVY`, `YUY2`, `RGBG` and
  `GRGB`. D3DX chooses the texture's format from these answers, so it could choose another one than
  today for a file in such a format. The asset dump has no such files.
- `R8G8B8` must stay unsupported: D3DX then expands it, and upstream has no mapping for it.

Caps that the device returned and that the game's use depends on: `vs_3_0`, `ps_3_0`, 256 vertex shader
constants, 16 streams, 4 render targets, 16384 for textures, 2048 for volumes, 16 for
`MaxAnisotropy`, `D3DDEVCAPS2_STREAMOFFSET`. `D3DDTCAPS_FLOAT16_2` and `FLOAT16_4` are used by most vertex layouts.

### Loading and streaming

- Textures go one way: lock every level of a `SYSTEMMEM` texture with flags 0, then `UpdateTexture` into a new
  `DEFAULT` texture with the same number of levels (4,417 times), then release the source. No `UpdateSurface`.
- `DYNAMIC` textures in `DEFAULT` are locked directly: 675 times a part and 91 times the whole with flags 0, and only 3
  times with `DISCARD`. By format and use they are glyphs and images of the interface.
- The color grading table is a `DYNAMIC` volume in `SYSTEMMEM`, locked with `DISCARD` (247) and `READONLY`
  (487), and copied with `UpdateTexture` 245 times. `NO_DIRTY_UPDATE` and `NOOVERWRITE` never occur.
- **The small copy comes first.** 974 of 4,385 uploads of 2D textures are byte for byte a lower level of a
  larger texture in the session, nearly always its fourth level, as the `.tiny.dds` files are. For 876 of
  them the large texture comes later, after 235 frames for the median (16 to 1,042 from the 10th to the 90th
  percentile). It is a new texture; `SetLOD` is not used.
- 1,034 uploads repeat bytes that were uploaded before.
- In frame 1 the game creates a pool of 930 `DXT5` textures in `DEFAULT` with 4 levels each, 128x128 to 2048x1024, about
  129 MiB. At least 885 `DXT5` textures get no data in the whole session, so clearing new textures at once is
  wasted work here.

| Frames | Textures created | Uploads | Buffers created | MiB locked in textures | Largest frame |
| --- | --- | --- | --- | --- | --- |
| 0 to 999 | 9,132 | 4,198 | 5,552 | 633.8 | 32.1 MiB (frame 0), 22.8 MiB (760) |
| 1000 to 4933 | 836 | 463 | 462 | 89.8 | 11.1 MiB (frame 1792) |

After frame 1000 only 81 of 3,934 frames write texture data. The largest in the world without a loading screen
are 6.6 MiB (2332) and 3.5 MiB (3198).

### Buffers

| Kind | Usage | Count | Locks |
| --- | --- | --- | --- |
| vertex / index | `WRITEONLY`, `DEFAULT` | 1,490 / 1,483 | once, whole, flags 0 |
| vertex / index | `WRITEONLY`, `DYNAMIC`, `DEFAULT` | 1,521 / 1,520 | `DISCARD` only: 4,901 / 715 |

- All indices are 16 bit. Buffers have no FVF.
- The dynamic buffers have 52 sizes from 128 to 960,000 bytes; 2,492 of the 3,041 have at most 1 KiB. They look
  like a pool of the interface.
- A 48,000-byte vertex buffer takes 4,189 of the locks: one `DISCARD` per frame. In the world, the median
  frame writes 960 bytes into buffers. Dynamic buffers are no concern for speed.
- `NOOVERWRITE` is never used.

## 4. States and features

### Used

| Feature | Values | Calls or draws |
| --- | --- | --- |
| Alpha blending | source `ONE`, `SRCALPHA`, `DESTCOLOR`; destination `ZERO`, `ONE`, `SRCCOLOR`, `INVSRCALPHA`; `ADD` and `REVSUBTRACT` | |
| Separate alpha blending | on | 264 `SetRenderState` |
| Alpha test | `GREATEREQUAL`, references 0, 2, 192 | 958 draws |
| Stencil | `LESSEQUAL`, `EQUAL`, `ALWAYS`; `KEEP`, `REPLACE`, `INCR` | interface masks: 565,892 draws |
| Depth bias | -0.000005 with slope 0.1; about 0.00002 to 0.0003 with slope 3.5, another value per shadow map | 2,052,141 `SetRenderState` for each of the two states |
| Scissor | in the light passes, 1,411,060 draws | 788,013 `SetScissorRect` |
| Color writes | 0, 7, 15 | 0 for shadow maps and stencil |
| Instancing | `SetStreamSourceFreq` with `INDEXEDDATA` and `INSTANCEDATA` 1 | 165,128 draws, all interface |
| `StretchRect` | multisampled color to a texture (3 per frame), **multisampled depth** to a `D24S8` surface (1) | 19,732 |
| `DrawPrimitiveUP` | 96 bytes for full-screen passes, up to 5 KiB | 27,733 |
| Depth texture with comparison | `D24S8` 8192x4096 on s2, `LINEAR` | 477,592 draws |
| Texture that is also the target | `ps_9ff099b54553d870` (depth of field), s0 and target 0 | 75 draws |
| Samplers without a texture | 2D and cube, 37 pairs of shader and sampler | 232,781 |
| Viewport depth range | 0 to 1, and 0 to 0 for the interface | 30,814 with 0 to 0 |
| Query | `TIMESTAMPFREQ`, a new one in every frame, `GetData` with `FLUSH`, `S_OK` at once | 4,934 |
| `SetGammaRamp` | identity, once | |

### Never used

Multiple render targets (index 1 to 3 is only set to null, although 355 shaders write `oC1`), `SRGBTEXTURE` and
`SRGBWRITEENABLE`, clip planes, fog (always off), point sprites, `FILLMODE`, alpha to coverage or any other
value in `ADAPTIVETESS_Y` or `POINTSIZE`, `MULTISAMPLEANTIALIAS` (stays on), `MAXMIPLEVEL` other than 0, vertex
textures, N-patches, `DrawIndexedPrimitiveUP`, `ProcessVertices`, state blocks, occlusion and event queries,
`GetRenderTargetData`, `GetFrontBufferData`, `ColorFill`, `SetCursorProperties`, additional swap chains,
palettes, lights, materials.

### Filtering

| Min / mag / mip | Texture | Samples in draws |
| --- | --- | --- |
| `LINEAR` / `LINEAR` / `LINEAR` | with mips | 7,130,906 |
| `LINEAR` / `LINEAR` / `LINEAR` | one level | 11,527,793 |
| `LINEAR` / `LINEAR` / `NONE` | one level | 482,984 |
| `POINT` | one level | 174,886 |

- `D3DSAMP_MAXANISOTROPY` is only ever set to 1 and `D3DTEXF_ANISOTROPIC` never. If the game has an option for
  it, it was off.
- Forcing it is easy to scope: upstream's `d3d9.samplerAnisotropy` applies where the texture has mips, the mip
  filter is on and the min filter is not `POINT`. Those are exactly the first row. Full-screen passes, shadow
  maps and most of the interface have one level and are not touched.
- `MIPMAPLODBIAS` is 0, or -0.75 on one sampler, which accounts for 1,283,197 of the samples.
  Which shaders those are was not looked at.

### Vertex layouts

46 `CreateVertexDeclaration` calls, 44 distinct layouts; 18 are used in draws with shaders, plus FVF `0x104`. Elements:
`FLOAT1` to `FLOAT4`, `D3DCOLOR`, `UBYTE4`, `UBYTE4N`, `SHORT2`, `FLOAT16_2`, `FLOAT16_4`; streams 0 and 1; no method
other than `DEFAULT`. 53 % of the draws use `FLOAT3 POSITION, UBYTE4 NORMAL, UBYTE4 TANGENT, FLOAT16_2 TEXCOORD`
(24 bytes). The interface has positions as `SHORT2`.

## 5. A frame

From frame 1000 on:

| Per frame | Median | 99 % | Most |
| --- | --- | --- | --- |
| Calls | 13,565 | 18,123 | 18,767 |
| Draws | 1,363 | 2,118 | 2,174 |
| Triangles and other primitives | 404,780 | 852,453 | 892,781 |
| Changes of targets between draws | 13 | 23 | 28 |
| `SetRenderTarget` | 161 | 369 | 415 |
| `SetRenderState` | 2,134 | 4,404 | 4,530 |
| `SetTexture` | 1,227 | 2,028 | 2,121 |
| `SetVertexShader` and `SetPixelShader` | 995 | 1,149 | 1,153 |
| `SetVertexShaderConstantF`: calls / registers | 1,875 / 22,781 | 3,464 / 33,266 | 3,544 / 35,598 |
| `SetPixelShaderConstantF`: calls / registers | 399 / 3,617 | 686 / 5,479 | 746 / 5,575 |
| `Set...ConstantB` | 93 | 169 | 173 |

- **Vertex constants:** 23 different ranges, up to c222. The most frequent are 4 registers from c0 (37 %), 4 from
  c4 (24 %) and 3 from c12 (17 %). Bones go to c0 to c99 and c100 to c199 in two calls each. That fits the corpus
  (up to c240). The two wireframe shaders that need c304 are never created successfully.
- **Pixel constants:** up to c81, most calls with one register.
- The game filters its states: under 1 % of `SetRenderState` and `SetTexture` calls and nearly no constant
  uploads are redundant. 45 % of `SetSamplerState`, 26 % of `SetIndices` and 28 % of `SetStreamSource` are.

### Passes

The game renders forward, with one more pass over the scene for each light. In the order of frame 2450:

| | Target | What | Draws |
| --- | --- | --- | --- |
| 1 | 256x256 texture | fixed function, only in some frames | 5 |
| 2 | back buffer 4x | `ZPrepass*`: depth, and depth packed in the color | 133 |
| 3 | | `StretchRect`: resolve the color | |
| 4 | 1340x630 | `SSAOMaterial`, `SSAOBlurMaterial` twice, transformed vertices | 3 |
| 5 | back buffer 4x | `Uber`, `Garment`, `SkinB`, `Eye`, `HairC`, `Atlas*`: base pass | 133 |
| 6 | shadow map | `ShadowMap*`, view 4096x4096, color writes off | 2 to 14 |
| 7 | back buffer 4x | the lit objects again, blended, scissor on | 17 to 238 |
| | | 6 and 7 again for each of 7 lights | |
| 8 | back buffer 4x | `Skydome`, transparent objects, `Particle*` | 74 |
| 9 | | `StretchRect`: resolve depth, then color | |
| 10 | texture 1x | transparent objects and particles again, `AnimatedUV`, `EmissiveOnly` | 9 |
| 11 | back buffer 4x | `ColorLUTRemap`, transformed vertices | 1 |
| 12 | | `StretchRect`: resolve the color | |
| 13 | back buffer 4x | interface, instanced, with stencil masks | 495 |

- **The shadow map wastes work.** It is one 8192x4096 pair of `R32F` and `D24S8`; after the first clear only the left
  half is used. The `R32F` half of the pair, 128 MiB, is never written by a draw (color writes are 0) nor sampled.
- **Depth clears without a draw:** 181,742 clears of that 4096x4096 area, 37 per frame. In the frames looked at, most
  belong to passes that then draw nothing into it (frame 2450: 62 clears, 6 of them before a draw into the shadow map). In all, 144,740 clears
  come after another clear with the same viewport and no draw in between, 27 in the median frame. Upstream carries out each. Dropping
  the repeated ones is an improvement to try; each also switches targets twice.
- **433 draws per frame** go into one 348x69 pixel part of the interface.

### Heavy frames

| Frame | What |
| --- | --- |
| 0 and 1 | all shaders, 9,350 creates; 3,066 buffers and 944 textures in frame 1 |
| 510 | 22 shaders drawn for the first time |
| 558 | 3,920 `CheckDeviceFormat` |
| 740 to 779 | loading into the world, up to 22.8 MiB of textures per frame |
| 1755 to 1800 | second load: 270 buffers in frame 1755, 192 textures in 1788, 11.1 MiB in 1792 |
| 2258 | 6 new pipelines when the `Atlas*` materials appear |

- 123 shaders and 92 pairs are drawn at all, and 179 pipelines, counting vertex layout, targets, blend state, write
  masks, alpha test and boolean constants. From frame 1000 on, 37 new pipelines appear in 21 frames, and 19
  shaders are drawn for the first time.
- **No shader is created during play, so translation is a start-up cost.** Half of the shaders that are drawn are first
  drawn 569 frames or more after they were created. The stutter source is the pipeline at the first draw. Libraries and the
  cache have to cover that; the pairs are known in advance from the manifest.
- Only 92 of 1,755 shaders of the dump are drawn. Compiling pipelines for everything at the start would mostly be
  wasted; translating everything takes 11 s on one thread, so it belongs on workers.

## 6. What DXVK treats specially

### Profile for `swtor.exe`

**There is none** in the upstream version this project ports (`104cf5c7`). From the history of
`src/util/config/config.cpp`:

| Commit | Date | Change |
| --- | --- | --- |
| `bd29fbd9` | 2022-06-13 | adds `d3d9.forceSamplerTypeSpecConstants = True` for `\swtor.exe` |
| `24e04400` | 2024-10-23 | removes it: "Looks fine without since dxvk 2.0" |

The option makes the shader look up at run time whether a sampler is 2D, cube or 3D, for games that bind another
type than the shader declares. In this session, all 19.3 million samples have the declared type or no texture. The
default in `src/d3d9/options.cxx` is `false` and can stay. No other default has to change for the game.

One more commit names the game: `c43618d1` clears the dirty box of a texture for every pool, because the game otherwise
uploaded the whole texture with every lock. The port must keep that when it reaches `d3d9_device.cpp`; the dynamic
textures of the interface with their partial locks are probably the case.

### Special cases

| Case in DXVK | This session |
| --- | --- |
| Transformed vertices bypass the vertex shader | **needed**, every frame |
| Fixed-function shaders, lighting with material sources | **needed** |
| `StretchRect` of depth, with resolve; only outside of a scene | **needed**; the game calls it outside, whole surface |
| `StretchRect` of multisampled color | **needed**; 2 of 3 per frame inside of a scene |
| `D24S8` as a texture compares (`Dref`) | **needed** |
| Rendering to a bound texture (hazard tracking, feedback loop) | **needed**, depth of field |
| Samplers without a texture read as a constant | **needed** |
| `UpdateTexture` with volumes and dirty boxes | **needed** |
| `D3DLOCK_DISCARD` on dynamic buffers | **needed** |
| Partial clears by viewport | **needed** |
| Skipping targets whose write mask is 0 | useful for the shadow map |
| `TIMESTAMPFREQ` query | **needed**, answered at once |
| `D3DERR_INVALIDCALL` for vertex shaders with more than 256 constants | **needed** to match |
| Alpha to coverage, `RESZ`, `NVDB`, `NULL`, `INTZ`, `DF16`/`DF24`, `ATI1`/`ATI2`, `CENT`, SSAA | not used |
| sRGB, fog, clip planes, point sprites, state blocks, read-backs, occlusion queries | not used |
| Managed textures, device loss, `Reset` | not used |

## Anti-aliasing and filtering

- The scene is drawn into a 4x back buffer, so geometry edges are covered by the game itself.
- **Cut-outs are not.** The game does them with `texkill` in the shader (1,383 of its 1,543 pixel shaders), only 958 of 5.2 million
  draws use the alpha test, and it never asks for alpha to coverage. `texkill` works per pixel, so those edges
  have no anti-aliasing. Candidates are sample shading for these draws (`d3d9.forceSampleRateShading` does it for
  everything) or turning `texkill` into coverage in the translator.
- The interface and all full-screen passes also go to the 4x back buffer. Forced sample shading would hit them,
  40 % of the draws, for nothing. It has to be chosen per draw: the interface has its own set of shaders.
- Transparent objects and particles are drawn once more at 1x after the resolve. MSAA cannot help there.
- The game resolves and reads depth and color by itself. A higher sample count forced from outside must keep
  `StretchRect` of depth working and must match in color and depth.
- Anisotropic filtering: 16x can be the default. The game never sets it and nothing in the session speaks against it.

## Decisions this settles

- **Software vertex processing:** not needed. It stays dropped.
- **`if !b`:** does not matter in this session: created, never drawn. It is fixed, but nothing here proves or
  disproves how visible the bug was.
- **Fixed-function pipeline:** used, with lighting. It has to be ported, transformed vertices included.
- **The dump is what the game uses:** all 1,755 shaders, bit for bit. But it is not complete: 172 are missing.
- **Dropped features that the game uses:** none.
- **Config defaults:** no profile option has to become a default.
- **Format hacks:** none is needed by this game on this machine.
- **BC7:** no support needed in the Direct3D 9 format table.
- **Small copies:** confirmed, uploaded first and replaced later by a new texture.
- **When shaders are created:** all at the start. The cache is about pipelines.
- **Threads:** one thread for the device.
- **End-to-end test:** possible. The trace replays, with small differences between two runs.

## Still unknown

- Values of the booleans of the `AnimatedVFX` shaders, and whether such an effect with distortion or a third layer is common.
- What is bound for the 12 single passes (`ForceGhost`, `GaussianBlur`, `GaussianEdgeBlur`).
- `Reset`, full screen, loss of focus, a change of resolution: no such event was captured.
- Whether another graphics setting asks for `D3DTEXF_ANISOTROPIC`, other formats, more render targets (355 shaders write `oC1`)
  or a real bloom pass.
- Whether another GPU vendor makes the game ask for vendor formats. It reads the adapter identifier.
- How the 39 BC7 maps are loaded.
- Times. The trace has none, so it says where work piles up, not where the game stutters.
- What a crowded place looks like: this session has at most 2,174 draws per frame.

A second capture should have combat with many effects and several players, stealth or Force abilities, the map
opened, one change of graphics options (anisotropic filtering, bloom, anti-aliasing off), one switch to full screen
and back, and one change of resolution.

# Second capture

`apitrace/swtor.1.trace`, recorded and counted on 2026-12-26: 15,921,424,588 bytes, 305,327,960 calls, 12,796 frames.
Same game, machine and rules: **do not share it**, its header has the login token too. Stock game on Microsoft's
Direct3D 9. The trace does not say what the owner clicked; options are inferred from the calls.

```sh
apitrace pickle apitrace/swtor.1.trace | python -I tools/swtor/analyze_trace.py collect -o <out>/second.json \
    --every 500 --extract swtor_shader_dump/shaders_trace2      # 23 to 30 minutes
python -I tools/swtor/analyze_trace.py report <out>/second.json --section events     # resets and rare calls
python -I tools/swtor/analyze_trace.py compare <out>/first.json <out>/second.json    # what is new
```

## What is new, in short

- **14 `Reset`**, all `D3D_OK`, two of them to exclusive full screen. The device is never lost.
- **Two render targets** at once, for bloom.
- **Anisotropic filtering**, 16x, from the 8th reset (frame 4748) to the end.
- `NOOVERWRITE` locks, `DXT3` and `A4R4G4B4` textures, a back buffer without multisampling, instanced vegetation.
- `CreateTexture` calls that Microsoft refuses.
- **No new shader.** The same 1,927 are created, none after frame 1; `shaders_trace2` stays empty.
- The only new methods are `Reset` and `TestCooperativeLevel`. No new question about the graphics card, so
  `tests/d3d9/interface_queries.hxx` is complete for this session too.

Still never used: `Ex`, additional swap chains, `GetSwapChain`, cursor calls, `GetFrontBufferData`, `GetRenderTargetData`,
`ColorFill`, `UpdateSurface`, state blocks, clip planes, occlusion and event queries, `ProcessVertices`, software vertex
processing, the managed pool, `DrawIndexedPrimitiveUP`, vertex textures, sRGB states, 32-bit indices, format hacks. The one
device is created as before.

## Resets

Same in all: `A8R8G8B8`, 1 back buffer, quality 0, `DISCARD`, automatic `D24S8`, flags 0, `INTERVAL_IMMEDIATE`, the same window.
`CreateDevice` was 3440x1440, 4x, windowed.

| | Frame | Call | Size | Samples | Mode | Hz | What else changes in the calls |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | 2470 | 51063498 | 3440x1440 | 4 | **full screen** | 180 | |
| 2 | 2786 | 58480119 | 2560x1080 | 4 | **full screen** | 60 | occlusion targets 1120x540 |
| 3 | 3050 | 64749761 | 2560x1080 | 4 | windowed | 0 | |
| 4 | 3482 | 75754978 | 2560x1080 | 4 | windowed | 0 | nothing: even the textures created next are the same in number, size and format |
| 5 | 3922 | 87034884 | 3440x1440 | 4 | windowed | 0 | |
| 6 | 4252 | 94632587 | 3440x1440 | 4 | windowed | 0 | bloom on |
| 7 | 4592 | 102767324 | 3440x1440 | 4 | windowed | 0 | nothing found; small differences in what is streamed |
| 8 | 4748 | 106613595 | 3440x1440 | 4 | windowed | 0 | anisotropic filtering on |
| 9 | 5488 | 125538526 | 3440x1440 | **0** | windowed | 0 | anti-aliasing High to Medium: no samples, FXAA |
| 10 | 5920 | 136437166 | 3440x1440 | 0 | windowed | 0 | anti-aliasing Medium to Off: no FXAA any more |
| 11 | 6300 | 145970831 | 3440x1440 | 0 | windowed | 0 | ambient occlusion off |
| 12 | 6876 | 160672038 | 3440x1440 | 4 | windowed | 0 | anti-aliasing Off to Very High: 4 samples and FXAA |
| 13 | 7438 | 175147891 | 3440x1440 | 4 | windowed | 0 | no depth of field targets any more |
| 14 | 8540 | 203681777 | 3440x1440 | 4 | windowed | 0 | bloom off, ambient occlusion and depth of field targets back |

- **The game resets the device for every change of an option**, not only for the size.
- **Around each one:** `SetGammaRamp` (identity) in the frame before; `SetRenderTarget(1 to 3, null)`; release of everything;
  one `TestCooperativeLevel`, `D3D_OK`; `Reset`; `GetRenderTarget(0)`, `GetDepthStencilSurface`; then the targets, tables and
  buffers are created again. There is no `CheckDeviceType` or display mode query around a reset. The modes are
  listed once more in frame 2231, long before the first one.
- **Nothing is alive at the `Reset`:** no texture of any pool, no buffer, no query, no surface; also not the back buffer and the automatic
  depth buffer. Shaders and vertex declarations stay and are used again.
- The game relies on the state of a new device afterwards: it sets its states again.
- `Present` returns `D3D_OK` 12,796 times. Losing the focus in full screen mode was not captured.
- **One reset frame** releases 5,663 to 6,259 textures and 6,547 to 12,330 buffers, then creates 1,776 to 2,011 textures and 7,724 to 8,003
  buffers and writes 127 to 136 MiB into textures: 71,583 to 76,862 calls. The next 30 frames create about 2,500 more textures with about 130 MiB.

## Anisotropic filtering

The first `MINFILTER` = `ANISOTROPIC` is in frame 4747, on sampler 0, for the last frame before the 8th reset. From frame 4748 on, the game sets
`MAXANISOTROPY` 16 on all 16 samplers once per frame, and it stays on until the end.

| `SetSamplerState` | Before reset 8 | After it |
| --- | --- | --- |
| `MINFILTER` `ANISOTROPIC` / `LINEAR` / `POINT` | 4 / 94,828 / 31,976 | 191,254 / 33,581 / 58,998 |
| `MAGFILTER` `ANISOTROPIC` / `LINEAR` / `POINT` | 0 / 94,832 / 31,976 | 0 / 177,594 / 58,998 |
| `MIPFILTER` `LINEAR` / `POINT` / `NONE` | 105,550 / 31,976 / 26,503 | 203,716 / 58,998 / 52,759 |
| `MAXANISOTROPY` 1 / 16 | 75,952 / 16 | 0 / 128,768 |
| `MIPMAPLODBIAS` 0 / -0.75 | 75,968 / 4,747 | 128,768 / 8,048 |
| `MAXMIPLEVEL` 0 | 65,043 | 124,828 |

- No other value occurs. The 16 of `MAXANISOTROPY` before are of the reset's own frame.
- `ANISOTROPIC` is set on all 16 samplers. `LINEAR` stays in use as `MINFILTER` on samplers 0, 1, 2 and 9.
- **The bias of -0.75** is only on sampler 0 and only for the interface and fixed-function draws, whose textures have one level but for 236
  samples. It has practically no effect.

Draws after reset 8 (24,018,064). "Asks" means that at least one bound texture has `ANISOTROPIC` and more than 1. "Gets" means that this texture
also has mips, which is what the port needs to filter it anisotropically.

| Draws | All | With a texture | Asks | With mips | Gets |
| --- | --- | --- | --- | --- | --- |
| Depth prepass | 6,037,127 | 3,881,884 | 100 % | 541,606 | 100 % |
| **Shadow map** | 4,963,336 | 1,683,838 | **0 %** | 1,625,883 | **0 %** |
| Interface | 4,605,357 | 2,866,201 | 99.9 % | 110 | 100 % |
| Objects (`Uber` and similar, buildings and ground too) | 4,350,506 | 4,350,506 | 100 % | 4,233,455 | 100 % |
| Grass, vegetation | 3,333,396 | 3,333,396 | 99.9 % | 3,185,756 | 100 % |
| Characters (`Garment`, `SkinB`, `Creature`, `Atlas*`, ...) | 310,430 | 310,430 | 100 % | 308,959 | 100 % |
| Particles and other effects | 235,601 | 235,594 | 99.95 % | 201,943 | 100 % |
| Projections | 107,995 | 107,995 | 100 % | 98,967 | 100 % |
| Full-screen passes | 43,898 | 43,898 | 99.9 % | 0 | - |
| Water | 8,461 | 8,461 | 99.9 % | 8,454 | 100 % |
| The rest | 21,957 | 21,957 | | 11,974 | 100 % |
| **All** | **24,018,064** | **16,844,160** | **90.0 %** | **10,217,107** | **84.1 %** |

- **With mips, everything but the shadow map is anisotropic.** The 1,625,883 draws (15.9 % of those with mips) that stay trilinear are the cut-outs
  drawn into the shadow map, on samplers 0 and 1. No draw mixes both kinds among its textures with mips.
- Of all textured draws, 51.0 % have a texture that gets it, 10.0 % ask for none, and the rest ask for it on textures with one level only.
- By target: every textured draw to the 4x back buffer or to the scene textures asks, except in the frames of the resets, where
  `MAXANISOTROPY` is still 1.
- The game also asks for it where it makes no sense: on the shadow map (`D24S8` with comparison), screen-size textures and the interface.
- **The port:** `makeSamplerKey` in `src/d3d9/device_bind.cxx`. `ANISOTROPIC` becomes `VK_FILTER_LINEAR`; with mips, `MIPFILTER` other than `NONE` and
  `MINFILTER` `ANISOTROPIC`, `MAXANISOTROPY` becomes `maxAnisotropy` (at most 16, `anisotropyEnable` on). The bias and `MAXMIPLEVEL` are used in
  the same branch. Textures with one level get it too since 2026-12-26, as with Microsoft's. `bindTexture` marks the sampler again if a texture with mips
  replaces one without. So the option of the game works, and the shadow map, full-screen passes and interface cost nothing.
- `d3d9.samplerAnisotropy` replaces the value wherever `MINFILTER` is not `POINT`. It would also filter the cut-outs in the shadow map.

## Bloom, anti-aliasing off

- **Bloom:** particles, water, `EmissiveOnly`, `OpacityFade` and `ColorTex` are drawn with a second target: two textures `A8R8G8B8` of the screen's size,
  with the resolved depth. The mask of target 0 is 7 or **0**, the one of target 1 always 7; both blend alike. Then
  `BloomBlurPass` 3 times (720x360, 360x180, 180x90) and `BloomComposite` twice, all with transformed vertices. `BloomComposite` replaces
  `ColorLUTRemap`. 102,545 draws have two targets.
- **Without anti-aliasing** the scene goes to a texture of the screen's size with the automatic depth buffer. There is no
  `CreateDepthStencilSurface`, no resolve of depth, and one `StretchRect` per frame, back buffer to texture of the same size.
- After reset 14 `ColorLUTRemap` is another shader (`ps_f1e71c5e044b1896`, before `ps_561770665d95a73f`): the one with FXAA, see
  "Anti-aliasing levels".

## Other new things

| What | Numbers |
| --- | --- |
| **`DXT5` 83x84, `DYNAMIC`** | 138 `CreateTexture`, all refused with `D3DERR_INVALIDCALL`; only after resets, in pairs where looked at. The game goes on without the texture |
| **2D texture on a 3D sampler** | `Water`, s8: 12,517 draws from frame 1020 on, with `DXT1` and `DXT5` of 4x4 and 16x16. Not in a branch, so the value is used |
| **2D texture on a cube sampler** | two `Garment` shaders, s5: 465 draws from frame 1782 on, `DXT1` 16x16 |
| `NOOVERWRITE` | 19,745 locks of parts, vertex buffer 18,432 and index buffer 6,144 bytes, interleaved with `DISCARD` |
| Dynamic buffers with flags 0 | 60, whole, once each |
| Textures | `DXT3` with mips (30), `A4R4G4B4` 128x128 and 256x256 (42, only after resets) |
| Instancing | 11,280,934 draws. Vegetation and its depth pass: median 52 instances, up to 422, in a sample of a few frames; interface up to 19 |
| `FILLMODE` `WIREFRAME` | set 20,760 times, and set back before the next draw in the calls looked at |
| Depth bias | 8 pairs for shadow maps: 0.0000013 to 0.0000116 with slope 3.0625 to 7.875 |
| `DrawPrimitiveUP` | up to 75 KiB |
| Constants | vertex up to c222, pixel up to c128 (before: c81), boolean b0 to b12 |
| Texture that is also the target | as before, 1,248 draws of the depth of field |
| Target smaller than the depth buffer, or 64x64 at 1x with a 4x depth buffer | the latter only without depth and stencil test |

### `if !b`

3 of the 16 shaders are drawn, 65,907 times: `ps_8b8f346f92574712` (43,470), `ps_6e4941b5bb661177` (20,538), `ps_bc8adc9b09b49aed` (1,899).
Constants in all draws: b12 = 1, b5 = 0 or 1, all others 0. `!b1` is inside of `if b0` and `!b9` inside of `if b8`, so **neither is reached**. The port
applies the `!` since 2026-12-26, and this session does not show the difference. Effects with a distortion texture (b0) or a third layer (b8) did not occur.

## Load

| Per frame | First, from frame 1000: median / 99 % / most | Second, all frames |
| --- | --- | --- |
| Calls | 13,565 / 18,123 / 18,767 | 26,469 / 48,442 / 76,862 |
| Draws | 1,363 / 2,118 / 2,174 | 3,175 / 6,407 / **7,164** (frame 9489) |
| Primitives, one instance each | 404,780 / 852,453 / 892,781 | 2,875,780 / 9,012,915 / 9,828,351 |
| Instanced draws | 40 / 44 / 45 | 1,153 / 1,853 / 1,941 |
| Clears | 42 / 94 / 106 | 8 / 45 / 45 |
| `SetRenderState` | 2,134 / 4,404 / 4,530 | 1,467 / 2,536 / 2,723 |
| Vertex constants, registers | 22,781 / 33,266 / 35,598 | 44,514 / 107,810 / 118,241 |
| Pixel constants, registers | 3,617 / 5,479 / 5,575 | 3,007 / 5,831 / 6,509 |
| `CheckDeviceFormat` | | 0 / 3,492 / 3,928, 2,035,727 in all |

- **Streaming:** in the world (frames 1100 to 11159, without the 40 frames from each reset on), 2,756 of 9,500 frames write texture data, 522 at least 4 MiB; the largest
  29.6 MiB (4094), 28.4 (4413), 27.3 (8686), 24.4 (2979).
- **Pipelines:** 188 pairs and 1,235 pipelines, 99 pairs more than in the first capture. From frame 1020 on, 1,147 pipelines appear in 243 frames, 61 at
  once at most (2810). Every change of the sample count or of the targets makes new ones.
- **Shaders drawn:** 75 vertex and 152 pixel shaders; 230 in both captures together.
- One device thread again; `IDirect3D9` is used on three.

## The port

The whole trace replays, see "Second capture" in `docs/D3D9_HANDOFF.md`. "Test" is what exists in `tests/`.

| What | State |
| --- | --- |
| `Reset` with everything released | done, tested, also with thousands of objects released and created in one frame (`real_d3d9_session_test`) |
| Exclusive full screen, with a change of the display mode | done; tested with a stand-in for the window system only, never on a real display |
| Two targets, mask 0 on the first | done (`bindFramebuffer`, `bindBlendState`); `real_d3d9_session_test` compares the pixels of both |
| Anisotropic filtering | done, as Microsoft's since 2026-12-26, see "Anisotropic filtering" in `docs/D3D9_HANDOFF.md`; `real_d3d9_anisotropy_test` |
| 2D texture on a 3D or cube sampler | reads 0 in all channels, alpha too, **as Microsoft's** (measured, see "Textures of another type"). `real_d3d9_session_test` |
| `DXT5` 83x84 | refused in the same way (`isExtentAllowed` in `common_texture.cxx`) |
| `NOOVERWRITE`, instancing, `DXT3`, `A4R4G4B4`, large `DrawPrimitiveUP`, no multisampling | done |
| `if !b` | done (`Converter::loadCondition`), tested with pixels; not reached in this session |

## Unknown after the second capture

- Losing the focus in full screen mode, `D3DERR_DEVICELOST`, and two monitors.
- Which options resets 4 and 7 belong to. Around both, the shaders, targets, shadow map, instanced draws and states are the same. Ruled out for 4,
  because the same textures are created: `TextureQuality`, `AtlasQuality`. Ruled out for both: size, anti-aliasing, bloom, ambient occlusion, depth
  of field, `TextureAnisotropy`, `ShaderSet`. Left are options that do not show in the calls, such as the kind of window or the character limit.
- Whether resets 11, 13 and 14 each changed more than one option.
- Whether the 12 passes without a vertex shader that were never drawn (`ForceGhost`, `GaussianBlur`, `GaussianEdgeBlur`) are used at all.
- Times, as before.

## Textures of another type

Measured on 2026-12-26 with a small program that ran on the system's `d3d9.dll` (RTX 4080, driver 621.47) and on ours: `ps_3_0`, sampler s8,
eight coordinates, 2D textures `A8R8G8B8` 4x4 and `DXT1` 16x16. Every value is the same with both.

| Sampler in the shader | Bound: its own type | Bound: another type | Nothing bound |
| --- | --- | --- | --- |
| 2D, 3D or cube | the texture | 0, 0, 0, **alpha 0** | 0, 0, 0, **alpha 1** |

So the water and garment draws of the second capture get 0 in all four channels.

# Anti-aliasing levels

`apitrace/swtor.AA.High.trace` (`AntiAliasingLevel` = 3, 1,345 frames, 19,784,287 calls) and `apitrace/swtor.AA.Very.High.trace` (= 4, 5,834 frames,
68,929,222 calls), recorded on 2026-12-26, each started with the setting in the file. **Do not share them** either.

**Very High is High plus FXAA in the last full-screen pass.** Nothing else differs in the calls.

| Level | Back buffer and depth | FXAA | Seen in |
| --- | --- | --- | --- |
| Off, 0 | no samples | no | second capture, frames 5920 to 6875 (level inferred) |
| Medium, 2 | no samples | yes | `swtor.AA.Medium.trace` from frame 1594 on (4,540 frames; 4 samples and FXAA before); second capture, frames 5488 to 5919 |
| High, 3 | 4 samples | no | its own capture; the first capture; second capture up to frame 5487 |
| Very High, 4 | 4 samples | yes | its own capture; second capture from frame 6876 on |

- FXAA is not a pass of its own. The composite pass has a second version of its pixel shader, with the parameters `fxaaQualitySubpix`,
  `fxaaQualityEdgeThreshold` and `fxaaQualityEdgeThresholdMin`:

  | Pass | Without | With FXAA |
  | --- | --- | --- |
  | `BloomComposite`, bloom on | `ps_51e1b67fb2625247`, first frames `ps_02ac19f78e326422` | `ps_1b9c2243edd41477`, first frames `ps_b7fe196c0f5af2f3` |
  | `ColorLUTRemap`, bloom off | `ps_561770665d95a73f` | `ps_f1e71c5e044b1896`, first frame `ps_ece647fc261ce4cb` |

  8 shaders of the dump have it. It works on the resolved picture before the color table, once per frame, before the interface is drawn.
- The values are those that FXAA 3.11 suggests: 0.75, 0.166 and 0.0833. The shader looks at 4 steps along an edge (1, 1.5, 2, 4 and at last 12 pixels).
  The only other difference of a frame is the constants of that pass, 126 registers and not 116.
- **The same in both:** device creation (`MultiSampleType` 4, quality 0), all targets and depth buffers with their sizes and samples, 4 `StretchRect` per
  frame with the same formats and sizes, sampler states, and every render state with its set of values. No `Reset`.
- **No alpha to coverage and no supersampling:** `D3DRS_ADAPTIVETESS_Y`, `D3DRS_POINTSIZE`, `D3DRS_MULTISAMPLEANTIALIAS` and `D3DRS_MULTISAMPLEMASK` are
  never set. `ALPHAREF` has the same four values in both, 0, 1, 2 and 192.
- Every other pair of shaders that only one capture has belongs to an object that was in view (5 and 10 pairs, materials such as `Uber`, `Creature`, `Projection`).

**The port:** handled. The shaders with FXAA are ordinary `ps_3_0`, are in the corpus, and need no state that the port does not have. Seen running: the second
capture draws them from frame 5488 on, and both captures replay with the port without an error; frames of the world agree with Microsoft's
as those without FXAA do (`docs/D3D9_HANDOFF.md`, "Second capture").

# Captures for benchmarks

Two short captures that the owner recorded on 2026-12-26 for measuring; results are in "Benchmark captures" in `docs/D3D9_HANDOFF.md`. **Do not share them** either.
Counted with `collect` (528 and 318 s) and `compare` against the second capture. Same game, size (3440x1440), 4x, bloom, 16x anisotropic filtering, one `CreateDevice` as before.

| | `swtor.Korriban.Fight.trace` | `swtor.Fleet.trace` |
| --- | --- | --- |
| Bytes, calls, frames | 3,846,137,022; 127,237,867; 6,890 | 3,574,866,174; 64,293,611; 3,704 |
| First frame with the 3D world; world complete | 772; **800** | 858; **960** |
| World, calls per frame: median / 99 % / most | 19,814 / 33,821 / 35,842 | 21,299 / 39,067 / 41,106 |
| World, draws | 2,425 / 4,042 / 4,299, mean 2,541 | 2,519 / 4,598 / 4,668, mean 2,634 |
| World, instanced draws | 547 / 1,281 / 1,343 | 79 / 100 / 100 |
| World, primitives, one instance each | 1,088,870 / 1,780,739 / 1,850,035 | 1,998,706 / 6,470,958 / 6,755,333 |
| World, `SetRenderState` | 1,718 / 2,540 / 2,678 | 2,391 / 3,894 / 3,968 |
| World, vertex constant registers | 45,006 / 59,313 / 60,657 | **62,087 / 171,976 / 174,114** |
| World, pixel constant registers | 2,819 / 4,954 / 5,236 | 6,608 / 10,474 / 10,756 |
| World, texture data written | 186 MiB | 717 MiB |
| `Reset` | none | none |
| Shaders created; drawn; drawn in neither the first nor the second capture | 1,927; 170; 5 | 1,927; 172; 9 |
| Pairs of shaders; pipelines | 128; 336 | 146; 499 |

- **No new method, format or shader.** The same calls fail as before: `CheckDeviceFormat`, `CheckDeviceMultiSampleType` and 4 `CreateVertexShader` (two shaders, `D3DERR_INVALIDCALL`).
- The fight has its most expensive frames at the start (4,000 draws in frames 800 to 1000) and gets lighter toward the end (1,700); the fleet is heaviest from frame 3200 on.
- **`if !b` is reached for the first time**, in the fleet: `ps_693fc80b27eba8c9` (`AnimatedVFX`), 39,008 draws from frame 858 on, 38,692 of them with b0 = 1 and b1 = 0, and its `!b1` is
  inside of `if b0`. This corrects "neither is reached" of the second capture for the game as a whole. `!b9` is still not reached.
- New values of known kinds only: depth biases for shadow maps from 0.0000027 to 0.00019, render targets of 32x32, 32x64 and 64x32 (fleet, frames 2203, 2315 and 3329), `DrawPrimitiveUP` sizes,
  empty texture stages s4, s5 and s10.
