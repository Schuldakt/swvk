# What limits texture detail on the Direct3D 9 path

A read-only probe, 2026-12-26. It asks why the game's experimental DX12 client looks more detailed than the
Direct3D 9 client, and what our DLL can do about it. Sources: `apitrace/swtor.trace` (first capture, 4,934 frames,
3440x1440), `swtor_assets_dump/`, `swtor_shader_dump/` and the port's source. This file has only counts,
sizes, formats and API values.

**Updated 2026-12-29.** The owner confirmed that all captures in `apitrace/` were recorded with "Character Texture Atlasing" on
High (`AtlasQuality = 0`). `swtor.Fleet.trace` and `swtor.Korriban.Fight.trace` were then checked for the large atlases, which the first
capture never filled: the fleet uses them, for a few characters. See "The large atlases in the other captures" in section 1.

"Measured" is counted from those sources. "Inferred" is a conclusion from them. "Public" is from the web.

## Answer in short

- **Textures of the world are not reduced.** Every scene texture whose small copy was drawn also had its full version
  loaded, at the size of the file, with all its mips.
- **Most characters drawn through the texture atlas are reduced, by a lot, even with "Character Texture Atlasing" on High.** The game
  makes two sizes of atlas: 512x256 for a body and 256x256 for a head, and one 4 times as wide and high. There are 150 small sets and only
  5 large ones. The large ones stayed empty in this capture and in the fight on Korriban. In the fleet, 4 bodies and 3 heads got one, and
  about 1 % of the atlas draws used them. The characters that do not use an atlas have heads of 1024x1024 and 2048x2048. This is the best
  candidate for the difference in skin detail, and a choice of the game, not of Direct3D 9.
- **There is no anisotropic filtering.** Every material texture, normal and gloss maps included, is sampled trilinear. This is
  the best candidate for flat-looking floors and walls, and our DLL can change it today with one option.
- **No answer of the DLL was found to hold the game back.** It never asks for the available texture memory, and it uses no
  format as a fallback for another.
- **The shaders are already of the best tier.** No `minspec_` shader was drawn.

Whether the DX12 client does these things differently has not been measured.

## 1. Resolution used and available

### Method

For each 2D texture in `DEFAULT` that is not a render target and got data, the first level of at most 64 pixels was
compared by SHA-1 with the levels of that size of all 317,513 `.dds` files. Then the largest level was compared too. A match
is therefore equal in both levels.

| | Textures |
| --- | --- |
| Matched to a file | 4,392 |
| Not matched | 87: 45 character atlases, 42 others, mostly tiny |

### Size of the texture against the full file

"Full file" is `<name>.dds`, also when the match is `<name>.tiny.dds`.

| Class, by suffix | 1/1 | 1/4 | 1/8 | 1/16 | 1/32 |
| --- | --- | --- | --- | --- | --- |
| scene, diffuse `_d` | 364 | 1 | 898 | 5 | 0 |
| scene, normal `_n` | 330 | 1 | 837 | 3 | 0 |
| scene, gloss `_s` | 359 | 3 | 747 | 66 | 2 |
| scene, palette and mask `_h`, `_m` | 46 | 0 | 20 | 0 | 0 |
| scene, all others | 469 | 3 | 92 | 2 | 1 |
| interface and maps | 140 | 0 | 0 | 0 | 0 |
| **all** | **1,708** | 8 | 2,594 | 76 | 3 |

3 more normal maps match a small copy that is larger than its full file, and are not in the table.

- **No texture is at 1/2**, and all but 4 of the 2,681 reduced ones match a `.tiny.dds` file. So
  the game does not drop top levels; it loads either the whole file or the small copy.
- The largest textures it created from files are 4096x4096: 4 of them, plus 14 of 2048. The
  dump has 5,680 scene files of 2048 and 83 of 4096. None is larger, so there is no sign of a size limit.

### Small copies

| Of 1,960 scene files whose small copy was loaded | |
| --- | --- |
| Full version arrived in the session | 934 |
| Full version never arrived | 1,026 |
| ... and the small copy was sampled in a draw | **0** |
| Small copy was sampled in a draw | 192; the full version arrived for all of them |

- Delay from the small copy to the full one: 203 frames for the median, 1,044 for the 90th percentile.
- 0.8 % of the samples of diffuse maps in draws use a small copy (16,937 of 2,239,590). Most of them are at loading: 14
  small textures were still drawn after frame 1000. The longest was in use over a span of 476 frames.

So the streaming works. It is visible for a moment, not a lasting loss of detail.

### Sizes that are drawn

| Material, texture | Largest side, by draws |
| --- | --- |
| `Uber` diffuse and normal (2,072,332 draws, light passes included) | 512: 71 %, 1024: 21 %, 256: 6 %, 4096: 0.6 % |
| `Uber` gloss | 256: 72 %, 512: 21 %, 128: 6 % |
| `Garment` diffuse and normal (52,157) | 512: 60 %, 1024: 20 %, 256: 20 % |
| `SkinB` diffuse / normal (20,954) | 1024 / 1024 and 2048 |
| **`AtlasBody`** diffuse, normal / gloss (8,058) | **512x256** / 256x128 |
| **`AtlasHead`** diffuse, normal / gloss (5,388) | **256x256** / 128x128 |

For the world, the files themselves are the limit: most are 512, and the gloss maps have half the side of the others.

### The character atlas

In frame 1 the game creates 930 `DXT5` textures with 4 levels. The sizes fall into two groups:

| | Body diffuse and normal | Head diffuse and normal | Body gloss | Head gloss | Sets | Filled with data |
| --- | --- | --- | --- | --- | --- | --- |
| Large | 10 of 2048x1024 | 10 of 1024x1024 | 5 of 1024x512 | 5 of 512x512 | 5 | **none** |
| Small | 300 of 512x256 | 300 of 256x256 | 150 of 256x128 | 150 of 128x128 | 150 | 45 textures: 7 bodies, 8 heads |

- 36 of the 45 were drawn, from frame 2258 to the end. Each of them got its data once, by `UpdateTexture`, 2 to 763 frames
  before its first draw. No large one replaced any.
- That the pools are for diffuse, normal and gloss maps is read from the samplers of the 36, and from the counts.
- The large set has 16 times the texels of the small one.
- The game's own code puts them together. No file in the dump equals one.
- The atlas shaders have no samplers for the maps `SkinB` uses for age, complexion, face paint and wrinkles. The first
  three may be baked into the atlas. The animated wrinkles are missing.
- The atlas has 4 levels, not a full chain, so it shimmers more at a distance.
- `Garment`, `SkinB`, `HairC` and `Eye` (93,933 draws) are drawn without an atlas, from frame 569 on. Inferred: this
  is the player's own character, or the few that the game treats as important.
- The option "Character Texture Atlasing" was on High. So it does not decide alone that a character gets the small size.

#### The large atlases in the other captures

Counted on 2026-12-29 with `analyze_trace.py fills`, which follows every way to write a texture (`UpdateTexture`, `UpdateSurface`,
`StretchRect`, `ColorFill`, locks, render targets). For the first capture it gives the same numbers as the table above. All three captures
were on High and create the same 930 textures in frame 1, all `DXT5` with 4 levels in `DEFAULT`.

| Filled with data, of those created | First capture | `swtor.Korriban.Fight.trace` | `swtor.Fleet.trace` |
| --- | --- | --- | --- |
| Large body, diffuse and normal, 2048x1024 | 0 of 10 | 0 of 10 | **8 of 10** |
| Large body, gloss, 1024x512 | 0 of 5 | 0 of 5 | **4 of 5** |
| Large head, diffuse and normal, 1024x1024 | 0 of 10 | 0 of 10 | **6 of 10** |
| Large head, gloss, 512x512 | 0 of 5 | 0 of 5 | **3 of 5** |
| Small body, 512x256 / 256x128 | 14 of 300 / 7 of 150 | 42 / 21 | 258 / 129 |
| Small head, 256x256 / 128x128 | 16 of 300 / 8 of 150 | 130 / 65 | 212 / 106 |
| `AtlasBody` draws: large / small | 0 / 8,058 | 0 / 6,348 | 1,548 / 135,139 |
| `AtlasHead` draws: large / small | 0 / 5,388 | 0 / 6,216 | 1,140 / 79,288 |

- **Yes, the large atlases are used, but rarely.** In the fleet they hold 4 bodies and 3 heads, against 129 and 106 small ones: 1.1 % of the
  draws of bodies and 1.4 % of those of heads.
- **Each texture, large or small, is written once** and never again. The game locks a texture in `SYSTEMMEM` of the same size and copies it
  with `UpdateTexture`. Nothing is rendered into an atlas.

| Large set in the fleet | Data in frame | On the screen, `AtlasBody` or `AtlasHead` |
| --- | --- | --- |
| Body 1 | 1386 | 112 frames, 2204 to 2315 |
| Body 2 | 1394 | 190 frames, 1394 to 2317 |
| Body 3 | 1406 | 116 frames, 2202 to 2317 |
| Body 4 | 3541 | never; only in the shadow map, 3541 to 3703 |
| Head 1 | 1408 | 170 frames, 1408 to 2317 |
| Head 2 | 1411 | 112 frames, 2204 to 2315 |
| Head 3 | 1414 | 116 frames, 2202 to 2317 |

- The frames suggest that bodies 1 to 3 and heads 2, 1 and 3 belong to three characters (inferred). They also stay in the shadow map while they are not drawn.
- The large sets are not a fallback for a full pool: 129 of the 150 small bodies had been filled by the end, and the large ones were never all in use.
- **Not known:** what makes the game give a character a large set, such as the group, the target or the distance, and what `AtlasQuality` 1 (Low) and 2
  change. No capture has another value.

## 2. What the game asks, and what the port answers

| Question | In the trace | Port | Can a different answer add detail? |
| --- | --- | --- | --- |
| `GetAvailableTextureMem` | **never called** | see below | no, as far as this session shows |
| `MaxTextureWidth`, `MaxTextureHeight` | 16384 | `caps::kMaxTextureDimension` | no, the largest file is 4096 |
| `MaxAnisotropy` | 16 | 16 | no |
| `GetAdapterIdentifier` | 5 calls | vendor, device, driver version | has no memory size; the game could choose a preset by the card |
| `CheckDeviceFormat` | 164,429 calls, nearly all by D3DX | see `SWTOR_API_TRACE.md` | no |

- **Formats:** `DXT1` to `DXT5`, `A8R8G8B8`, `L8`, `A8L8`, `V8U8`, `Q8W8V8U8` and `A16B16G16R16` were asked for and are
  supported. `ATI2` was never asked for, nor any floating-point format but `R32F` for a target. Each matched
  texture has the format of its file, so nothing was converted to a lesser one.
- **The port's memory answer:** video memory plus system memory, limited by `d3d9.maxAvailableMemory` (default 4,096 MiB), minus
  1 byte and 8 MiB, rounded down: 4,087 MiB before anything is created. The return type is a 32-bit number, so 4,095 MiB is
  the most that any card can report, one with 16 GB included. Raising it gains 8 MiB.
- **The need is small:** textures alive at the same time took at most 565 MiB (frame 3201, render targets not
  counted, the 930 atlas textures included).
- **The game seems to learn the video memory in another way.** Players report a setting `MinspecVramCutoffMB` in
  `client_settings.ini` (section 6). As no Direct3D 9 call asks for it, the value would have to come from elsewhere, such as
  DXGI, WMI, DirectDraw or the registry. Our `d3d9.dll` is not in that path. The game's program was not found on this
  machine at its usual place, so this was not checked.

## 3. Sampling and color space

By draws, for textures with mips:

| Sampler | Samples | Min / mag / mip | Anisotropy | LOD bias | `MAXMIPLEVEL` |
| --- | --- | --- | --- | --- | --- |
| `rotationMap1Sampler` (normal) | 2,240,957 | `LINEAR` / `LINEAR` / `LINEAR` | 1 | 0 | 0 |
| `diffuseMapSampler` | 2,215,783 | the same | 1 | 0 | 0 |
| `glossMapSampler` | 2,180,093 | the same | 1 | 0 | 0 |
| palette and mask maps | 73,191 each | the same | 1 | 0 | 0 |
| `environmentMapSampler` | 212,000 | the same | 1 | 0 | 0 |

- **`D3DTEXF_ANISOTROPIC` is never set.** Normal maps are trilinear, too.
- **No positive bias and no `MAXMIPLEVEL` over 0**, so no state discards detail.
- The bias of -0.75 (1,283,197 samples) belongs to the interface's shaders. All but 90 of the samples are on textures with one
  level, where it does nothing. It is not on any scene material.
- Diffuse, normal and gloss maps use `WRAP` in 97 % or more of the samples; the atlases and the light ramps use `CLAMP`.
- The material maps are read with `texld`, where the hardware chooses the level, so forced anisotropy works on
  them. Exceptions: `Ice` reads its diffuse map with `texldl`, which has no anisotropy to gain. It was not drawn.
- **Lighting is in gamma space.** `SRGBTEXTURE` and `SRGBWRITEENABLE` are never set, and stay 0. The 1,543 pixel shaders define no
  constant for a 2.2 or 1/2.2 curve. The final `ColorLUTRemap` is a color grading table.

## 4. Normal maps and shaders

- **Normal maps are `DXT5`**, in all 2,240,957 samples with mips. X is in alpha and Y in green. This
  is the usual layout; X is as good as in `BC5`, and Y has the 6-bit end points of the color block.
- The files have nothing better: 41,832 of 41,955 `_n` files are `DXT5`. Another format in our DLL would
  only copy the same errors.
- Diffuse maps are `DXT1` in 83 % and `DXT5` in 17 % of the samples with mips.
- `rotationMap1Sampler` is in 1,237 and `glossMapSampler` in 1,176 of the 1,543 pixel shaders. All variants of `Uber`, `Garment`,
  `SkinB`, `HairC`, `Eye`, `Creature` and `Atlas*` have both, also the `minspec_` ones.
- `Uber`, the material of most of the world, has no detail texture. `SkinB` has age, complexion and wrinkle maps,
  `TerrainAntiTile` a second diffuse map, `Rock` a second diffuse and normal map.

### Quality tiers

| Median per pixel shader: arithmetic / texture instructions | Normal | `minspec_` | `debug_` |
| --- | --- | --- | --- |
| `Uber` | 145 / 7 | 61 / 6 | 155 / 7 |
| `Garment` | 200 / 8 | 153.5 / 6.5 | 210.5 / 8 |
| `SkinB` | 181.5 / 14 | 99 / 9.5 | 189 / 14 |
| `Creature` | 186.5 / 9 | 99.5 / 7.5 | 195 / 9 |
| `AtlasBody` | 264.5 / 10 | 186 / 7 | 272 / 10 |
| `AtlasHead` | 234 / 9 | 133.5 / 6 | 243 / 9 |

`minspec_` shaders have no shadow maps and no ambient occlusion.

| Distinct pairs of vertex and pixel shader | In the dump | Drawn | Never drawn |
| --- | --- | --- | --- |
| Normal tier | 1,536 | 68 | 1,468 |
| `minspec_` | 318 | **0** | 318 |
| `debug_` | 794 | **0** | 794 |
| In both normal and `minspec_` | 1 | 0 | 1 |

So the capture ran in the best tier. The world is mostly drawn with the `_ssao` techniques.

Pairs of the normal tier that were never drawn, by family. A pair in two families counts in both.

| Family | Never drawn | Of | Family | Never drawn | Of |
| --- | --- | --- | --- | --- | --- |
| `UberEnvBlend` | 128 | 128 | `GarmentScrolling` | 48 | 48 |
| `Animated*` | 127 | 128 | `HighQualityCharacter` | 48 | 48 |
| `Uber` | 125 | 136 | `Creature` | 46 | 48 |
| `UberHueable` | 112 | 112 | `Garment` | 42 | 48 |
| `UberScrolling` | 104 | 104 | `Glass` | 32 | 32 |
| `Particle*` | 102 | 110 | `Eye` | 28 | 32 |
| `Projection_*` | 82 | 84 | `AtlasBody` | 22 | 24 |
| `Rock` | 80 | 80 | `SkinB`, `HairC` | 21 each | 24 each |
| `Ice` | 80 | 80 | `AtlasHead` | 16 | 18 |
| `Waterfall`, `WaterfallEnvOverride` | 24 each | 24 each | `TerrainAntiTile` | 15 | 15 |

Most of these are other materials, not better versions of what was drawn. The two whose names promise more
quality are `HighQualityCharacter` (48) and `VegetationHighQuality` (4). What makes the game use them is not known.

## 5. Render targets

| Pass | Target | Notes |
| --- | --- | --- |
| Scene | `A8R8G8B8` 3440x1440, 4x | 8 bits, one blended pass per light |
| Transparent objects, second time | `A8R8G8B8` 3440x1440, 1x | full resolution |
| Ambient occlusion and its 2 blur passes | `A8R8G8B8` **1340x630** | 39 % x 44 % of the screen; the shape is not that of the screen |
| Depth of field | **616x308** and **332x166** | 75 frames only |
| Shadow map | `D24S8` 8192x4096, view 4096x4096 | compared with `LINEAR`, several taps in the shader |

- `D3DRS_DITHERENABLE` is never set. Every light pass rounds to 8 bits, which can show as bands in dark places. The amount
  was not measured.
- The scene itself is not drawn at a reduced resolution.

## 6. What is public about the DX12 client

Forum threads and Vulkk refused automated reading (HTTP 403). Lines marked (E) come only from search excerpts.

| Statement | Source |
| --- | --- |
| Rendering features were first reduced "to an absolute minimum"; many assets and effects are "low-fidelity or missing", graphics options are limited, and "This is intentional" | [swtor.com, 2026-11-11](https://www.swtor.com/info/news/article/20261111) |
| The aim is to match the fidelity of the standard client later | the same |
| It uses rendering components of Frostbite; the game is not converted to that engine | (E) [Vulkk, Q3 2026](https://vulkk.com/2026/09/30/swtor-q3-2026-producer-letter-8-0-and-update-on-dx12/) |
| Its graphics settings are locked. The DX9 client with the same settings looks "pretty close" | (E) [Vulkk, 2026-11-14](https://vulkk.com/2026/11/14/swtor-dx12-experimental-preview-now-available/) |
| It has its own settings file, `client_settings_DX12.ini` | (E) the same |
| A player reports being stuck on low settings with most options greyed out | (E) [feedback thread](https://forums.swtor.com/topic/946134-directx-12-feedback-thread/) |
| Atlases were introduced to reduce draw calls per character; "maximum resolution" textures were not for normal play | BioWare at launch, quoted by [Kotaku](https://kotaku.com/why-most-of-star-wars-the-old-republics-hi-res-graphic-5875469) and [Shacknews](https://www.shacknews.com/article/71990/bioware-explains-why-swtors-hi-res-textures-vanished-at-launch) |
| Option "Character Texture Atlasing", default `Low`; `AtlasQuality` and `TextureAnisotropy` in the settings file | (E) community guides and forum posts. The owner's file confirms the two keys, not the default (`SWTOR_SETTINGS.md`) |
| `MinspecVramCutoffMB = 256`; lowering it helped one player and not one with a separate card | [Steam forum](https://steamcommunity.com/app/1286830/discussions/0/3824173205603013623) |

**Nothing was found about** a different texture budget, anisotropy default, sRGB handling or shader tier in the DX12
client. No source found says that its textures are more detailed. The official text says the opposite for many assets.

Inferred, to be tested: DX12 makes draw calls cheap, so a client with locked settings may draw characters
without atlases or with large ones. That would explain "same files, more skin detail".

## 7. Levers, ranked

First, one thing to try **in the game's own options, without our DLL**: anisotropic filtering on, which was off in the first capture.
"Character Texture Atlasing" is no lever in this direction: it was on High already, and most characters had small atlases. What is left to
try is another value of `AtlasQuality`: 1 (Low in the menu), or 2, which the DX12 client has and the DX9 menu does not offer.

### What our DLL can do

| | Lever | Evidence | Expected effect | How | Cost and risk |
| --- | --- | --- | --- | --- | --- |
| 1 | 16x anisotropic filtering | 0 anisotropic samples; 2.2 million samples each of diffuse, normal and gloss maps are trilinear | Large on floors, walls and all surfaces at a flat angle; small on surfaces facing the camera | Exists: `d3d9.samplerAnisotropy = 16`, applied in `makeSamplerKey`. It only affects textures with mips, a mip filter and a linear min filter, so ramps with one level, shadow maps, full-screen passes and most of the interface stay as they are. Make it the default | Some texture bandwidth, low risk |
| 2 | Shading per sample for chosen materials | Specular from normal maps is computed once per pixel; the target already has 4 samples | Finer and calmer highlights and cut-out edges; makes lever 3 usable | `d3d9.forceSampleRateShading` does it for every draw. Needs a choice by pixel shader hash, so that the interface (40 % of draws) is left out | Up to 4 times the pixel cost in the chosen draws; medium risk |
| 3 | Negative LOD bias for diffuse and normal maps | Bias is 0 on all scene samplers | Slightly sharper | `d3d9.samplerLodBias`, about -0.5, better by sampler class from the names in the shader's constant table | Little cost, but shimmers without lever 2. Little use on the atlases, whose top level is already small |
| 4 | Ambient occlusion at full resolution | 1340x630 for a 3440x1440 screen; read in 2.0 million draws | Finer contact shadows, which add to a "3D" look | Enlarge the two targets, the viewports and the constants for the texel size | About 6 times the pixels in 3 passes; medium to high risk, as the shader's constants have to be found and changed |
| 5 | 16-bit scene color | 8 bits, one rounding per light, no dithering | Less banding in dark places, no more texture detail | `R16G16B16A16_UNORM` for the back buffer and its copies; it keeps the clamping to 0 to 1 that floating point would lose | Twice the color memory; the depth prepass packs depth into the color, which has to be tested |

The effects are expectations. None was rendered for this probe.

### What our DLL cannot do, or should not

- **Larger atlases.** For most characters the game delivers 512x256 pixels, and the DLL has no other data. A larger texture would only be a
  blurred copy. Only the game can change it.
- **Memory answers.** The question is never asked. Reporting more has no expected effect.
- **sRGB-correct sampling or lighting.** The game's ramps, light colors and grading tables are used in gamma space. Turning on
  sRGB would change the brightness of everything. Mips come from the files, so there is no generation to correct.
- **Loading full textures earlier.** The order is the game's. Fast uploads shorten the wait a little.
- **Another shader tier.** The best is already in use.

## 8. What only a comparison with the DX12 client can answer

| Question | What is needed from the owner |
| --- | --- |
| Is it the settings? | The graphics lines of `client_settings.ini` and `client_settings_DX12.ini` from `%LOCALAPPDATA%\SWTOR\swtor\settings`: names with `Atlas`, `Texture`, `Anisotropy`, `Shader`, `Shadow`, `LOD`, `Vram`. Only those lines: such files can hold account and character names |
| Does the DX9 client look the same with anisotropic filtering on? Atlasing is on High already | Screenshots from one spot, same character, camera, time of day and resolution, in three versions: DX9 without it, DX9 with it, DX12. PNG, without names in view. Three views: another player or NPC nearby, a floor at a flat angle, the face of the own character |
| Does DX12 use atlases, and of which size? | A RenderDoc capture (or PIX, if RenderDoc does not work with the client) of one DX12 frame at that spot, with another humanoid character in view. It shows the texture sizes bound to the body and head draws |
| Its anisotropy, LOD bias and sRGB formats | The same capture: samplers and view formats |
| Its shaders, light passes and shadow size | The same capture |
| When does the DX9 client use the large atlases? | Partly answered: on High it does so for a few characters in the fleet (section 1). To find the rule, short DX9 traces on High with one change each: a group member, a target, a player close by. To find what the option does, the same spot with `AtlasQuality` 1 and 2 |

A capture or trace holds game data and perhaps names, and a trace also the login token. Keep them on the
owner's machine. If the game's terms or its protection forbid such tools on the live client, the settings and the screenshots
already answer the first two questions.

## Limits of this probe

- One session and one set of options, except for the atlases (three captures). Of the options, "Character Texture Atlasing" is known to be High (owner);
  the trace itself does not say it.
- Draws are counted, not pixels. A share of draws is not a share of the screen.
- How sharp the atlas really looks also depends on its layout, which was not compared with that of the single textures.
- The second capture (`swtor.1.trace`) was not used.

The scripts are in `build-b2/texture_probe/`, which git ignores: `probe.py` (one pass over
`apitrace pickle`), `index.py` (digests of the files), `match.py`, `an.py`, `an2.py`, `an3.py` and `shaders.py`.
The count of the atlases can be repeated with a script of the repository:

```sh
apitrace pickle apitrace/swtor.Fleet.trace | python -I tools/swtor/analyze_trace.py fills --each 20
```
