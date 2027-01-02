Anti Aliasing   | AntiAliasing: 0 = Off; 2 = Medium; 3 = High; 4 = Very High
Bloom      | EnableBloom: true = On; false = Off
Enhanced Shadows | EnableSSAO: true = On; false = Off
Conversion Depth of Field | AllowDepthOfField: true = On; false = Off
Texture Quality | TextureQuality: Low = 2; Medium = 1; High = 0
Shader Complexity | AllowColorRemapping: Low = false; High = true
Shader Complexity | ShaderSet: Low = 0; High = 9
Character Level of Detail | MeshLODQuality: Low = 0; High = 1
Texture Anisotropy | TextureAnisotropy: Off = 1; Low = 4; Medium = 8; High = 16
Character Texture Atlasing | AtlasQuality: Low = 1; High = 0
Visible Character Limit | No changes in the ini
Shadow Quality | doShadows: Low = false; High = true
Shadow Map Cascades | ShadowMapNumCascades: Medium = 4; High = 6; Very High = 8

## The whole [Renderer] section

From the owner's `client_settings.ini`, 2026-12-28, as it was that day (anti-aliasing on Medium, bloom off). Keys the menu does not show are marked.

| Key | Value | Menu |
| --- | --- | --- |
| `AllowColorRemapping` | true | Shader Complexity |
| `AntiAliasingLevel` | 2 | Anti Aliasing |
| `AtlasQuality` | 0 | Character Texture Atlasing |
| `Buckets`, `NewBucket` | 5, 5 | not shown |
| `CodeVersionChanged`, `LastCodeVersionRun` | false, 4 | not shown |
| `doBlobShadows` | true | not shown |
| `doShadows` | true | Shadow Quality |
| `DYDDrawDistancePreset` | 3 | not shown |
| `DynamicLightsLimit` | 16 | not shown |
| `enableadvenvirolighting` | true | not shown |
| `EnableSSAO` | true | Enhanced Shadows |
| `FarClipScale` | 3.9371195 | not shown |
| `GraphicsDeviceId`, `InfoGraphicsVendor`, `InfoGraphicsVideoMemoryMB` | 9988, NVIDIA_GPU, 16048 | not shown |
| `GraphicsQuality` | 6 | not shown |
| `Width`, `Height`, `RefreshRate` | 3440, 1440, 180 | resolution |
| `NativeWidth`, `NativeHeight` | 5431, 3055 | not shown |
| `MeshLODQuality` | 1 | Character Level of Detail |
| `ShadowMapNumCascades` | 8 | Shadow Map Cascades |
| `ShadowMapResolution` | 2048 | not shown |
| `SpeedTreeDistanceScale` | 1.25 | not shown |
| `TextureAnisotropy` | 16 | Texture Anisotropy |
| `WindowX`, `WindowY` | 0, 0 | not shown |
| `D3DFullScreen`, `FullScreen` | false, true | display mode |
| `EnableBloom` | false | Bloom |
| `TextureQuality` | 0 | Texture Quality |
| `AllowDepthOfField` | true | Conversation Depth of Field |
| `ShaderSet` | 9 | Shader Complexity |
| `PlantDensity` | 100 | not shown |
| `MinFrameTime` | 0.005 | not shown; 200 frames per second |

8 cascades of 2048 are the 8192x4096 shadow map of the captures (`TEXTURE_DETAIL_PROBE.md`, section 5). `InfoGraphicsVideoMemoryMB` shows that the game learns the video memory without asking Direct3D 9. What range each hidden key accepts, and whether the game keeps a value it did not write, is not known.

`FarClipScale` is at the game's hard limit (owner, 2026-12-28). The game decides on its own side what lies beyond it and never sends those draws, so nothing in our DLL can extend it.

## Keys reported elsewhere

Collected by the owner, 2026-12-28, from outside sources. **None is verified by us**, and several lines disagree with the owner's own file or menu (last column). A key that is not in the owner's file may not exist in the current client.

| Key | Reported meaning and values | In the owner's file | Doubt |
| --- | --- | --- | --- |
| `FullScreen`, `D3DFullScreen` | full screen; exclusive full screen. `true` and `false` together give borderless | yes | |
| `Width`, `Height`, `NativeWidth`, `NativeHeight`, `WindowX`, `WindowY`, `RefreshRate` | window size, the monitor's own size, window position, refresh rate | yes | `NativeWidth` x `NativeHeight` is 5431x3055 in the owner's file, not the monitor's 3440x1440 |
| `VerticalSyncState` | vertical sync | no | |
| `GammaRamp` | gamma, default 1.0 | no | |
| `GraphicsQuality` | preset, 0 Very Low to 6 Ultra | yes, 6 | |
| `TextureQuality` | 0 High, 1 Medium, 4 Very Low | yes, 0 | the menu writes 2 for Low |
| `TextureAnisotropy` | 1, 2, 4, 8, 16 | yes, 16 | the menu has no 2 |
| `AtlasQuality` | 0 High, 1 Low, 4 Minimum | yes, 0 | |
| `AntiAliasingLevel` | 0 off; "2, 4, 8, 12" | yes | the menu writes 0, 2, 3, 4 |
| `ShaderSet` | 1 Low, 9 High | yes, 9 | the menu writes 0 for Low |
| `UseMinSpecShaders` | forces the `minspec_` shaders | no | |
| `EnableBloom`, `AllowDepthOfField` or `DepthOfField`, `EnableSSAO`, `AllowColorRemapping` | as in the menu | yes | |
| `EnableDistortion` | heat haze and warp shaders | no | |
| `MinspecVramCutoffMB` | video memory below which low textures are forced, such as 256 | no | |
| `doShadows`, `doBlobShadows` | world shadows; round shadows below characters | yes | |
| `doOmniShadows` | shadows of point lights | no | |
| `shadowQuality` | tier, 0 and up | no | |
| `ShadowMapNumCascades` | 4, 6, 8 | yes, 8 | |
| `ShadowMapResolution` | such as 1024, 2048, 3968 | yes, 2048 | |
| `HighShadowResolution` or `EnableHighShadowResolution` | high-resolution shadow maps | no | |
| `DynamicShadowFiltering` or `EnableDynamicShadowFiltering` | soft shadow edges | no | |
| `DynamicLightsLimit` | 0 to 8 | yes, **16** | the owner's value is outside the reported range |
| `StaticLightsLimit`, `FxLightsLimit` | such as 1; such as 0 | no | |
| `LightEnvironmentShadows` | shadows of the light environment | no | |
| `enableadvenvirolighting`, `DebugAdvEnviroLighting` | advanced environment lighting, and its debug flag | first: yes | |
| `MeshLODQuality` | 0 Low, 1 Medium, 2 High | yes, 1 | the menu writes 1 for High |
| `FarClipScale` | 0.1371195 to 3.9371195, "or 1 to 100" | yes, 3.9371195 | at the hard limit, see above |
| `DYDDrawDistancePreset` | 0 Low, 1 Medium/High | yes, **3** | the owner's value is outside the reported range |
| `PlantDensity` | 0 to 150 | yes, 100 | |
| `SpeedTreeDistanceScale` | 0.0 to 1.25, "or up to 50.0" | yes, 1.25 | |
| `AmbientNPCCount` | background characters drawn, such as 15 | no | |
| `uGridsToLoad`, `uExterior Cell Buffer` | grid loading, 10 and 100 | no | these are keys of another company's engine; most likely not this game's |
| `GraphicsDeviceId`, `Buckets`, `NewBucket`, `PerfTestFlags`, `CodeVersionChanged`, `LastCodeVersionRun` | the client's own records of hardware and version | all but `PerfTestFlags` | |
| `DisableSoundWhenUnfocused`, `MoviesFolder`, `SwtorRegKey` | sound without focus; folder of the films; registry key | the last two, in `[Game]` | |

Worth a test with a capture, one key at a time, because they could add fidelity: `ShadowMapResolution` above 2048, `HighShadowResolution`, `DynamicShadowFiltering`, `doOmniShadows`, `PlantDensity` 150, `MeshLODQuality` 2. For speed: `ShadowMapNumCascades`, `AmbientNPCCount`.

## `AntiAliasingLevel = 12`, tested

Capture `swtor.AA.12.trace` of 2026-12-28 (3,418 frames), read with `analyze_trace.py`. The game kept the value in the file, and its menu showed "Very High".

- The back buffer and its depth are 4x, as on High. No other sample count is created.
- No pixel shader of the 8 FXAA passes of the shader dump is drawn. The last full-screen pass is the plain `ColorLUTRemap` in 3,412 frames.
- So 12 gives what High (3) gives: 4x without FXAA. It is not a hidden higher level.
- At start the game asks whether 2x, 4x, 8x and 16x are supported for `A8R8G8B8` and `D24S8`. 8x is answered yes and 16x no; it used neither.

## What each anti-aliasing level requests

From the captures, 2026-12-28. Medium was expected to be 2x and is not: in `swtor.AA.Medium.trace` the game resets the device to no multisampling and keeps FXAA. No capture has a surface with 2 samples.

| Menu | `AntiAliasingLevel` | Multisampling | FXAA |
| --- | --- | --- | --- |
| Off | 0 | none | no |
| Medium | 2 | none | yes |
| High | 3 | 4x | no |
| Very High | 4 | 4x | yes |
| by hand | 12 | 4x | no |

Off has no capture; its row is what the others leave. The game calls `Reset` for every change of an option.

## `AntiAliasingLevel`, every value captured (2026-12-28, NVIDIA profile at driver defaults)

One capture for each value, set by hand in the file before the game started. The name of each is
`apitrace/swtor.AA.<value>.<what the menu shows>.trace`.

| Value | Menu shows | Back buffer and depth | Final pass (technique of `ColorLUTRemap`) | FXAA |
| ----- | ---------- | --------------------- | ----------------------------------------- | ---- |
| 0     | Off        | no multisampling      | `PassCLUT`                                | no   |
| 1     | Medium     | no multisampling      | `PassCLUT`                                | no   |
| 2     | Medium     | no multisampling      | `PassCLUT_FXAA`                           | yes  |
| 3     | High       | 4x                    | `PassCLUT`                                | no   |
| 4     | Very High  | 4x                    | `PassCLUT_FXAA`                           | yes  |
| 8     | Very High  | 4x                    | `PassCLUT`                                | no   |
| 12    | Very High  | 4x                    | `PassCLUT`                                | no   |

- The menu writes only 0, 2, 3 and 4. Those four are what the earlier captures showed, which were taken
  while the NVIDIA profile forced 4x: the profile changed nothing that the game requests.
- 1 is the same as Off, although the menu shows Medium. 8 and 12 are the same as High, although the menu
  shows Very High. No value requests more than 4x, and none requests 2x.
- A few frames of each capture (4 to 6, loading screens) use `Pass_FXAA` or another final pass; they are
  not counted above.
- For DLAA's choice of model (`docs/DLAA_HANDOFF.md`) nothing changes: 1 gives DLAA off, 8 and 12 give
  the model of High.
