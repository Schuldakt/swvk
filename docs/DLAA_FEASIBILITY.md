# DLAA in SWTOR: is it possible?

A read-only probe of 2026-12-26. Nothing in `src/` was changed and DLSS has not been run. The numbers come from
the first capture, `apitrace/swtor.trace` (4,934 frames, 3440x1440, 4x MSAA, one session), and from the shader
dump. `apitrace/swtor.1.trace` was not read. See `docs/SWTOR_API_TRACE.md` for the capture itself.

**Do not share the trace.** This file has only counts, register roles, shader names and matrix values.

## Verdict

| Level | Verdict |
| --- | --- |
| Camera motion only | **Feasible, as a stage.** All inputs exist or can be derived exactly. Right for about 98.8 % of the pixels in the frames measured. Wrong on the player's character in every moving frame, so not good enough to ship |
| Camera and object motion | **Feasible.** Draws can be matched from frame to frame (99.85 %), bones are plain constants, and only about 12 draws per frame of the main scene move |

- Nothing was found that rules it out.
- The largest surprise: **every frame has two cameras**, the world and a sky scene. One `clipToPrevClip` cannot
  describe both. They can be told apart by depth.
- The capture is calm: interiors, one player, few other characters. Combat, crowds, vegetation and open
  landscapes are not covered. See "What is still open".
- **Use the NGX DLSS SDK directly**, not Streamline. See "Streamline or NGX".

## How it was measured

One pass of `apitrace pickle` with a script that keeps only numbers: the list of passes of all frames, one camera
for nearly every frame, and all draws with their matrices for 636 frames (12 of every 100, and 2400 to 2519). "Frame pairs"
are 570 pairs of consecutive frames from frame 700 on. The scripts are in `build-b6/dlaa_probe/`, which is not
tracked and also holds game data.

Shares of pixels come from a small software rasterizer: the opaque geometry of a frame at 860x360, with
skinning, depth test and the game's matrices, but **without `texkill`**. Its picture was not compared with the
game's, so read the shares as good estimates.

## 1. A frame

The order is the same in the early (1005), middle (2450) and late (4500) frame. `T3`, `T4`, `S9` are names used in this
file only.

| | Target, depth | Size, samples | What | Draws in 1005 / 2450 / 4500 |
| --- | --- | --- | --- | --- |
| 1 | back buffer, auto depth | full, 4x | `ZPrepass*`; packs depth into the color | 42 / 133 / 213 |
| 2 | | | `StretchRect` color to `T3` | |
| 3 | 2 textures | 1340x630, 1x | SSAO and two blurs, from `T3` | 3 / 3 / 3 |
| 4 | back buffer | full, 4x | base pass, color cleared, depth kept | 42 / 133 / 214 |
| 5 | shadow map | 4096x4096 | `ShadowMap*`, once per light | 43 / 58 / 56 |
| 6 | back buffer | full, 4x | the lit objects again, additive, with scissor | 131 / 563 / 325 |
| 7 | back buffer | full, 4x | the sky scene (own camera) and `Skydome` | 15 / 68 / 28 |
| 8 | back buffer | full, 4x | projected lights, transparent objects, particles | 10 / 6 / 2 |
| 9 | | | **`StretchRect` depth to `S9`, then color to `T4`** | |
| 10 | `T4`, `S9` | full, **1x** | more transparent objects and particles; 2 / 6 / 2 of the draws write no color | 7 / 9 / 20 |
| 11 | `T4` and 2 small ones | | depth of field, only frames 511 to 585 | |
| 12 | back buffer | full, 4x | `ColorLUTRemap`, one quad, reads `T4` | 1 / 1 / 1 |
| 13 | | | `StretchRect` color to `T4` | |
| 14 | back buffer | full, 4x | interface | 499 / 495 / 501 |

### The point for DLAA

**Just before the first draw with transformed vertices (`XYZRHW`) that follows the depth `StretchRect`.** At that point:

**Corrected 2026-12-28 (stage 1):** not with bloom, which this capture does not have. There the first such draw copies the scene to a second texture of the screen's size, and
transparent objects and particles of the scene follow it. Draws to such a texture have to be passed over. Without multisampling there is no depth `StretchRect`; the clear of color
alone before the base pass takes its place. The full rule and its hit rate in all captures are in `docs/DLAA_HANDOFF.md`, "Stage 1".

- `T4` has the finished scene, single-sampled, `A8R8G8B8`, full size;
- `S9` has the depth, single-sampled, `D24S8`, full size;
- nothing of the interface has been drawn.

| Check, all 4,934 frames | Result |
| --- | --- |
| Frames with exactly one depth `StretchRect` | 4,933 (all but frame 0) |
| The draw that follows | `ColorLUTRemap` 4,850, `DofBlurPass0` 75, `BloomComposite` 8 (frames 1 to 8) |
| Interface draws before it | **0** |
| Scene draws after it | 5 frames (581 to 585): particles, after the depth of field |

- `ColorLUTRemap` reads one texel of `T4` and looks it up in a table. It does not look at neighbors, so running it after
  DLAA is safe. Depth of field blurs neighbors and also belongs after DLAA, which this point gives.
- There is no HDR target. DLAA gets LDR color: do not set the `IsHDR` flag.
- Bloom of the whole picture was not drawn, apart from `BloomComposite` in the first 8 frames. Another graphics option might turn
  it on. **Corrected 2026-12-28 (stage 1):** it does (`EnableBloom`), see above.
- Write only RGB back to `T4`. The depth of field shader reads an alpha channel.
- Step 13 copies the graded picture for a use that was not seen. It runs after DLAA and is not affected.

## 2. Camera

### Registers

All 1,755 shaders of the dump have a constant table, and its names are reliable: `wvp` was the full
world-view-projection matrix wherever it was checked.

| Constant | Vertex shaders (of 212) | Registers |
| --- | --- | --- |
| `wvp` | 206 | 19 different places: c4 (60), c0 (51), c204 (21), c20 (20), c200 (19), c16 (13), others |
| `world` | 155 | c0, c200, c4, c16 and others, 3 or 4 registers |
| `cameraPos` | 140 | |
| `unmanipulatedWVP` | 21 | prepass and particles |
| `viewProj` | in `Tree` billboards, never drawn here | |

- Together there are 64 layouts of `wvp`, `world` and `cameraPos`. A lookup by name covers them; fixed registers do not.
- The 6 shaders without `wvp`: 4 `Tree` billboards (some with `viewProj`), the pass-through one and `FowHex`.
- The 82 interface shaders use other names (`mvp`, `vfuniforms`, `vfmuniforms`).
- Matrices are uploaded one row per register: `clip.x = dot(c[n], pos)` and so on.
- **View and projection are not uploaded separately.** `VP = wvp * inverse(world)` gives them.

### Recovered values

| | World camera | Sky camera |
| --- | --- | --- |
| Draws (of 335,296 with both matrices) | 313,776 | 21,520 |
| Horizontal / vertical scale | 0.89354 / 2.14451 | the same |
| Vertical field of view, aspect | 50.0 degrees, **2.400** (the screen is 2.389) | the same |
| `clip.z / clip.w` | 0.80002 - 0.0180 / w | 1.0000 - 0.0020 / w |
| Depth range used | **0 to 0.8** | 0.8 to 1 in practice |
| Position | moves | always (0, -400, 0). **Corrected 2026-12-28 (stage 1):** (0, -100, 0) in four of the six captures, constant in each |
| Reversed depth, off-center | no, no | no, no |

- The world is right-handed; `clip.w` is the distance in front of the camera.
- The near plane of the unmodified projection is 0.020 and the far plane about 1,100 (limited by float precision). The game then
  changes depth to `0.9 * z - 0.1`, which leaves 0.8 to 1 for the sky. The visible near plane is therefore 0.0225.
- The character screen has another camera: 20.0 degrees.

### How good it is

- **Within a frame**, the world camera from every draw agrees with that of the first draw: 0.0001 pixels off in the
  median, 0.023 at the 99th percentile, 0.095 at most. There are exactly two projections, no third camera.
- `cameraPos` agrees with the position calculated from the matrix (median difference 0.000015 units).
- The rotation of the sky camera equals that of the world camera (largest difference 0.0000002).
- **Over time**, the projection is constant in all 4,184 frames with a world, from frame 750 on. In frames 2400 to 2519 the camera
  moves at most 0.040 units per frame, with a median change of speed of 0.0009.
- Normal play turns up to 15.5 degrees per frame (**Corrected 2026-12-28 (stage 1):** up to 30.1 in the second capture). The one cut, frame 1753, moves 83 units and turns 173 degrees, so a
  reset is easy to detect.
- Storing `clipToPrevClip` as 32-bit floats costs at most 0.0002 pixels, if it is calculated with doubles.

### The two cameras

The sky camera only turns. So for a pixel:

- depth below 0.8: use the world camera's current and previous matrices;
- depth of 0.8 or more, or no geometry: use the sky camera's, or the rotation of the world camera alone.

With the world's matrix, sky pixels would get motion from the camera's translation that they do not have.

## 3. Jitter

Three places are possible:

| Place | For | Against |
| --- | --- | --- |
| **Viewport offset** | No shader or constant is touched. `bindViewportAndScissor()` already adds 0.5 to a float viewport | The screen coordinates that pixel shaders calculate stay without jitter (up to half a pixel). Up to a pixel at the border may stay empty |
| First row of `wvp`: `row0 += jx * row3`, `row1 += jy * row3` | Exact everywhere, including those coordinates | Needs the name lookup, and has to happen when the constants are bound, because the target may change after the upload |
| End of the translated vertex shader | One place in the translator | Every shader gets it; has the coordinate difference as well |

**Start with the viewport.** Change to `wvp` if soft particles or ambient occlusion show it.

- `wvp` is safe to change: in all 206 shaders each of its rows is used exactly once, for the position. 139 of them calculate the
  position in a temporary first; that is how it also gets to the pixel shaders, which divide by `w` to sample SSAO (`T5`) and
  the packed depth (`T3`). These coordinates would follow the jitter by themselves.
- Depth does not change in any of the three, so the `LESSEQUAL` test between prepass and base pass keeps working. The `wvp` bytes of
  prepass and base pass are identical for 86,822 of 109,138 base draws; the others have no prepass, mostly the sky scene.
- No pixel shader rebuilds a world position from depth. `vPos` is used by 3: `Holo` (2), for scan lines, and `MapGridLines`.
- The scissor of the light passes stays where it is. It could cut a light one pixel early, at its edge.

**Jitter only if all of this is true:**

1. the target is the back buffer or a target of its size (steps 1, 4, 6, 7, 8, 10);
2. the vertices are not `XYZRHW`;
3. the DLAA point of this frame has not been reached.

That leaves out the shadow map (4096x4096), SSAO (1340x630), portraits and icons (100x100, 76x52, 256x256, some with their own 3D
camera), all full-screen quads, and the interface. No shader list is needed. Reflections of the scene were not seen.

## 4. Motion vectors

### How much moves

570 frame pairs, opaque draws:

| | World | Sky scene |
| --- | --- | --- |
| Draws | 82,443 | 19,032 |
| Same world matrix and bones as before | 75,492 (91.6 %) | 2,060 |
| World matrix changed | 4,806 | 16,972 |
| Only bones changed | 2,145 | 0 |

12 frames, share of the pixels:

| | Share |
| --- | --- |
| Static, needs only camera motion | 98.5 to 98.9 % |
| Skinned (presumably the player, mostly) | 1.0 to 1.3 % |
| Rigid and moving | 0.13 to 0.15 % |
| Sky scene | under 0.01 %: these places are interiors |

- On the moving parts, the error without object motion is 2 to 36 pixels in the median while the camera moves, and 0 when
  the player stands still. **That is the character in the center of the screen.** This is why the first level cannot be the last.
- Camera motion itself is 3 to 36 pixels per frame in the median frame with movement, up to 73 at the 99th percentile.
- The sky scene's objects do move, but by 0.04 pixels where they were visible.

### Matching draws

Key: vertex shader, pixel shader, vertex and index buffer, base vertex, first index, count, textures.

| Opaque draws | |
| --- | --- |
| No partner in the previous frame | 150 of 102,294 (0.15 %) |
| One candidate | 34,941 |
| Several candidates (the same mesh more than once) | 67,203; 53,026 of them have a partner with the same matrix |

- After pairs with the same matrix are taken out, **no draw of the world had more than one candidate left**. Only the sky
  scene had.
- For those, "the n-th draw with this key" gives the nearest object in 21,574 of 21,576 cases. Order is a good tie-break.
- No partner means a new object: use camera motion.

### Skinning

- Bones are constants: a quaternion per bone in c0 to c99 and a translation in c100 to c199, up to 4 bones per vertex. 48 shaders have
  this, 2 more use c0 to c299. No vertex textures.
- A velocity shader needs the previous 200 registers and the previous `wvp`: **204 more registers, 3.3 KB per draw**. The
  limit of 256 is Direct3D's and does not apply to our SPIR-V.
- About 11 skinned draws per frame in the base pass.

### Suggested method

Draw only the moving objects again, just before DLAA, into an `RG16F` target, with depth test against `S9`:

- run the translated vertex shader twice, with the current and the previous constants, and write the difference;
- use the prepass pair of the object: it has the `texkill`, so cut-outs are right;
- fill all other pixels from depth and the two cameras.

This leaves the game's own passes alone, and the median frame has about 12 such draws.

### Other cases

- **Particles and transparent objects:** 15 to 22 draws in the three frames above, no depth writes. They covered between 0 and 12 % of the pixels
  in 6 frames; the 12 % is one large, probably faint, particle sheet. Particle vertices are rebuilt by the CPU each frame, so they have no
  previous position. Leave them with the motion of what is behind them, and try DLSS's `BiasCurrentColorMask` if they smear.
- **Cut-outs:** nearly all opaque materials use `texkill` and write depth, so their depth is right. No opaque
  scene draw in the sampled frames used the alpha test.
- **Animation in the vertex shader:** 46 shaders with wind and 4 for grass. **None was drawn.** Their previous position needs the
  previous `WindMatrices` or clock, which the same method provides.
- **Scrolling textures** have no motion vectors. That is normal for DLSS and can smear.

## 5. Depth and MSAA

- `S9` is `D24S8`, full size, single-sampled, and complete at the DLAA point. It has the world and the sky scene, not the
  transparent objects.
- **The scene can be drawn without MSAA while the game believes in 4x.** The multisampled surfaces are only ever used as targets and as
  sources of `StretchRect`: three for color and one for depth per frame, always full size to the same full size. No shader
  samples them. With one sample these become plain copies.
- `GetDesc`, `GetRenderTarget` and similar must still report 4 samples, and only our own allocation changes.
- One gain: `T3` holds depth packed into 8-bit channels. Averaging packed values, as the resolve does today, has no meaning at
  silhouettes. Without MSAA that error is gone.
- The interface is drawn to the same back buffer and loses its 4x. Whether that is visible on its edges has to be looked at. If it is,
  the interface can get a 4x target of its own.

## 6. What complicates it

1. **Two cameras per frame.** Solved by the split at depth 0.8. Streamline's own camera motion cannot do it.
2. **The player is the part that needs object motion.** The first level will look bad exactly there.
3. **Frames without a camera:** loading screens (frames 700 to 749, for example). Skip DLAA, and reset it at the next world frame.
4. **Changes of camera:** character screen (20 degrees), cuts. Reset on a new projection or a large jump.
5. **Particles after the DLAA point** in 5 frames with depth of field. They must be drawn without jitter. **Corrected 2026-12-28 (stage 1):** in nearly every frame with depth of field
   of the other captures, 4,933 frames in all, for example on the character screen.
6. **Small copies of textures** are replaced by large ones while playing. A new texture changes the key, so leave textures out of
   the key if geometry alone gives one candidate.
7. The game sets a mip bias of -0.75 on one sampler. With jitter it may shimmer or may help; to be tried.

## Streamline or NGX

From NVIDIA's repositories as indexed by context7 (`nvidia-rtx/streamline` 625db07d and `NVIDIA/DLSS` 9981c635, both 2026-10-16). The DLSS
Programming Guide is a PDF and could not be read there.

| | Streamline, manual hooking | NGX directly |
| --- | --- | --- |
| Device | `slInit` before the Vulkan device, extensions from `slGetFeatureRequirements`, then `slSetVulkanInfo` | `NVSDK_NGX_VULKAN_Init_with_ProjectID` with our instance and device, extensions from `NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements` |
| Present | `presentCommon()` must run exactly once per frame; lists 8 Vulkan hooks as mandatory (present, swap chain, acquire and others) | not involved |
| Per frame | color, output, depth, motion vectors, and all of `sl::Constants` | color, output, depth, motion vectors, jitter, reset. **No matrices** |
| Camera motion | calculated if `cameraMotionIncluded` is false, with **one** `clipToPrevClip` | not calculated: vectors must be complete |
| Code | source is MIT; the DLSS binary is not | headers and binaries under the RTX SDKs license |

**Recommendation: NGX.** The one thing Streamline would save us, camera motion, is the part we have to write anyway because of the two
cameras. In return it wants a part in presentation and more DLLs. Streamline becomes interesting if frame generation or
Reflex are wanted later. Our vectors, jitter and DLAA point would stay the same.

- Streamline's DLSS plugin asks for `VK_NVX_binary_import`, `VK_NVX_image_view_handle`, buffer device address and push descriptors. The
  port already knows the two `NVX` ones.
- `NVSDK_NGX_PerfQuality_Value_DLAA` is the mode. Motion vectors are in pixels, or scaled to it with `InMVScale`.

### License, as the text states it

This is a summary of `LICENSE.txt` (14 March 2024) in `NVIDIA/DLSS`, not legal advice.

- The SDK may be distributed in object form inside an application with "material additional functionality", not on its own (1c, 2a, 4b).
- It must not be used in a way that makes it subject to an open source license (4e). **This project is under the zlib license (corrected 2026-12-28), so keep the SDK's files out of the repository**
  and out of its license: let the user point the build at the SDK and supply `nvngx_dlss.dll`.
- Only for systems with NVIDIA GPUs (supplement 1). It has to be optional at run time.
- An application with it must credit it and show NVIDIA's marks (supplement 7.1b), and NVIDIA must be told before a commercial
  release, plug-ins included (supplement 4).
- NVIDIA may update the SDK over the air (supplement 6.1).

For use on the owner's machine none of this is in the way. **Before a public release, the owner has to decide on it.**

## Plan

Effort is relative: S is a change in one place, M a new component, L several components with new tests.

| Stage | What | Effort | Main risk |
| --- | --- | --- | --- |
| 0 | Single-sampled scene behind a reported 4x; an option for it | S | a query that shows the real sample count; edges of the interface |
| 1 | Find the DLAA point and the two cameras per frame. Constant names from the shader's table, `VP` from `wvp` and `world`, reset rule. A debug view of depth and camera | M | frames in other places and modes that differ from this capture |
| 2 | Jitter through the viewport, with a test that draws one frame with and without it | S | the empty border; a pass that is missed or hit by mistake |
| 3 | Vectors from depth for both cameras, in a compute shader; NGX set up, evaluated and written to `T4` | M | sign and scale of jitter and vectors; restoring our command buffer state; extensions |
| | **First visible result: camera motion only.** The player's character smears | | |
| 4 | Object motion: keep last frame's constants, match draws, velocity variants of the vertex shaders, draw the moving objects again | L | new pipelines at first use can stutter, so they must go through the same early compilation as the others; wrong partners |
| 5 | Wind and grass, mask for particles, mip bias, presets, interface edges | M | mostly tuning by eye |

- Stages 0 to 2 can be tested without NVIDIA's SDK. A replay of the trace is a repeatable test for all of them.
- A check for stage 3 that needs no DLSS: move the previous frame with the vectors and compare it with the current one. Static pixels have to match.
- Stop and think again after stage 3: if static scenes do not look clearly better than 4x MSAA with sample shading, stage 4 is not worth it.

## What is still open

**Answered 2026-12-28, except for the second point: `docs/DLAA_HANDOFF.md`, "Stage 1".** In short: the point holds in every frame with a scene of all six captures with the corrected rule, the
limit of 0.8 and the sky camera are right everywhere, no pass reads the scene's color before the point, and nothing with wind is drawn. Whether the map was open in a capture is not known.

**From `swtor.1.trace`** (the same method works; `extract.py` first needs handling of `Reset`):

- Does the DLAA point hold in every frame, with other options, bloom, combat, the map, and after `Reset`?
- Share of moving pixels and draws, and matching, with many characters and effects.
- Trees, grass and wind: are they drawn, and does matching work with their billboards?
- Outdoors with a visible sky scene: is the sky camera still at a fixed point?
- Water, and `Distortion`: does a pass read the scene's color before the DLAA point?
- Is the depth limit of 0.8 the same everywhere, and in conversations and cutscenes?

**Only in a live session:**

- How it looks: smearing, thin geometry, particles, text in the world.
- What DLAA costs at 3440x1440, compared with what the missing 4x MSAA saves.
- Whether names and bars above characters, which belong to the interface and have no jitter, seem to shake against the scene.
- Whether NGX accepts a device created by a `d3d9.dll` inside this game, and which project ID to use.

**Not found out here:** what the DLSS Programming Guide says about the number of jitter positions, mip bias and multisampled input. Read the
PDF before stage 2.
