# Why the DX12 client looks better than the DX9 client

Compared on 2026-12-26. The question: which concrete differences make the game's experimental DX12 client look more detailed
and more three-dimensional, and which of them our Direct3D 9 to Vulkan DLL can reproduce.

**Sources**

- 4 RenderDoc captures of the DX12 client, replayed with RenderDoc 1.47. One is on Korriban, the others are elsewhere.
- 2 pairs of screenshots at the same places on Korriban, not from the same camera.
- The `[Renderer]` settings of both clients, given by the owner.
- `swtor_shader_dump/` for the DX9 shaders, and the DX9 numbers of `SWTOR_API_TRACE.md` and `TEXTURE_DETAIL_PROBE.md`.

"Measured" is read from a capture, a shader or pixels. "Inferred" is a conclusion. No experiment was rendered: nothing
was switched on or off to see how much of the look it carries, so the ranking by visual impact is a judgment.

## Answer in short

- **The DX12 client is the simpler renderer.** It has no fog, no shadow maps, no ambient occlusion, no anti-aliasing, no bloom, no
  color grading, no vegetation in these captures, and shorter shaders. It is not HDR, not deferred and not sRGB-correct.
- **It looks clearer mainly because nothing covers the textures.** The DX9 client draws strong fog, a grading table and
  a dot pattern in its shadows on top of the same material. Far away, the contrast of the DX9 picture is a fifth of the DX12 one.
- **It looks more 3D because the material response is different.** The DX12 shaders have wider highlights that grow with
  the gloss map, and a rim light on every surface.
- **The textures are the same files.** Of 978 textures with mips that are not atlases, counted per capture, 966 are the full-size files of the game.
- **Creature skin is not a matter of the atlas.** The creature in the captures uses its own 1024x1024 files. The
  atlas matters for humanoids only.
- **DX9 is ahead** in anisotropy (16 against 8), edges, contact shadows and vegetation. So the goal is not to copy the DX12 client, but to
  take the veil off the DX9 one.

## 1. The DX12 frame

The same in all 4 captures:

| | Measured |
| --- | --- |
| Scene target | one `R8G8B8A8_UNORM`, 3440x1440, 1 sample |
| Depth | `D32_FLOAT_S8`, 3440x1440, 1 sample. The interface has its own `D24S8` |
| Swap chain | `R8G8B8A8_UNORM`, 3440x1440, filled by one `CopyTextureRegion`. **No upscaling pass** |
| Full-screen passes | none. No draw samples a depth buffer or an earlier target |
| Compute, tessellation, geometry shaders, multiple targets, sRGB views | none |
| Shaders | Shader Model 5.1, 23 to 40 pixel shaders per capture |
| Constants and textures named for fog, shadows, occlusion, bloom, exposure or cascades | none in any shader |

Order of the passes:

1. Clear, then opaque world, terrain and characters: directional light and ambient in one draw. There is no depth prepass.
2. Further terrain layers, added (`ONE`, `ONE`).
3. Point lights: each lit object again, added.
4. Projected textures and decals, then transparent objects and particles.
5. Interface, straight into the same target. Copy, `Present` with interval 0.

| Capture | Draws | Scene | Interface | Triangles in the scene | Light draws |
| --- | --- | --- | --- | --- | --- |
| 1 | 1,924 | 1,239 | 685 | 1,804,893 | 103 |
| 2 | 982 | 399 | 583 | 642,454 | 4 |
| 3 (no terrain) | 883 | 387 | 496 | 325,500 | 239 |
| 4 (Korriban) | 681 | 93 | 588 | 81,795 | 7 |

**Size on screen.** Rendering and swap chain are 3440x1440. The screenshots are 3439x1369 and 3439x1365, some interface draws use a
viewport 1369 high, and round parts of the interface are about 5 % flatter than in DX9. Inferred: the window's inner area is smaller than the
swap chain, and Windows squeezes the picture. That costs a little sharpness and is not a reason for the better look.

## 2. All differences

**Cause:** S = a setting that the owner can change in DX9 today. R = a property of the DX12 renderer.

| | DX12 | DX9 | Evidence | Cause | Impact |
| --- | --- | --- | --- | --- | --- |
| **Fog** | none | distance and height fog in 1,261 of 1,543 pixel shaders | constants, screenshots, section 3 | R | **high** |
| **Material response** | wider highlights, gain by gloss, rim light always | narrower highlights, rim tied to the shadowed light | shader code, section 4 | R | **high** |
| **Shadow pattern** | no shadow maps; a soft blob under the player | shadow map with a visible dot pattern on ground and skin | screenshots, shader code | R | **high** close up |
| **Color grading** | off, no pass | `ColorLUTRemap` over the scene | settings, passes | S | medium to high |
| Directional light | white (1, 1, 1), ambient 0 in the Korriban capture | from the area's data; values not known | constants | R | medium |
| Ambient occlusion | none | on, at 1340x630 | settings, passes | S | medium; DX12 is brighter and flatter in creases |
| Humanoid atlas | 1024x512 body and 512x512 head for some, 512x256 and 256x256 for others | 512x256 and 256x256 only | bound textures, section 5 | S, probably | medium, humanoids only |
| Vegetation | no instanced draw; none seen on Korriban | dense grass and plants | captures, screenshots | R | medium; it uncovers the ground |
| Anti-aliasing | none | 4x | target, settings | S | medium, **DX9 better** |
| Anisotropy | **8x** on every scene texture, although the setting is 16 | 16x if on | samplers | R | low, **DX9 better** |
| Shader length | 34 to 225 instructions for materials with a light ramp | 279 to 626 for the 5 comparable variants looked at | shader code | R | - |
| Scene format | 8 bits, `UNORM` | 8 bits, `UNORM` | targets | same | none |
| Lighting space | gamma, no sRGB view | gamma | views, states | same | none |
| World and creature textures | full-size files, all mips | the same files | hashes | same | none |
| Normal maps | `BC3`, X in alpha, Y in green, no extra strength | the same | formats, shader code | same | none |
| LOD bias, LOD clamps | 0, and 0 to 15 | 0 | samplers | same | none |
| Bloom | off, no pass | off in the settings | both | same | none |

## 3. Fog

Contrast of similar places in the Korriban pair. The value is the standard deviation of the brightness (0 to 255), and the crops are matched
by eye, so small differences mean nothing.

| Place | DX9: mean, deviation | DX12: mean, deviation |
| --- | --- | --- |
| Far cliff | 106, **5** | 41, **27** |
| Large ship in the back | 101, 3.3 | 32, 4.9 |
| Stone pillar, middle distance | 56, 5.0 | 43, 7.9 |
| Stone wall, near | 59, 7.3 | 59, 8.0 |

- The gain grows with distance and is nearly gone for the near wall. That is what fog does; a better texture would show close up.
- Far away, DX9 has both a raised black level (1st percentile 96 against 16) and a fifth of the contrast.
- Color saturation of ground and stone is lower in DX12 (0.59 to 0.61 against 0.67 to 0.68 for the ground). Blue is higher. So DX12 is not more
  colorful; it separates colors better, as there is no orange over everything.

**Near ground is not sharper in DX12.** Fine detail relative to brightness is 0.059 in DX9 and 0.044 in DX12 for the
ground near the camera, and 0.22 against 0.16 for the sand. Camera angles differ, but there is no sign of better textures or filtering.

## 4. Material response

From the shader code. `a` is the alpha of the gloss map, `N`, `L`, `V` and `H` are the usual directions.

| Term | DX12 | DX9 (`Uber`, first pass) |
| --- | --- | --- |
| Highlight | `N·H`, exponent 64a + 5 | reflection vector, exponent 63a + 1 |
| Same width expressed as `N·H` | 5 to 69 | about 4 to 256 |
| Highlight strength | gloss color times a gain of 0.25 (a = 0), 1.09 (0.5), 1.6 (1) | gloss color, no gain |
| Color of the highlight | light ramp, moved 35 % toward the full light color | shadowed light |
| Diffuse | times 1.1, down to 0.9 where glossy; light times 1.05 | times 1 |
| Rim light | on all materials, starts at 0.4 + 0.2a, at least 15 % (world) or 25 % (creature) strong | behind `advEnviroLightingParams`, times the square of the light ramp |
| Second reflection of the surroundings | none | yes, exponent 16a + 3 |
| Shadow, occlusion | none | multiply light and highlight |
| Last step | none | power of 0.95 in light to 1.08 in shadow, then fog |

- **For glossy surfaces the DX12 highlight is about 4 times as wide in exponent and up to 1.6 times as strong.** So every fold of
  the normal map gets a visible highlight. This fits the wet, sculpted creature skin in the screenshots.
- The rim light draws bright contours, colored by point lights. It is visible on the backs and legs of the creatures. That the point lights color it is inferred.
- The DX12 programs are new. They keep the inputs of the old ones (`diffuseMap`, `rotationMap1`, `glossMap`, `rampLightMap`, `paletteMap`, age,
  complexion and face paint maps), but no DX9 shader was recompiled as it is. There is no detail map and no physically based term.

## 5. Textures

Full-size match: the first 4,096 bytes of the top level and the size are equal to a file of the asset dump.

| Capture | Full file | Only a small copy | No file | Atlas |
| --- | --- | --- | --- | --- |
| 1 | 444 | 2 | 5 | 54 |
| 2 | 239 | 1 | 1 | 42 |
| 3 | 173 | 0 | 2 | 42 |
| 4 | 110 | 0 | 1 | 0 |

- **The creature** is drawn with 1024x1024 `BC1` diffuse, 1024x1024 `BC3` normal and 512x512 gloss, each with all mips. DX9 has a material
  `Creature` of its own, which is not an atlas either. Changing `AtlasQuality` is not expected to change creatures.
- **The player's own character** has single textures up to 2048x2048 in both clients.
- **Humanoid atlases, `AtlasQuality=2`:** 51 opaque draws in captures 1 and 2 have a 1024x512 or 512x512 atlas, 77 have a small one, side by side. Capture 3 has
  only small ones. Large and small ones occur at the same distances, so distance does not decide.
- With `AtlasQuality=0`, the DX9 trace used only the small size. It had pools of 2048x1024 and 512x256, none of 1024x512. That
  the setting selects the pools is inferred. The owner has since confirmed that every DX9 trace was taken with atlasing on High
  (`AtlasQuality=0`), and the Fleet capture does fill a few 2048x1024 and 1024x1024 atlases (`docs/TEXTURE_DETAIL_PROBE.md`).

## 6. Settings

| Key | DX9 | DX12 | What the evidence says |
| --- | --- | --- | --- |
| `AtlasQuality` | 0 | 2 | larger atlases for some humanoids, see above |
| `AllowColorRemapping` | true | false | DX12 has no grading pass |
| `EnableSSAO` | true | - | DX12 has no such pass |
| `enableadvenvirolighting` | true | - | no counterpart in DX12; it has its own rim light |
| `AntiAliasingLevel` | 4 | - | DX12 renders 1 sample |
| `doShadows`, `ShadowMapResolution`, `ShadowMapNumCascades` | true, 2048, 8 | true, 1024, - | **DX12 draws no shadow map** in any capture, whatever it says |
| `TextureAnisotropy` | 16 | 16 | DX12 uses 8 |
| `StaticLightsLimit`, `DynamicLightsLimit` | -, 16 | 45, - | not tested |
| `DYDDrawDistancePreset` | 3 | 2 | not tested; DX12 has the lower number, so it does not explain more detail far away |
| `PlantDensity` | 100 | 100 | DX12 shows no plants on Korriban |
| `ShaderSet`, `TextureQuality` | 9, 0 | - | meaning unknown. The DX9 trace loaded full-size files, but its settings are not known |
| `GraphicsQuality`, `MeshLODQuality`, `SpeedTreeDistanceScale`, `EnableBloom` | 6, 1, 1.25, false | the same | no difference |

## 7. What can be done

### a) Settings, today, without our DLL

| Change in DX9 | Expected | Price |
| --- | --- | --- |
| `AllowColorRemapping=false` | neutral colors, closer to DX12 | loses the mood the artists intended |
| `AtlasQuality=2` | sharper armor and faces of other humanoids | some memory |
| Ambient occlusion off, only to compare | brighter creases, as in DX12 | less depth; not advised for play |

### b) Properties of the DX12 renderer that our DLL can reproduce

| | How | Cost and risk |
| --- | --- | --- |
| **Less or no fog** | The amount of fog is `FogParams0.x` and `.y` times a distance term. Find the register by name in the shader's constant table and scale these two values. 1,261 pixel and 52 vertex shaders have it. An option from 0 to 1, default 1 | No GPU cost. Low technical risk; check shaders where a preshader consumes the value. **It changes the art and may give an advantage in seeing other players**, and objects that fog hid may pop in. The owner has to decide |
| **Shadows without dots** | The dot pattern shifts the shadow samples by pixel position plus `shadowDitherOffsetX` and `Y`. Run these shaders per sample and give each of the 4 samples another offset, so that the resolve averages them. Alternative: more samples in the translated shader | Up to 4 times the pixel cost of the shadowed draws. Medium risk |
| **Material response** | Change constants in the translated shader, by hash or pattern: highlight exponent from 63a + 1 toward 16a + 1, the gain by gloss, a minimum for the rim. `advEnviroLightingParams` (536 shaders) scales rim and reflection without touching code | Few instructions. Medium to high risk: many variants, and light passes add up. An option, off by default |
| Blob shadows, white light, no vegetation | not worth copying | - |

### c) What our DLL can add beyond both clients

| | How | Cost and risk |
| --- | --- | --- |
| Local contrast and light sharpening | one pass after `ColorLUTRemap` or `BloomComposite` and before the interface. The hook points are known shaders | small cost, low risk. Restores some of what fog takes, without removing it |
| Shading per sample for glossy materials | `d3d9.forceSampleRateShading`, limited to chosen shaders | up to 4 times in those draws; calmer highlights, needed if highlights get stronger |
| 16x anisotropy as the default | exists: `d3d9.samplerAnisotropy` | DX9 with its option on already beats DX12; only a safety net |
| 16-bit scene target | see `TEXTURE_DETAIL_PROBE.md` | less banding, no added detail |

**Not useful for this goal:** larger shadow maps, sRGB sampling, HDR, texture replacement, LOD bias and full-resolution ambient
occlusion. The DX12 client has none of them. **Only the game can do:** atlas contents, vegetation, light colors by area.

## 8. What to do first

1. **The owner tries** `AllowColorRemapping=false` and `AtlasQuality=2` in DX9. No work, and it removes two unknowns.
2. **Fog scale** as an option. The largest visible difference, and the cheapest to build.
3. **Shadows without the dot pattern.** It lies on skin and ground close to the camera, where the owner sees "less detail".
4. **Local contrast pass** before the interface. Works everywhere, independent of shader variants.
5. **Material response**: first the two values of `advEnviroLightingParams`, then the highlight exponent and gain for `Creature`, `Garment`, `SkinB` and `Atlas*`, then `Uber`.
6. **Per-sample shading** for the materials of step 5.

Steps 2 and 5 can be tested on a replay of the DX9 trace before anybody plays with them.

## 9. Open questions

| Question | What settles it |
| --- | --- |
| How much does each cause carry? | DX9 screenshots from one unmoved camera with one change each: as it is, grading off, `AtlasQuality=2`, shadows off, ambient occlusion off. Then DX12 from the same place |
| DX9 values of light, ambient, fog and `advEnviroLightingParams` on Korriban | a log of these constants in our DLL at that spot |
| Does DX9 bind the same three textures for this creature? | the same log, or a DX9 capture next to one |
| Does `AtlasQuality` select the atlas size, and why are small ones still used in DX12? | a short DX9 trace with the value 2 next to several humanoids |
| Do shadow maps, fog or plants ever appear in DX12? | captures at other places and after client updates. The client is a preview, so all of this can change |
| Do the DX12 light limit and draw distance matter? | one pair in an interior with many lamps |

## Limits

- The screenshots of the creature pair show other individuals, poses and camera heights. The numbers of the creatures themselves were not used as evidence, only those of the ground.
- Shader statements for DX9 come from the disassembly of the variants with ambient occlusion and shadows, not from the exact
  shaders of the screenshots.
- Shader lengths are not comparable one to one: Shader Model 3 and 5.1 count differently.

The scripts are in `build-b6/dx12_compare/`, which git ignores: `dump.py`, `extra.py` and `atlasdist.py` run inside
`qrenderdoc.exe --python <script>` with `RDC_IN` and `RDC_OUT` set; `passes.py`, `samp.py`, `match.py` and `checks.py` read their output;
`img.ps1` measures the screenshots. That folder also holds derived pictures and shader text: do not share it.
