# DLAA: handoff

State of version 2.0, one section for each stage of the plan in `docs/DLAA_FEASIBILITY.md`. The design of stage 3 is in `docs/DLAA_NGX_DESIGN.md`.

## Stage 1

Written 2026-12-28. The analysis of the call stream: where the scene is complete, its two cameras, the class of each draw, and when
history has to be dropped. **It only records.** Nothing that is drawn changes, unless a debug view is on.

### Files

| File | What |
| --- | --- |
| `<d3d9/dlaa_camera.hxx>`, `dlaa_camera.cxx` | Matrices in double precision, camera from a matrix, depth mapping, comparison of cameras |
| `<d3d9/dlaa_frame.hxx>`, `dlaa_frame.cxx` | `DlaaFrameTracker`: the rules. Knows nothing of the device; tests play calls to it |
| `<d3d9/dlaa_log.hxx>`, `dlaa_log.cxx` | Sums for the log, and the file of `SWVK_DLAA_LOG` |
| `<d3d9/dlaa_view.hxx>`, `dlaa_view.cxx`, `shaders/dlaa_view.comp` | The debug views, a compute shader on the copy of the scene |
| `<d3d9/dlaa.hxx>`, `dlaa.cxx` | `D3D9Dlaa`, what the device keeps (`m_dlaa`), and the methods of the device with `Dlaa` in their name |

Hooks, each a test of `m_dlaa` against null: `prepareDraw` (all four kinds of draws), `Clear`, `StretchRect`, `PresentEx`, `Reset` and `initialReset`.
There is no hook for shaders and constants: a draw looks at the state, so `Set...` calls cost nothing.

### Options

| | |
| --- | --- |
| `d3d9.dlaa` | Creates the analysis (and makes multisampled targets single-sampled, stage 0) |
| `d3d9.dlaaDebug = depth` | Instead of the scene: distance of each pixel, near is bright, logarithmic up to 1000 units. The sky is tinted blue |
| `d3d9.dlaaDebug = camera` | Orange: world camera, blue: sky camera, dark blue: nothing was drawn |
| `d3d9.dlaaDebug = state` | Only the bars at the upper left. The two above have them too |
| `SWVK_DLAA_LOG=<file>` | One line per frame, separated by tabs: state, reset, surfaces, counts, both cameras, and all passes |

- Bars: green ready, gray no scene, red a scene that cannot get DLAA; blue: the sky camera was drawn; white for 30 frames: history was dropped;
  yellow: largest error of the camera, 400 pixels long for an error of one pixel.
- `depth` and `camera` need a depth buffer with one sample, so with 4x they use the game's copy. The color grading and the interface are drawn over them.
- With `d3d9.dlaaDebug`, the log has a line with the sums when the device goes away, and every 4,096 frames, because `d3dretrace` ends without that. **Without it there is no such line since stage 4.**

### The rule for the point

**The first draw with transformed vertices, or of the interface, after the depth `StretchRect`, that does not go to a texture of the size of the screen.**
Without multisampling the game copies no depth. Then the clear of color alone, which the game does between depth prepass and
base pass, takes the place of the copy, and something of the scene must have been drawn.

- **Correction to the study:** with bloom, the *first* transformed draw after the copy is not the end. It copies the scene to a second texture of the
  screen's size, and transparent objects and particles follow, into both. So draws to such a texture are passed over. The study's capture had no bloom.
- Color is the destination of the color copy after the depth copy, depth that of the depth copy. Without copies, it is what the last draw of the scene used.
- With bloom the point is the first blur (720x360), with depth of field its first pass (616x308), otherwise the color grading.

| Capture | Frames | Ready | No scene | No camera | **Scene without a point** |
| --- | --- | --- | --- | --- | --- |
| `swtor.trace` | 4,934 | 4,201 | 732 | 1 | **0** |
| `swtor.1.trace`, 14 resets | 12,796 | 11,545 | 1,248 | 3 | **0** |
| `swtor.AA.High.trace` | 1,345 | 590 | 754 | 1 | **0** |
| `swtor.AA.Very.High.trace` | 5,834 | 4,675 | 1,156 | 3 | **0** |
| `swtor.Korriban.Fight.trace` | 6,890 | 6,159 | 729 | 2 | **0** |
| `swtor.Fleet.trace` | 3,704 | 2,877 | 787 | 40 | **0** |
| All | 35,503 | 30,047 | 5,406 | 50 | **0** |

- "No camera" is no failure of the point. In the first frame of some places the game has not changed the depth range yet, so the world
  has the depth mapping of the sky. The others have only particles, whose shaders have no `world`, for example 39 frames in a row while the fleet loads. DLAA skips them.
- 1,388 of the 11,545 ready frames of the second capture have no multisampling, so the rule without copies found those.
- **Three wrong frames, all frames of a `Reset`** (3 of 11,548 frames of the second capture with a scene): the analysis still had the old back buffer. After two changes of size (2786 and 3922) it saw no scene, and in 2470 the point was
  an interface draw to a small texture, 56 draws too late. **Fixed afterwards:** the back buffer is updated in `Reset`, and the interface only ends a scene on the back buffer. Checked with tests; the long capture was not
  replayed again. The other five captures were, with the same counts as before.
- **Scene after the point:** 4,933 frames, all with depth of field (character screen, conversations). They are particles, drawn after the blur into the same texture. They must not be jittered.

### Cameras

- `wvp` and `world` are found by name in the constant table of the vertex shader, on its first draw. `VP = wvp * inverse(world)`, in doubles. The first 12 draws of each
  camera and every 16th after that are used, 32 at most; the result is the median of each element.
- **The camera of a draw needs no `world`:** `z = a * w + b` holds for the rows of `wvp` itself. `a` is 0.80 for the world and 1.00 for the sky. The line between them is 0.9.
- **0.8 is the same everywhere.** Over all draws of all ready frames `a` is 0.80001 to 0.80025 (world) and 1.00001 to 1.00031 (sky); `b` is -0.018 and -0.002. The limit for pixels
  is `DlaaFrame::getSkyDepth()`, the `a` of the frame. No object of the world reaches it.
- **The sky camera turns exactly as the world camera** (difference of the directions at most 0.000001) and does not move. **Correction:** its position is not always
  (0, -400, 0). It is (0, -100, 0) in four of the six captures. It was constant within each capture.
- Field of view: the world has 50 degrees, the character screen 20. In between, the game zooms over a few frames, by up to 0.27 of the scale from one to the next.

Error of the matrices of single draws against the result, in pixels at 3440x1440 for points 1, 10 and 100 units away, the largest of each frame:

| Capture | up to 0.001 | 0.01 | 0.05 | 0.1 | more, up to 0.16 |
| --- | --- | --- | --- | --- | --- |
| `swtor.trace` | 1,644 | 917 | 1,206 | 346 | 88 |
| `swtor.1.trace` | 288 | 11,198 | 59 | 0 | 0 |
| `swtor.AA.High.trace` | 12 | 578 | 0 | 0 | 0 |
| `swtor.AA.Very.High.trace` | 72 | 4,603 | 0 | 0 | 0 |
| `swtor.Korriban.Fight.trace` | 1,323 | 4,836 | 0 | 0 | 0 |
| `swtor.Fleet.trace` | 442 | 2,078 | 357 | 0 | 0 |

The error grows with the distance from the origin of the world, as expected of 32-bit floats: the first capture goes to 430 units. The result itself, which has no reference in a capture, is
within 0.05 pixels of a known camera in `d3d9_dlaa_camera_test`, 230 units from the origin.

### Classes of draws

`DlaaDrawClass`, for stages 2 and 4: prepass, static, skinned (`BoneMatrix...`), wind (`WindMatrices`), light (an object again: blended, with scissor), blended (particles, transparent), interface
(`vfuniforms` and others), full-screen (transformed vertices), off-screen, shadow, other. "Static" means without bones; whether an object moves is for stage 4, which compares its matrices.
**No draw of any capture has `WindMatrices`**, so wind and grass of stage 5 have nothing to be tested with.

### The reset rule

`DlaaFrame::reset` of a ready frame. History is dropped if any is set:

| Reason | When | Seen |
| --- | --- | --- |
| `kNoHistory` | the frame before was not ready: the first frame, after loading screens, after a `Reset`, after a frame without a point | 28 frames |
| `kDevice` | first ready frame after `Reset` | 14, one for each |
| `kSize` | another size of the back buffer (`Reset` comes first, so never alone) | 0 |
| `kProjection` | scale of the projection changed by more than half, or the depth range | 0 |
| `kMove` | more than 10 units from one frame to the next. Normal play: at most 0.50 | 1 |
| `kTurn` | more than 45 degrees. Normal play: at most 30.1 | 1 |

- `kMove` and `kTurn` are the same frame, 1753 of the first capture: 83 units and 176 degrees.
- A cut that is smaller keeps the history. The vectors are right for it as well, since they come from the cameras.
- **Correction:** the study gave 15.5 degrees as the fastest turn. The second capture has 30.1.

### Cost

Fight, 6,159 ready frames with about 2,400 draws each, Release build, two runs with `dlaaDebug = state`: **78.0 and 80.5 microseconds per frame** on the thread of the game, measured with the clock of the
processor around every hook (which is part of the number). The mean frame of the replay was 15.8 and 17.7 ms with it, 16.8 and 15.9 ms without: runs differ by more than the analysis costs.
Other programs ran on the machine, among them replays of another agent. With `SWVK_DLAA_LOG` it is about ten times as much, for the text. When off, it is one test of a pointer in each hook.

### Answers to the open questions of the study

| Question | Answer |
| --- | --- |
| Does the point hold in every world frame? | Yes, with the corrected rule: 30,047 ready frames, none missed, with and without 4x, FXAA, bloom, ambient occlusion and depth of field, at two sizes |
| In combat? | Yes, 6,159 frames |
| After `Reset`? | Yes, all 14. The first ready frame is the one of the reset or the next |
| With the map open? | **Not known.** Nothing in the calls says that it was opened. No frame with a scene was missed, so if it was, it did no harm |
| Is the sky camera right outdoors? | Yes, with another fixed position |
| Is 0.8 the same everywhere? | Yes |
| Do water or distortion read the scene's color before the point? | **No.** No draw of the scene reads the texture that is the color at the point, in any capture. They read the packed depth of the prepass, and the ambient occlusion |
| Frames without a world | "No scene": login and loading screens. The character screen is a scene with a camera of its own and gets DLAA |
| Trees, grass, wind | No shader with `WindMatrices` is drawn. Vegetation is instanced, without wind |

### For stage 2: what to jitter

**Every draw with `DlaaDrawInfo::isJittered`, and no other.** The device has it before the draw binds its viewport (`observeDlaaDraw` is the first thing in `prepareDraw`), so return it from there.
The value changes between draws without any call that makes the viewport dirty (shadow maps lie between light passes), so set `kViewportScissor` whenever it changes.

| Jitter | Do not |
| --- | --- |
| depth prepass: its depth is used by the base pass, which tests with `LESSEQUAL` | shadow maps (8192x4096) |
| base pass, light passes | ambient occlusion and its blurs (transformed vertices, 1340x630) |
| **the sky, with the same jitter as the world**: it is a part of the picture that DLAA gets | the copy for bloom (transformed, screen size) |
| transparent objects and particles before the point, to the back buffer and to the copies, also with two targets | everything from the point on: blurs, composition, color grading, interface |
| | **scene draws after the point** (particles with depth of field) |
| | portraits and icons (other sizes, some with a 3D camera of their own) |

- The jitter must be the same for all draws of a frame. Choose it at the start of the frame, before anybody knows whether the frame will be ready.
- The matrices of the tracker are those of the game, so they never contain a jitter of the viewport. If stage 2 changes `wvp` instead, it has to do so after the constants were read for the analysis.
- In a frame that turns out not to be ready (loading, the first of a place), the scene was jittered and gets no DLAA. That is 50 frames in all captures, most of them behind a loading screen.
- Bloom takes its copy of the opaque scene before the point, so it blurs a jittered picture that never gets DLAA. It starts at a quarter of the size; look for shimmer there.

### For stage 3: the interface

At the point, `D3D9DeviceEx::observeDlaaDraw` in `dlaa.cxx` gets `Info.isPoint`, before the draw is recorded. That is where `drawDlaaView` is called, and where DLAA goes. It has:

```cpp
const DlaaFrame& frame = m_dlaa->tracker.current();        // complete at the point
if (frame.state == DlaaFrameState::kReady) {
  m_dlaa->colorImage;                                      // Rc<SwvkImage>, the scene
  m_dlaa->depthImage;                                      // Rc<SwvkImage>, its depth
  frame.world->camera.viewProj;                            // DlaaMatrix, rows, doubles, no jitter
  frame.sky;                                               // missing if no sky was drawn
  frame.getSkyDepth();                                     // depth >= this: sky camera
  frame.reset;                                             // any flag: drop the history
  m_dlaa->tracker.previous();                              // the frame before, only if it is of use
}
```

- Without a sky camera in one of two frames, use the world camera without its movement (`right`, `up`, `forward`) for pixels at or beyond `getSkyDepth()`.
- Depth to distance: `DlaaDepthMapping::toDistance`. Depth is not reversed. `D24S8` has a stencil part, so sample a view of depth alone.
- Neither image is created for storage or sampling. `DlaaView::draw` shows how to add the usage (`ensureImageCompatibility`), which commands to use, and the barriers. It writes to the color image in place.
- `depthImage` can have several samples if `d3d9.dlaa` is off and the game uses 4x, but only without copies, which was never seen.
- Clip space is Direct3D's: y up, depth 0 to 1. Pixel centers of Direct3D 9 are at whole numbers; the viewport has the half pixel, not the matrix.
- NGX's reset flag is `!frame.reset.isClear()`. If a frame is not ready, do not evaluate; the next one that is has `kNoHistory`.

For stage 4: `DlaaDrawInfo::drawClass` of every draw, and the registers in `DlaaShaderInfo`.

### Tests

| Test | What |
| --- | --- |
| `d3d9_dlaa_camera_test` | a known camera comes back from 40 objects with matrices rounded to floats, also with 15 of 55 from another camera; depth mapping; distances and angles |
| `d3d9_dlaa_frame_test` | point in seven kinds of frames (4x and 1x, bloom, depth of field), loading screens, portraits, classes, both cameras, every reason for a reset, constant tables |
| `d3d9_dlaa_log_test` | sums, the line, the file |
| `d3d9_dlaa_test` | without an option there is no analysis (`m_dlaa` stays null); options; frames and a reset with another size |
| `real_d3d9_dlaa_test` | a scene with two cameras on the driver, both debug views and the bars pixel by pixel, on all descriptor models, with validation |

### Not verified

- **No visible sky in a debug picture.** The two frames that were looked at in both views (2450 of the first capture, 1800 of the fight) show the world only, apart from cracks between objects. The split by depth on pixels of the sky is checked in
  `real_d3d9_dlaa_test`, and by the numbers above.
- The bars are checked by a test, not in a replay: `d3dretrace` takes its pictures before `Present`, which draws them.
- With `d3d9.dlaa = True` only the first capture was replayed. Same counts, no call fails, nothing in the log.
- Nothing was run in the game itself, only replays. `d3dretrace` makes full screen windowed.
- The frames of a `Reset` after the fix (see above), in a replay.
- Whether the map was open in any capture.

## Stage 3a: NGX in the backend

Written 2026-12-28. Everything that DLAA needs from the backend, without the frontend: nothing in `src/d3d9` calls it yet. The design is
`docs/DLAA_NGX_DESIGN.md`, corrected where a measurement says otherwise. Measured on an RTX 4080 with driver 621.47 and DLSS 310.9.16.

### Files

| File in `src/swtor-vk` | What |
| --- | --- |
| `<swtor-vk/ngx.hxx>`, `ngx.cxx` | `SwvkNgx`: what the frontend uses. Order of the calls, failures, images, state of the context |
| `<swtor-vk/ngx_api.hxx>` | `SwvkNgxApi`: the calls to NGX as an interface, without a type of NVIDIA. Tests put their own in its place |
| `ngx_api.cxx` | The only file with NVIDIA's headers. `ngx_api_none.cxx` stands in for it in a build without the SDK |
| `<swtor-vk/ngx_library.hxx>`, `ngx_library.cxx` | Finds the DLL and reads versions. Does not load it |

No file has the notice of NVIDIA: none is derived from their samples or helpers. `ngx_api.cxx` includes headers and calls the API, with calls of our own.

### Interface

```cpp
const auto ngx = makeRc<SwvkNgx>(device);          // calls nothing
ngx->init();                                       // once, 1.9 s, starts NVIDIA's updater
ngx->setFeature(context, {.extent = size, .preset = device->config().dlaaPreset});
ngx->evaluate(context, {.color = ..., .depth = ..., .motionVectors = ..., .output = ...,
                        .jitterX = jx, .jitterY = jy, .reset = ...});   // each frame
```

- Each returns a `dakt::Result` with an `SwvkNgxError`. A failure is in the log once; after it, nothing calls NGX until the next `setFeature`.
- All on the CS thread, the destructor as well. What was recorded has to be submitted before the destructor.
- `checkSupport()` says without NGX whether it is worth trying: option, driver, DLL, extensions.
- `setFeature` with the same size keeps the feature. With another it flushes the context and waits for the GPU.
- `output` is an image of the caller, and not the color image. The alpha that NGX writes was not looked at.

| Option | Default | |
| --- | --- | --- |
| `d3d9.dlaa` | `False` | The backend reads it too, since it changes how the device is created |
| `swvk.ngxPath` | empty | Folder of `nvngx_dlss.dll`, looked at before that of the program. Relative to the program |
| `swvk.dlaaPreset` | `default` | `J`, `K`, `L`, `M`. Since 2026-12-28, `default` is the model of the game's setting, see "The game's menu selects the model" |

### What differs in the device

Only if `d3d9.dlaa` is on, SWVK was built with the SDK, the DLL was found, the driver is NVIDIA's, and it has all four device extensions:

- instance: `VK_KHR_get_physical_device_properties2`;
- device: `VK_NVX_binary_import`, `VK_NVX_image_view_handle`, `VK_KHR_buffer_device_address`, `VK_KHR_push_descriptor`. **No feature changes.**

In all other cases, and in safe mode, the requests are those from before. `core_ngx_test` compares names, order, features and structures.
`hasCudaInterop()` stays false with these extensions. Otherwise every view and sampler of the game would get a Vulkan object that only NGX's four images need; `SwvkNgx` creates those itself.

### Signs, measured

**Jitter: pass what the picture was moved by, x to the right and y down. Vectors: from the current frame to the previous one, in pixels.** As in the design.

A soft pattern, moved by 0.4 pixels in all of 16 frames, and where it is in the output:

| NGX is told | moved right | moved down |
| --- | --- | --- |
| **+0.4, as moved** | **-0.05** | **-0.05** |
| -0.4 | +0.85 | +0.85 |
| 0 | +0.40 | +0.40 |

Thin lines, a fine checker and slanted edges, 640x360, 64 frames, 16 positions of a Halton sequence (2, 3). Error is the root mean square difference from a picture with 64 samples per pixel, in steps of 1/255:

| | Error |
| --- | --- |
| one sample per pixel, no DLAA | 28.66 |
| **still, jitter (+x, +y)** | **5.54** |
| (-x, +y), (+x, -y), (-x, -y) | 6.98, 6.70, 8.46 |
| jittered, but NGX is told 0 | 8.78 |
| no jitter at all | 20.56 |
| **3.5 pixels per frame to the right, vector (-3.5, 0)** | **13.38** |
| the same with (+3.5, 0), with 0 | 48.36, 50.18 |
| **3.5 pixels per frame down, vector (0, -3.5)** | **6.82** |
| the same with (0, +3.5), with 0 | 43.74, 44.09 |

The errors alone separate the signs of the jitter by only 20 to 50 percent. The first table is the proof.

### What NGX does with Vulkan

The test hands NGX functions that note each call.

| | Calls |
| --- | --- |
| `init` | 84 kernels, 3 compute pipelines. Nothing is recorded |
| create | 136 copies and barriers, into the given command buffer. 6 images, 9 buffers |
| evaluate | 14 `vkCmdCuLaunchKernelNVX`, 22 `vkCmdPipelineBarrier`, one clear |
| **queues** | **never used**, nor waited for, in any call |

- **Layouts:** NGX records no layout transition for our images, only for its own. All ours are in `GENERAL` before and after. That works with and without unified layouts. **Correction:** no transition to `SHADER_READ_ONLY_OPTIMAL`.
- It creates views of its own from the `VkImage`, so the image has to outlive the call. `SwvkNgx` keeps the storage until the next frame.
- A feature can be used in the command buffer that creates it. `setFeature` and `evaluate` in one list are fine.
- **State:** NGX binds no pipeline, no descriptor set and no push constants in what was seen. We still treat all of it as lost: `beginExternalRendering()` marks everything dirty, `SwvkCommandList::recordExternal()` binds heaps or descriptor buffers again, and a full barrier follows.

**Descriptor heaps, our default, break NGX without a special step.** Its kernels read images through handles into the driver's own heap. While one of our heaps is bound, they read something else: the picture is black, without any message, and the
device is lost after some hundred frames (seen in the first run). By the specification, binding a descriptor set invalidates the heaps, so `SwvkNgx` pushes a set that nothing reads right before NGX. With that, all three models work, and DLAA refuses none.
**That the driver switches back at this point is observed, not promised.** If a later driver shows a black picture, look here first; `real_ngx_test` finds it.

### Cost

3440x1440, without the validation layer, median of 40 frames. Two runs; the machine was not idle.

| | |
| --- | --- |
| `init` | 1.9 s, twice. With the layer: 1.8 to 2.0 s in nine starts, and 2.3, 2.4 and 4.0 s in the three of one run |
| create | about 30 ms, the GPU included |
| evaluate, J or K | **1.0 ms** on the GPU (0.94 to 3.6), 1.2 to 1.5 ms per frame if 40 are submitted at once, 0.05 ms on the CPU |
| evaluate, L | 4.3 to 4.5 ms |
| evaluate, M | 3.4 to 3.6 ms |
| video memory, J or K | 189 MiB allocated by NGX itself; about 382 MiB with the driver's own memory, see "Stage 3b: evidence and memory" |
| video memory, L and M | 637 and 657 MiB |

The memory is freed with the feature (`FreeMemOnReleaseFeature`). Without that it stayed, and that of the next size came on top.

**Recommendation: `init` once, when the Direct3D device is created and before the back buffer, and wait for it.** It adds 1.9 s to the start of the game, only with `d3d9.dlaa` on and a DLL. Stage 0 has to know before the first surface whether DLAA works,
and later it would be a stall in the game. Never in `Reset`: there `setFeature` is enough, with 30 ms.

### Depth

`R32F`, `D32F`, `D24S8` and `D32FS8` are all accepted, with a view of the depth alone. For J and K the pictures are identical. So **the copy to `R32F` is not needed** for NGX; the game's `D24S8` can go in directly. The jump at 0.8 was not tested.
The depth matters where vectors differ: a flat one changes the test picture by 8 to 13 steps. L and M give one of two pictures in turns, also with the same input, and each format gives one of these two.

### The DLL

The one in the configured folder was loaded, 310.9.16. `C:\ProgramData\NVIDIA\NGX\models\dlss` has the same version, so **which one wins if the downloaded one is newer is still open**. The log names every DLSS file that is loaded.

### Validation

- **No message**, neither from NGX nor from us, in all three models. Synchronization validation is on for descriptor buffers and the legacy model.
- **One message of NGX with synchronization validation, only for L and M:** `SYNC-HAZARD-WRITE-AFTER-WRITE`, `vkCmdClearColorImage` on its own image `nv.ngx.dlss.resource`, which does not wait for the layout transition before it. We cannot fix it.
  The device that uses these presets goes without synchronization validation. That is no filter, but the owner should know: the rule says to fix or report, and this is the report.
- The test notes which messages come while a call of NGX runs and lists them apart. They fail the test like all others.

### Tests

| Test | What |
| --- | --- |
| `core_ngx_test` | without NGX, on the fake driver: options, folders, versions, what the device is created with, every failure with the calls that follow it, commands around NGX in all models. Without the SDK, only the first part |
| `real_ngx_test` | everything above on the driver. **Skipped unless `SWVK_TEST_NGX=1`**; four starts of NGX for each run |

Starts of NGX for this stage: 14. Processes of `nvngx_update.exe` seen in the two runs that were watched: 15 each. All ended by themselves.

With the option off no NGX symbol can be reached: only `NgxApi` in `ngx_api.cxx` calls them, only `SwvkNgx::init` starts it, after `checkSupport`, and nothing in `src/d3d9` creates a `SwvkNgx` yet.

### For the frontend

1. `makeRc<SwvkNgx>` and `init` on the CS thread at device creation. Its result, not the option, decides about multisampling.
2. `setFeature` there and in `Reset`.
3. At the point: vectors, `evaluate`, copy RGB of the output back. Jitter as in stage 2, with the sign above.
4. If `evaluate` fails, stop the jitter.

### Not verified

- Nothing ran in the game or in a replay. The runtime looks up profiles by the name of the program.
- Real failures of NGX (old driver, refused by NVIDIA, no memory) are only played by a stand-in.
- Two Direct3D devices with DLAA at the same time, a lost device during a call, and GPUs other than this one.
- The alpha of the output, the depth range with the step at 0.8, and the quality of L and M.
- Whether the downloaded DLL wins, see above. Which call starts the updater was not separated.

## Stage 3b: motion vectors

Written 2026-12-27. The vectors of everything that only moves because the camera does, and images in files for the tools. Nothing here is from NVIDIA's SDK.

| File in `src/swtor-vk` | What |
| --- | --- |
| `<swtor-vk/motion_vectors.hxx>`, `motion_vectors.cxx` | Cameras of two frames in, push data of the shader out. All in doubles. `referenceMotion()` is for tests |
| `shaders/motion_vectors.comp`, `<swtor-vk/meta_motion.hxx>`, `meta_motion.cxx` | The compute shader and its pipeline |
| `context_motion.cxx` | `SwvkContext::computeMotionVectors()` and `SwvkContext::dumpImage()` |

### Derivation

```text
u       = pixel - jitter                        where the pixel would be without jitter. Pixel centers are at whole numbers (Direct3D 9)
clip    = (2 u.x / W - 1, 1 - 2 u.y / H, (depth - minDepth) / (maxDepth - minDepth), 1)
delta   = (previous - current) * inverse(current) * clip            both are viewProj matrices without jitter
vector  = (W/2 * (delta.x - clip.x * delta.w), -H/2 * (delta.y - clip.y * delta.w)) / (1 + delta.w)
```

- **Only the jitter of the current frame matters**, for finding the point that the pixel shows. The previous one cancels: the vector ends where the point would have been without jitter, and NGX is told the jitter apart.
  `SwvkMotionCameras::previousJitter` therefore has no effect; a test says so.
- **The difference of the matrices is taken before anything is multiplied.** With equal matrices all numbers of the shader are 0, so the vectors are exactly (0, 0), for each jitter.
  `previous * inverse(current)` would only be close to the identity. It has to be the same matrix bit by bit: two medians of a still camera that differ by rounding give a small motion.
- `1 + delta.w <= 0`: the point was behind the camera, (0, 0), as in the design. Longest vector: 32,768.
- The shader calculates with `pixel - center` and `depth - pivot`. The pivot is the depth of what is infinitely far away (0.8 for the world), so the difference is exact for far pixels, where nearly all digits cancel.

### Precision

3440x1440, 430 units from the origin of the world, distances 0.0226 to 1,100, pixels on a grid whose previous position is on the screen. Largest error in pixels:

| Movement in one frame | **Shader** | One float matrix, without center and pivot | 24 bits of the depth buffer |
| --- | --- | --- | --- |
| 0.014 units, 0.05 degrees | **0.0002** | 0.0006 | 0.00004 |
| 0.14 units, 2 degrees | **0.0002** | 0.0023 | 0.0004 |
| 0.5 units, 15.5 degrees | **0.0008** | 0.0108 | 0.0013 |
| 0.5 units, 30.1 degrees | **0.0009** | 0.0099 | 0.0014 |

- The simple form would have been good enough as well; this one costs nothing more. The sky is at most 0.0002 off.
- The matrices themselves are up to 0.16 pixels off (stage 1). That is far more than all of the above.
- **`RG16F` is the limit for long vectors.** Steps are 1/16 pixel from 64 pixels on, 1/8 from 128, 1/4 from 256. The error is half a step, so it passes 1/16 pixel from 256 pixels per frame on.
  That is a turn of about 9 degrees in one frame at 3440x1440, in the middle of the screen. It is 1/2048 of the vector at most, and should not be visible in such a turn; that was not looked at with NGX.
- **Nvidia's driver cuts off when it stores a half float** (measured: errors up to 0.99 steps, always too short). So the shader rounds to the nearest one itself: 0.49 steps.

### For the frontend

- Both cameras always have to be filled in. If one of two frames has no sky, build that pair from the world camera without its movement. A matrix that cannot be inverted gives no motion.
- `motion` can be any `RG16F` image with one sample. `depth` can be the view that the game draws with. The usage that is missing is added at the first call, which moves the image to new memory once.
- Both images are in their own layout between commands, tracked by the context. A `SwvkNgx::evaluate` can follow directly.
- The viewport of the scene has to begin at (0, 0) and have the size `extent`. Stage 2 saw no other.

### Files with images

`dumpImage(view, path)`, little-endian: `SWVKIMG1`, then width, height, `VkFormat` of the image, bytes per texel (`uint32` each), then the rows from the top without gaps.

- Depth-stencil images: depth alone, as Vulkan copies it. `D24S8` (129) has 4 bytes with depth in the low 24 bits, **the high 8 are set to 0**. `D32FS8` (130) has a float of 4 bytes.
- First level and layer of the view. The whole image has to have one sample; compressed and planar formats give a line in the log and no file.
- It submits the command list and waits for the GPU. Only for debugging.

### Cost

3440x1440, `D24S8`, without the validation layer, by timestamps, 60 runs on a shared machine (RTX 4080): **at least 39 microseconds, median 40** on the GPU, with the barriers around it.

### Tests

| Test | What |
| --- | --- |
| `core_motion_vectors_test` | exact zeros for five pairs of jitter, known moves and turns with both cameras, the limit of the sky, part of the depth range, behind the camera, precision (the table above, with limits) |
| `real_motion_vectors_test` | on the driver, all descriptor models and without unified layouts, with synchronization validation: each pixel of planes and sky against `referenceMotion`, `D24S8` and `D32FS8`, depth and stencil unchanged, cleared and read again, files read back, time |

### Not verified

- Nothing ran in the game or in a replay, nor together with NGX.

## Stage 0

Written 2026-12-27. With `d3d9.dlaa = True` (default `False`), every multisampled render target and depth buffer really has one sample. **Since stage 3b, only if DLAA works.** The game is told
what it asked for. Since 2026-12-28, the game can run at any level, and "Off" is no DLAA. With the option off, the only difference is one more number in each texture, which is set when it is created.

### How it works

`D3D9CommonTexture` keeps the description that the application gave and has `getSampleCount()` for the number of samples of the image. The rule for new code: **whatever the application
is told or refused depends on `desc()`, whatever is drawn or copied on `getSampleCount()` or the image.** The driver still has to support the count that was asked for, so a count that fails without the option fails with it.

| Place | Depends on | With the option |
| --- | --- | --- |
| `GetDesc` of surfaces, `GetPresentParameters`, parameters given back by `CreateDevice` and `Reset` | description | unchanged |
| `CheckDeviceMultiSampleType` | driver | unchanged |
| Validation in `CreateRenderTarget`, `CreateDepthStencilSurface`, back buffer, automatic depth buffer | description | unchanged |
| No `LockRect` on multisampled surfaces and back buffers; `GetRenderTargetData`, `UpdateSurface` refuse them | description | unchanged |
| `createPrimaryImage` | support by description, image by `getSampleCount()` | **one sample** |
| `StretchRect` (color, depth and stencil) | image | `vkCmdCopyImage2`: no linear-light average, no pass for sample 3 of depth, no pass for stencil bits. No change in the function |
| `StretchRect` to another size or format | image | an ordinary blit |
| Presenting, GDI fallback, `GetFrontBufferData` | image | reads the back buffer directly |
| `RESZ` | `getSampleCount()` | a copy |
| `D3DRS_MULTISAMPLEMASK` | `getSampleCount()` | ignored, as Direct3D 9 does without multisampling. Before, bit 0 would have decided about everything |
| Alpha to coverage (`ATOC`, `A2M1`) | `getSampleCount()` | off, and the alpha test stays on |
| `D3DRS_MULTISAMPLEANTIALIAS`, `d3d9.forceSampleRateShading` | backend | no effect with one sample |
| `bindFramebuffer` in `device_bind.cxx`: targets and depth must have the same count | image | see below |

What the application could still notice; the game uses none of it in any capture:

- **Occlusion queries** count samples, so they give about a quarter. Not scaled.
- **`GetAvailableTextureMem`** is higher by the memory that is saved.
- **A mask that turns off all four samples** draws nothing with 4x, and everything here.
- **A target with one sample together with a depth buffer of 4x**: without the option the depth buffer is not bound, with it, it is. The game does this for targets of 64x64, but only without depth and stencil test.

### Checks

- `d3d9_sample_count_test` (fake driver): what is reported, what is created and what is refused, with the option off, absent and on, also after `Reset`. `d3d9_device_resolve_test`: color and depth are one copy command without a render pass.
- `real_d3d9_sample_count_test`: a scene with depth, stencil, blending and alpha test, drawn to 1x, "4x" and "8x" with the option equals 1x without it, bit for bit, in color, depth and stencil, in all three
  descriptor models; with the default states, without `MULTISAMPLEANTIALIAS`, with a sample mask and with alpha to coverage. It also checks that 4x without the option differs.
- Five planted errors were all found.
- **Replays**, a build of 1.0 with only this stage. To know what "no multisampling" has to look like, a small `d3d9.dll` in front of another one took the samples out of `CreateDevice`:

| | High, 5 frames | Fight, 8 frames |
| --- | --- | --- |
| Option on, against **our own DLL without multisampling** | **every pixel equal** | **every pixel equal** |
| Option on, against **Microsoft's without multisampling** | 0 to 0.007 % of the pixels differ, 0.000 % by more than 8 | 0.002 to 0.017 %, 0.000 % |
| Option on, against Microsoft's with 4x | up to 0.87 % by more than 8 | 0.51 to 0.83 % |
| Microsoft's without, against Microsoft's with 4x | the same: up to 0.87 % | the same |
| Option off, against Microsoft's with 4x (limit 0.06 %) | up to 0.017 % | 0.005 to 0.015 % |

  No failed call, no error and no warning in the log in any of them. Frame 600 of `swtor.AA.High.trace` has 3,566 wrong pixels in solid areas against 4x; Microsoft's own two pictures have 3,611 there.
- Validation with synchronization, option on, `swtor.AA.High.trace`: only the known message about shader outputs without a target.

### What it saves

Fight, frames 800 to 6600, 3440x1440, RTX 4080, driver 621.47, filters of the game. GPU time from time stamps around every submission of the graphics queue, three runs each in turn, GPU at 2,625 MHz in all of them:

| GPU time per frame, ms | Mean of each run | Mean / median / 99 % of the lowest of three |
| --- | --- | --- |
| Option off | 1.940, 1.943, 1.954 | 1.895 / 1.934 / 2.169 |
| Option on | 1.718, 1.736, 1.719 | 1.679 / 1.701 / 1.953 |
| **Saved** | **0.22 (11 %)** | 0.216 / 0.204; 5 % to 95 % of the frames: 0.14 to 0.31 |

| Memory of the process, frames 1500 to 6600, MiB, 3 runs each | Option off | Option on | Microsoft's |
| --- | --- | --- | --- |
| Video memory, median | 1,401 to 1,402 | **1,285** | 1,009 to 1,109 |
| Video memory, peak | 1,465 to 1,466 | **1,344 to 1,349** | 1,102 to 1,153 |
| Private bytes, median | 2,320 to 2,324 | **2,188 to 2,201** | 1,930 to 1,940 |

117 MiB of video memory. Three samples of 3440x1440 with 4 bytes, for color and depth, are 113.

- **So the missing 4x pays for about 0.2 ms of DLAA and no more.** The scene is light for this GPU, and the pixel shaders run once per pixel either way.
- **Frames per second: not measured.** The replay is limited by the processor, and the machine was too busy (Microsoft's own runs took 105 to 201 s), so that series says nothing about it.
- The conditions of `measure_replay.py` were **not** met: a stream of the screen used the encoder the whole time, and builds and replays of others ran. The GPU times agree within 1 % between runs nevertheless.

### Pipelines and the first launch

The sample count is a part of the state of a pipeline. Of the 580 pipelines in `known_pipelines.txt`, 323 have 4 samples, and 218 of these have no twin with one.

Fight, one run each, on a busy machine:

| | Empty caches, option off | Empty caches, option on | Second start, option on |
| --- | --- | --- | --- |
| Pipelines in the database before | 0 | 0 | 203 |
| Waits of drawing for shaders longer than a few ms | 4, frames 1 to 4 | **18: 3 in frames 1 to 4, 15 in 483 to 539**, 8 to 65 ms each | **0** |
| All waits up to the last line in the log | 7, 75 ms | 20, 724 ms | 0 |

- **First start:** the shaders are the same, and new variants are linked at once from their libraries while the complete ones are compiled in the background. But the workers begin with the 4x pipelines of the list, which nobody
  needs, so some libraries came too late. All of these waits were on the loading screen; the world begins at frame 772, and there was none in it. A start with the caches of a session without the option has the libraries already; that was not tried.
- **The database learns them.** After the first start it had 203 pipelines (205 without the option). The two sessions share 66. The second start knew them and did not wait.
- **Old ones stay.** An entry is only dropped if its shaders are missing for 20 sessions, whatever its number of samples. Somebody who has used both settings compiles the pipelines of both at each start, in the background.
- **Proposal, not built:** with the option on, change 4 samples to 1 while the built-in list is read (`SwvkPipelineStore::addSeed`). The list then fits, without another list.

### Notes

- `measure_replay.py --configs heap,dlaa` measures with the option. `replay_trace.py` gets it through `SWVK_CONFIG_FILE=<file with d3d9.dlaa = True>`.
- The interface loses its 4x as well, since it goes to the same back buffer. Whether its edges look worse has to be judged in the game.
- Not tested in the game itself.

## Stage 2

Written 2026-12-27. The jitter: the scene is drawn with an offset below a pixel, another one in each frame, through the viewport.
**Since stage 3b, only while DLAA is active.** Without NGX (`d3d9.dlaaEvaluate = False`) the scene shakes by up to half a pixel; `d3d9.dlaaJitterPhases = 0` stops that.

### Files

| File | What |
| --- | --- |
| `<d3d9/dlaa_jitter.hxx>`, `dlaa_jitter.cxx` | `DlaaOffset`, `getHaltonOffset()` and `DlaaJitter`, the position in the sequence |
| `DlaaFrameTracker`, `DlaaFrame::jitter` | Owns the sequence, and keeps the offset of each frame |
| `moveDlaaViewport()` in `dlaa.cxx` | Called for each draw: the offset of the frame if `isJittered`, otherwise none. Makes the viewport dirty if that is a change |
| `bindViewportAndScissor()` in `device_bind.cxx` | Adds the offset to x and y of the Vulkan viewport. Size, depth range and scissor stay |

### The convention

```text
viewport.x += jitter.x      viewport.y += jitter.y      in pixels, x to the right, y down, from -0.5 up to but not including 0.5
```

**What is at (x, y) without jitter is drawn at (x + jitter.x, y + jitter.y).** `real_d3d9_dlaa_jitter_test` proves it: a rectangle with edges between pixels covers exactly the pixels that this rule gives,
for all 16 offsets. These are the numbers that `docs/DLAA_NGX_DESIGN.md` section 7 wants to pass to NGX without a change of sign. **Whether NGX reads them that way can only be seen with NGX.**

### The sequence

- Halton with the bases 2 and 3, numbers 1 to 16, minus 0.5. `d3d9.dlaaJitterPhases` (default 16, 0 to 1024) sets the length; 0 is no jitter.
- It moves on in `endFrame()`, once for each ready frame. The offset is known before the first draw of a frame.
- **Nobody knows at the start of a frame whether it will be ready, so the frame before decides.** After one that was not ready, there is no jitter. So the first frame of a history has (0, 0),
  and loading screens have none.
- After a ready frame with a reset flag (a cut) the sequence starts again. The frame of the cut itself keeps the offset that it was drawn with, which is right for NGX.
- A frame that is not ready after one that was is drawn with an offset for nothing. The log counts those with a scene ("jitter without DLAA"): 1 in each of the two captures below.
- `d3d9.dlaaDebug` without `d3d9.dlaa` does not move anything.

### For stage 3

```cpp
const DlaaFrame& frame = m_dlaa->tracker.current();
frame.jitter;                                 // DlaaOffset, of this frame
m_dlaa->tracker.previous()->jitter;           // of the frame before. previous() is empty without a history
m_dlaa->tracker.setJitterPhases(0U);          // if NGX is missing or has failed. From the next frame on
```

- The matrices of both cameras have no jitter, so vectors calculated from them have none either.
- **`setJitterPhases()` does not change the frame that has begun.** Its draws are recorded already.
- After it is turned on again, the offsets go on after the next ready frame.

### Which draws, and what it costs

| | Fight, 6,159 ready frames | `AA.High`, 590 ready frames |
| --- | --- | --- |
| Viewport updates only because of the jitter | **1 per frame**, never more (none in 42 frames) | 1, never more (none in 50) |
| Jittered draws with a viewport that is not the whole target | **0** of 7,553,728 (first 6,144 frames) | not counted |
| Fixed function and unknown shaders before the point | 0 | 0 |

- The one update is at the point or close to it. Everywhere else the target changes as well, and that sets the viewport anyway: about 40 times per frame.
- One update takes about 190 clock cycles on the thread of the game and 90 on the CS thread, **less than 0.2 microseconds per frame**. That was measured with a build that is not kept. It is not visible in the time of a frame.
- The whole analysis had 98 microseconds per frame in this run, against 78 and 80 in stage 1. The machine was compiling at the same time, so this says nothing about the jitter.
- With `d3d9.dlaa` off there is a second test of `m_dlaa` against null, in `bindViewportAndScissor()`.
- Shadow maps have viewports for their cascades (2048x2048 parts of 8192x4096). They are never jittered. The sky uses the whole target, and depth 0 to 1.
- `Clear` takes the viewport of the game, not the one of Vulkan, so it does not move.

### Results

**Tests.** With the jitter, a scene of overlapping triangles is equal in every pixel to one whose vertices were moved by the same offset, and to one without prepass and `EQUAL` tests. All 16 offsets, all descriptor models,
no validation message.

**Accumulation.** Test scene, pixels at edges, error of the coverage: one frame 0.196 (at most 0.508), average of 16 frames 0.038 (at most 0.170).

Captures, a standing camera, average of 16 frames of the finished picture. Edges with more than 50 of 255 levels, share of those that are a step within one pixel (more than 90 % of the difference):

| | One frame | Average of 16 without jitter | **Average of 16 with jitter** |
| --- | --- | --- | --- |
| `AA.High` 840 to 855, horizontal / vertical | 40.5 % / 41.1 % | 39.9 % / 40.7 % | **14.8 % / 24.3 %** |
| Fight 6700 to 6715 | 20.9 % / 28.9 % | 20.8 % / 28.9 % | **9.4 % / 20.6 %** |

- These include edges of the interface that move over the scene or are transparent, and textures, so they do not go to 0. This is the picture at the end of the frame, not at the point: `d3dretrace` takes its pictures there.
- The movement of each frame, estimated from the pictures, has the sign and order of the 16 offsets in both captures, and about 0.8 of their size (the estimate leaves out strong edges).
- **The interface stays where it is.** In an opaque window of `AA.High`, text is equal up to 1 level of 255 over the 16 frames, and its movement is below 0.0001 pixels. The rest differs with what shines through.

**Replays**, with stage 0 complete in the code (targets really have one sample); its section above was written while these ran:

| | Fight | `AA.High` |
| --- | --- | --- |
| Option off, against the DLL before stage 2 | 8 frames, equal in every pixel | 5 frames, equal |
| Option on: calls that fail, lines of errors or warnings in our log | 0 | 0 |
| Option on, 16 phases against 0 | 100, 300 (no scene) and 535 (first of a history) equal | 100, 300, 500 (no scene) equal |
| Validation, option on | not run | only the message that `replay_trace.py` lists as known |

### Tests

| Test | What |
| --- | --- |
| `d3d9_dlaa_jitter_test` | values, range, period, restart, stop |
| `d3d9_dlaa_frame_test` | the offset of each frame and the one before, cut, loading screen, `Reset`, turned off |
| `d3d9_dlaa_viewport_test` | the viewport of the backend for each kind of draw in a frame, scissor, `GetViewport`, a smaller viewport; nothing with the option off or 0 phases |
| `real_d3d9_dlaa_jitter_test` | direction, moved vertices, prepass and `EQUAL`, light pass, another target, draws after the point, border, average |

### The border of the screen

The study expected an empty line of pixels at the border. **There is none on this driver** (Nvidia): geometry that goes beyond the screen fills it, in the test for all 16 offsets, and in the capture. Vulkan does not promise that:
a driver that clips exactly at the viewport would leave the line empty. NGX needs an Nvidia GPU, so this is no problem now.

### Not verified

- What NGX makes of the sign.
- Screen coordinates that pixel shaders calculate from `wvp` (ambient occlusion, packed depth) stay without jitter, up to half a pixel off. No fault was looked for beyond the pictures above.
- Shimmer of bloom, which gets a jittered picture.
- Nothing was run in the game itself.

## Stage 3b: pipelines and LOD bias

Written 2026-12-27. Two things that change while DLAA works. "Works" is `m_dlaa != nullptr && m_dlaa->isActive()`, not the option.

### Where it switches

`D3D9DeviceEx::applyDlaaActivity(bool isActive)` in `device_bind.cxx`, called in three places: in the constructor of the device after `startDlaa()`, before the list of known pipelines and the first shader; at the end of `initialReset`; and
at the end of a `Reset` that succeeds. The decision (`decideDlaa()`) comes before the last two. Nothing else reads `isActive()` for this.
**If NGX fails in the middle of a session (`kStopped`), bias and pipelines stay as they are until the next `Reset`**: depth prepass and base pass must have the same samplers, and the images keep their one sample as well.

### Known pipelines

- `SwvkPipelineDatabase::setSingleSampled(true)`: `takeNext()` changes each multisampled entry with `toSingleSampled()` before a worker compiles it, and never returns the same pipeline twice.
  The list in the DLL and the file go the same way. Entries and file stay as they are, so a session without DLAA still has its 4x pipelines.
- It can change at any time. Multisampled entries whose shaders exist are queued again, in the other form. What has been compiled is not compiled again.

| State | With one sample |
| --- | --- |
| `ms.sampleCount` | 1. It stays 0 if there is no target |
| `ms.sampleMask` | `0xFFFF`: `D3DRS_MULTISAMPLEMASK` is ignored without multisampling |
| `ms.enableAlphaToCoverage` | **not converted, the entry is skipped.** The draw tests alpha instead, and the entry does not have the function (it says `ALWAYS`). The game never uses it, no entry of the list has it |
| `rs.sampleCount` | **unchanged.** It is `D3DRS_MULTISAMPLEANTIALIAS`, which does not depend on the target |
| Sample shading, sample locations | not in the key: a flag of the shader, and derived from the two counts |

The list, 580 pipelines:

| | |
| --- | --- |
| Converted (all from 4 samples) | 323 |
| of these, already in the list with one sample | 105 |
| of these, new | 218 |
| **Different pipelines in the end** | **475** |

Not covered: a target with one sample together with a depth buffer of 4x. Stage 0 binds that depth buffer and multisampling does not, so the draw has another depth format in its key. Such an entry has one sample already
and is compiled as it is; the right one is learned when it is drawn.

**Cold start, not measured yet.** After all parts of 3b are there, with a Release build and NVIDIA's DLL where `isActive()` needs it:

```sh
python -I tools/swtor/measure_replay.py run --work <ignored folder> --dll <build>/src/d3d9/d3d9.dll --configs heap,dlaa \
    --runs 3 --warm-up 0 --cold --set cold --trace apitrace/swtor.Korriban.Fight.trace
```

The waits are in `<ignored folder>/out/cold_dlaa_<n>.log`: the lines `drawing waited`, and the totals in the last line `Pipelines:`. Before: 20 waits, 724 ms; without the option 7 and 75 ms (one run each).

### LOD bias

```text
game's bias + d3d9.samplerLodBias + (-0.25 from 8x anisotropy on, NVIDIA only) + d3d9.dlaaLodBias while DLAA works
```

- `d3d9.dlaaLodBias`, default -0.5, limited to -2 to 1. `d3d9.clampNegativeLodBias` does not affect it.
- Not for samplers with a negative bias of the game (the interface), not in draws to an `R32F` target (shadow map), not for textures with one level,
  and **not for textures that the shader reads with a level of its own** (`texldl`), see "Stage 3b: no bias for explicit levels".
- **It belongs to the sampler and not to draws with jitter**, which section 7 of the design wanted. So the interface gets it where it has mips and no bias of its own. In the trace, 110 of 4.6 million draws of the interface have mips.
- What a switch costs: a `Reset` marks all 16 slots as changed anyway, so nothing is bound more often. For each different sampler the next draws create one more, once. The old ones stay in the pool (2,048) and are found again after
  the next switch. How many different samplers the game has was never counted. Without a switch, `applyDlaaActivity()` marks nothing.

### Tests

| Test | What |
| --- | --- |
| `core_pipeline_database_test` | conversion, order, duplicates, alpha to coverage, the file keeps its entries, switching in both directions |
| `core_pipemanager_test` | no pipeline with 4 samples is compiled; the sessions before and after compile the same as ever |
| `d3d9_known_pipelines_test` | the numbers above; without DLAA the list is compiled as it is, in its order. **The numbers change with the list** |
| `d3d9_device_draw_test` | the converted state equals that of the same draw with stage 0, for 6 combinations of render states; the bias in 11 more combinations, and the switch |
| `d3d9_dlaa_activity_test` | with a stand-in for NGX: the bias from the start, after a failure in a session, after resets that fail and work, and none without the runtime |
| `d3d9_options_test` | default and limits |

### Not verified

- `d3d9_dlaa_activity_test` looks at the bias only. That the pipelines follow is one more line in the same function, and tested in the backend.
- No replay, no picture and no time was taken with either change.

## Stage 3b: the join

Written 2026-12-27. With `d3d9.dlaa = True` and a DLL, the game now shows the picture of DLAA. This section is about the start, the fallbacks and the way through the frame. The motion vectors, the
bias of textures with the list of pipelines, and the tools have authors and parts of their own.

### Files

| File | What |
| --- | --- |
| `<d3d9/dlaa_renderer.hxx>`, `dlaa_renderer.cxx` | `DlaaRenderer`, on the CS thread: vectors, NGX, the result back into the game's image. Owns `SwvkNgx` and both images |
| `<d3d9/dlaa_motion.hxx>`, `dlaa_motion.cxx` | The cameras of two frames from the tracker, for `makeMotionVectorInfo()` |
| `<d3d9/dlaa_pass.hxx>`, `dlaa_pass.cxx` | A compute shader that writes to the picture. The debug views of stage 1 use it as well |
| `shaders/dlaa_compose.comp` | Writes the colors of the result and keeps the alpha of the game, or shows the vectors |
| `<d3d9/dlaa_dump.hxx>`, `dlaa_dump.cxx` | Which frames go to files |
| `dlaa.cxx` | `startDlaa`, `decideDlaa`, `drawDlaa`, `stopDlaa` |

### Whether there is DLAA

`D3D9Dlaa::state`, on the thread of the game. `isActive()` is the question that everything else asks; the option alone means nothing any more.

| State | Images of the game | Jitter, vectors, NGX |
| --- | --- | --- |
| `kOff` | the samples that the game asks for | no |
| `kActive` | one sample | yes |
| `kStopped` | one sample, until the next `Reset` | no |

| What happens | When | Result |
| --- | --- | --- |
| Option off | | Nothing of NGX exists or is called |
| No SDK, DLL, NVIDIA driver or extension; NGX does not start | creation of the device | `m_dlaa` is null again, so the session is one without the option. Never tried again |
| No feature for the size: too small, no memory | creation, each `Reset` | `kOff`: multisampling. The next `Reset` tries again, without another start of NGX. The analysis goes on |
| A frame fails | in the game | `kStopped` from the end of the frame in which the game's thread sees it. The scene is what the game drew: **no anti-aliasing until the next `Reset`**, which decides again |

Each case has one line with the reason in the log, and one that says what follows from it.

- `startDlaa()` runs in the constructor of the device, before the known pipelines and before any image. The game waits for it, 1.9 s.
- `decideDlaa()` runs in `resetSwapChain()`, right before the back buffer. The feature is created there, about 30 ms, never while something is drawn. The same size keeps it.
- The feature and NGX end on the CS thread in the destructor of the device, after the GPU is idle. When the process just ends, nothing is called, as before.
- `ResetEx` of a D3D9Ex device keeps the images of the application, so a decision that changes there would leave both kinds. The game is not a D3D9Ex one.

### Through the frame

At the point, before the draw is recorded, `drawDlaa()` sends one command to the CS thread:

1. `computeMotionVectors()`: depth of the game to an `R16G16_SFLOAT` image;
2. `SwvkNgx::evaluate()`: color and `D24S8` depth of the game as they are, into an `R8G8B8A8_UNORM` image;
3. `dlaa_compose.comp`: its colors into the color image of the game.

**Everything after the point reads the game's own image, so no pass needs to know.** A swap of the images was not built: the alpha would have to be copied nevertheless.

- **Alpha.** The first pass of depth of field reads it, so it has to stay. What NGX writes there is ignored. It is the alpha that the game drew, with one sample and jitter.
- **Which image.** With the game's copies, the destination of the color copy after the depth copy. Without multisampling, there is no such copy: the game draws the scene to a texture that the next pass reads,
  and that is the image. Both ways are in the test and in captures. A search for a copy of color alone (`findDlaaColor`) was removed on 2026-12-28, since the game never makes one.
- **Sky.** `SwvkMotionCameras` always has two cameras. If one of the two frames has no sky camera, both get one made of the world camera, without its position.

### Options and files

| | |
| --- | --- |
| `d3d9.dlaaEvaluate = False` | Active, but without NGX, which is **not even started**: no DLL, SDK or updater is needed. The scene has one sample and jitter. With `d3d9.dlaaJitterPhases = 0` it is the plain picture without anti-aliasing |
| `d3d9.dlaaDebug = motion` | The vectors: gray is none, more red is to the right, more green is down, full at 32 pixels, square root. Only while DLAA is active |
| `SWVK_DLAA_DUMP=<folder>` | Writes images at the point |
| `SWVK_DLAA_DUMP_FRAMES=12,800-815` | Which frames, numbered as in `SWVK_DLAA_LOG`. Only those that are ready |

Files are `f000812_color.img` (before DLAA), `_depth`, `_motion` and `_output` (after it), in the format of `SwvkContext::dumpImage()`. `frames.txt` gets a line for each: number, jitter x and y, reset, and the matrices world, world before, sky, sky before, row by row.
Without DLAA, for the 4x of the game, there are only color and depth; the variable alone turns the analysis on.

### Tests

| Test | With what | What |
| --- | --- | --- |
| `d3d9_dlaa_active_test` | fake driver, stand-in for NGX | the decision, samples of back buffer, depth and other targets, every fallback up to the feature, `Reset` with the same, another and a too small size, order of the calls at the end; no call at all with the option off |
| `d3d9_dlaa_motion_test` | no driver | the cameras for the vectors, with and without a sky; frame lists and `frames.txt` |
| `real_d3d9_dlaa_join_test` | real driver, all descriptor models, validation | see below |
| `real_d3d9_dll_exit_test` | real driver | with `SWVK_TEST_NGX=1` also with DLAA: unloaded twice, released, and left with a device that still exists |

`real_d3d9_dlaa_join_test` draws a small scene up to the point and one pass after it:

- without NGX the scene is the same in every pixel;
- the view of the vectors shows what `referenceMotion()` says, for the world, the sky and where nothing was drawn, with jitter, standing still and moving;
- a stand-in that fills its output with a color: this color is everywhere afterwards, with the alpha of the game, and the next pass reads it. With and without the copies of the game. Then a frame that fails, and a `Reset` after it;
- the files;
- with `SWVK_TEST_NGX=1`: 32 frames with NVIDIA's runtime, no message of the validation layer.

The tests of stages 0 to 2 use `d3d9.dlaaEvaluate = False`, since the option alone does nothing without NGX.

**One replay**, `swtor.AA.High.trace` with DLAA in all 1,345 frames, as a smoke test: no failed call, no error or warning in our log, NGX started in 1.8 s and never failed. Frame 900 was looked at next to Microsoft's 4x: the same scene, smoother edges, the interface
in its place. That is no evidence of quality; the comparison is a part of its own.

Starts of NGX for this part: 6.

### Not verified

- Quality, cost and memory in replays, and any other capture than `AA.High`.
- A real failure of NGX in the middle of a session. The stand-in plays it.
- After such a failure, the bias of the textures for DLAA stays until the next `Reset`.
- Validation in a replay with DLAA, and the game itself.

## Stage 3b: evidence tools

Written 2026-12-27. `tools/swtor/dlaa_evidence.py` replays a capture once per variant and writes one report with numbers and crops, to decide whether DLAA beats the game's 4x. Plain Python, no package.
**No DLAA picture has gone through it yet**: it was written next to the code that makes them. What was tested is below.

```sh
# Git Bash, repository root. "--lock" lets each replay wait for the lock and leaves it free during the evaluation
export SWVK_APITRACE_BIN=<apitrace's bin folder>
python -I tools/swtor/dlaa_evidence.py run --trace apitrace/swtor.AA.High.trace --dll <d3d9.dll> --work build-evidence/high --lock D
python -I tools/swtor/dlaa_evidence.py run ... --estimate          # only the time
python -I tools/swtor/dlaa_evidence_test.py                        # the tests, a minute
```

An interrupted run goes on where it stopped. Do not change the script while it runs: its processes load it again. The report is `<work>/report.md`, the crops are next to it. `read`, `warp`, `edges`, `reference`, `shimmer`, `cost` and `pick` do one part each on files that are there.

| Variant | Options | |
| --- | --- | --- |
| `none` | evaluate off, 0 positions, bias 0 | one sample for each pixel |
| `jitter` | evaluate off, 64 positions, bias 0 | its average is the reference |
| `msaa` | `d3d9.dlaa = False` | what the game has |
| `dlaa` | as it ships | the verdict is about this one |
| `dlaa0` | `d3d9.dlaaLodBias = 0.0` | the reference has no bias, so sharper textures count as an error of `dlaa`, not of this one |

### What the numbers mean

- **Reference:** 64 positions, not the 16 of DLAA, which would favor it. The frames are averaged as they are: pixel p of a frame shows the scene at p - jitter, so their mean is the coverage of the pixel. Moving them back would need interpolation, which blurs.
- **Two references.** 4x averages linear light, an average of the 8-bit values is something else. At strong edges the two are further apart than 4 and 64 samples are: in the test scene, 16 perfect samples have an error of 4.6 against one and 14.0
  against the other, 4x has 8.2 and 15.0. With one reference the way of averaging would win. So the report shows both, and the verdict takes the smaller error of each variant.
- **What is compared:** pixels that do not change without jitter (by more than 2 levels) and react to jitter, or are next to one that does. That leaves out characters, effects, the interface and flat areas.
- **Edges of geometry** come from the depth: on a flat surface it is linear on the screen, so a bend is a silhouette or a crease. 4x only works there.
- **Hard steps** are the statistic of stage 2, written again from its description: the script was not kept, so compare numbers within one report only. A blur lowers them as well; the error against the reference does not fall for that.
- **Warp:** the frame before, moved with the vectors, against the frame. "Disoccluded" is what had something nearer (5 %) at its old place. "Moving objects" are errors above 24 inside of surfaces that this does not explain. It misses objects
  that move by less than about 3 pixels or have the color of what is behind them.
- **"GPU after CS"** is not the time of the GPU, only what is left when the CS thread is done. `SWVK_FRAME_LOG` has no time of the GPU. The real one comes from the layer of stage 0 (`build-dlaa0-rel/gputime`, not in the repository), if it is there.

**Proposed limits for "clearly beats 4x on still scenes"**, all of them, for `dlaa`:

| | Limit | Why |
| --- | --- | --- |
| Error at edges of geometry | at most 0.80 of 4x | 16 perfect samples reach 0.56 in the test scene, one sample has 3.2 |
| Error of the whole scene | at most 0.90 of 4x | textures must not pay for the edges |
| Hard steps, x and y | at most 1 point more than 4x | |
| Change from frame to frame, RMS | at most 1 level more than 4x | a choice, not a measurement |

These are proposals. "Does not beat" is an error at edges that is not smaller than that of 4x; everything in between is "not clear", and then the crops decide.

### Found while testing with replays without DLAA

- **A still camera is not a still picture.** Share of the pixels that stay within 2 levels in four frames of a stretch of 64, camera still in all of them:

| | Loading screen | World | A jump within the stretch |
| --- | --- | --- | --- |
| `swtor.AA.High` | to about frame 845 | 54 to 81 %, frames 865 to 1281 | 0.1 to 0.2 % |
| Fight | not seen | 69 %, frames 805 to 868; 83 to 84 %, 6580 to 6712; 86 to 90 %, 6718 to 6885 | 0.1 % |
| Fleet | to 954, 99.9 % | 93 to 96 % from one sample to the next, about 10 frames later, 3588 to 3660 | 0.2 to 0.4 % |

- The jumps are probably windows of the interface, and at the end of each capture something darkens the picture. A loading screen stands still best of all. So `run` first looks at up to 20 stretches with and without jitter, and takes the one where most pixels stand still
  **and** react to jitter. An earlier version took the most edges, and chose the loading screen in Fleet.
- `swtor.AA.High` has no pan. Fleet has one from 2344 on, the fight from 1706 on.

### Tests

`dlaa_evidence_test.py`: files and their faults; a pan with right vectors (no error) and reversed ones (median 42 levels); jitter of both frames; a moving square and what it uncovers; hard steps of 1x > 4x > 64x; the average converges; equal frames have no
shimmer; costs; choice of frames; reports for made-up runs, where 16 samples win, and one sample and a blur of four pixels lose; and `run` with a stand-in for the replays.
`cost` gives the numbers of stage 0 from its files (0.22 ms, 1,402 and 1,285 MiB). The order of the matrices in `frames.txt` was corrected after reading `dlaa_dump.cxx`: world, previous world, sky, previous sky.

### Not verified

- Everything that needs `d3d9.dlaa = True`: the replays of four of the five variants, real dumps, the choice of the still frames by jitter, and the time of the run with them.
- The limit of 5 % for "disoccluded" and that of 2 % for the bend of the depth, on real depth.

## Stage 3b: no bias for explicit levels

Written 2026-12-27. Glossy floors in the Fleet capture reflected much brighter and sharper with DLAA than in every other picture.

**Cause.** The pixel shader reads the environment map (cube, `DXT1`, 512x512, 10 levels, s5) with `texldl` and takes the level from the gloss of the surface, times 7. Vulkan adds the bias of the sampler to such a level as well, so
`d3d9.dlaaLodBias` took half a level of blur away. In all of Fleet, these are what the game reads with `texldl` and what has more than one level:

| Texture | Reads by draws | Level |
| --- | --- | --- |
| Environment maps, s5 and s12, cube | 464,471 | from the gloss |
| **Palette maps of characters, s13, 2D `DXT5`** | 64,903 | always 1. With the bias it was 0.5, a mix of levels 0 and 1 |

The palette maps are why the rule is not "no cube maps". They were not in the numbers of the report, which leaves out what is animated.

**Rule.** A slot that the shader reads with `texldl` at least once gets no bias for DLAA. The bias of the game and the one for anisotropy stay: Direct3D 9 adds its own to explicit levels, and the other one was measured with them.

- `D3D9ShaderAnalysis::getExplicitLodMask()` finds the slots in the bytecode, `D3D9ShaderMasks::explicitLodMask` has them for each shader. No key of a shader or pipeline changes, so nothing is compiled again.
- `trackExplicitLod()` marks a sampler if the shaders of a draw differ in this from the last ones that read the slot. In Fleet that is about 8 times in a frame of about 2,000 draws. Nothing is done while the bias is 0.
- In the game's shaders, 4 of 12,983 pairs of shader and sampler have both `texld` and `texldl` (gloss maps). They get no bias. `texldd` gets it, `texldb` does not occur.

**Numbers.** Fleet, frames 3642 to 3657, RMS in 1/255 against 64 positions. Only `dlaa` was replayed again, the others have no bias and are the pictures of the first report:

| | Whole scene | Edges of geometry | Inside of surfaces |
| --- | --- | --- | --- |
| 4x | 3.25 | 8.22 | 2.00 |
| DLAA, before | 5.46 | 5.24 | 5.48 |
| **DLAA, now** | **2.18** | **5.16** | **1.49** |
| DLAA without bias | 1.52 | 4.02 | 0.85 |

The verdict of `dlaa_evidence.py` goes from "not clear" to "DLAA clearly beats 4x". The reflection at 1280,720 to 1600,1120 differs from DLAA without bias by 0.06 levels (RMS of the brightness, frame 3657), before by 13.9.
Ordinary textures keep the bias: what is left between 1.49 and 0.85 is their sharpness, which the reference does not have.

**Tests.** `d3d9_shader_analysis_test` (the slots), `d3d9_device_draw_test` (only the shader changes; with, without and again with DLAA), `real_d3d9_anisotropy_test` (which level the driver really reads, both instructions, with and without a bias of the game).

**Not verified.** Fight and `AA.High` were not replayed again. Whether the palette maps looked wrong before was not looked at in a picture.

## Stage 3b: evidence and memory

Dated 2026-12-27. Evidence runs with `tools/swtor/dlaa_evidence.py` on three captures, default preset, 3440x1440.

**Verdicts on the still camera** (edge error and whole-scene error relative to 4x; limits 0.80 and 0.90):

| Capture | Bias -0.5 | Bias 0 |
| --- | --- | --- |
| AA.High | 0.71 / 0.68 | 0.33 / 0.40 |
| Korriban.Fight | 0.65 / 0.60 | 0.24 / 0.33 |
| Fleet, before the explicit-level rule | 0.76 / 1.88 (fails) | 0.58 / 0.53 |
| Fleet, after it | whole scene 2.18 against 3.25 of 4x | unchanged |

The reference has no bias, so it counts the extra sharpness of the bias as error. Whether -0.5 is the right default is to be judged by eye.

**Moving camera.** Edge pixels that change by more than 24 levels after moving the frame before with the vectors: fight 6.8 % against 12.4 % of 4x, fleet 16.6 % against 18.5 %. What camera-only vectors get wrong inside surfaces is about 0.3 to 0.5 % of the world in both. Stage 4 is therefore not started before the owner has played with DLAA.

**Cost** (streaming was active; only differences count). GPU +0.87 ms (fight), +0.78 ms (fleet). Frame and game thread +0.2 ms and -0.1 ms: the +1 ms of the AA.High run did not recur and is taken as noise of the replay.

**Memory, accounted for** (AA.High, read-only investigation, scratch in `build-mem/`). Video +332 MiB in all three captures; the +395 of the fleet medians is a 64 MiB allocator step between the two medians.

| Item | MiB video |
| --- | --- |
| Color and depth from 4x to 1x | -114 |
| Motion vectors and DLAA output | +40 |
| Device created with the NVX extensions | +16 |
| NGX's own allocations | +190 |
| Driver memory at NGX start | about +8 |
| Driver memory at the first evaluation, three steps | about +192 |

- The 189 MiB of stage 2 came from `measureLarge()` in `tests/real/ngx_real_test.cxx`, whose "before" value is taken after NGX has already run in that process, so the driver's one-off 192 MiB was already in it.
- Private bytes +555 to +620 MiB: about 341 mirror video and shared memory, about 145 heap of NVIDIA's runtime and the extensions, about 95 writable pages of NVIDIA's DLLs. 15 to 35 MiB are not attributed. A block of 190 to 255 MiB comes and goes between runs with DLAA on or off: compare private bytes over several runs only.
- Ruled out: 4x images left over, dump images, pipelines held twice (466 pipelines with DLAA, all 1x, against 576 without).
- Possible cut, not done, the owner's call: the third driver step (64 MiB video, about the same private) does not happen if at least 20 ms pass before the eleventh kernel launch of the first evaluation. It would need our own `vkCmdCuLaunchKernelNVX` handed to NGX and a dummy evaluation at device creation; it relies on undocumented behaviour of driver 621.47.
- Without effect: `RGBA16F` output, only `nvngx_dlss.dll` in the folder, skipping `GetCapabilityParameters`, preset J against default. Preset L costs about 443 MiB more video.

## The DLL turns DLAA on

Since 2027-01-01, owner's decision: **whoever copies `nvngx_dlss.dll` next to the game's executable wants DLAA, so no entry in `swvk.conf` is needed.** To switch it off, delete the file or set `d3d9.dlaa = False`.

| `d3d9.dlaa` | `nvngx_dlss.dll` is there | It is not |
| --- | --- | --- |
| no entry, or `Auto` (default, was `False` before) | on | off: one informational line in the log, no warning |
| `False` | off, nobody looks for the file | off |
| `True` | on | off, with the warning that the file is missing, as before |

- **The check** is the one from stage 3, `SwvkInstance::initNgxLibrary()`: is there a file `nvngx_dlss.dll` in the folder of `swvk.ngxPath`, if that is set, or else in the folder of the executable of the process. Once for each Vulkan instance, before the instance is created. Only if there is one, its version is read, without running it.
- **Without the file, NVIDIA's runtime is never called** and its updater never starts: `D3D9Dlaa::isWanted()` is false, and there is no `D3D9Dlaa` at all. The Vulkan instance and the device are created as if there was no DLAA.
- With the file but no NVIDIA GPU, a driver that is too old or a runtime that refuses: one warning with the reason, and the game's own anti-aliasing, as before.
- The setting of the game still decides the rest, see the next section. Off is off.
- `d3d9.dlaaDebug` and `SWVK_DLAA_DUMP` without `d3d9.dlaa` used to show the analysis without DLAA. If the file is there, they now need `d3d9.dlaa = False` for that.
- **Tests and replays must not find a DLL by accident.** They would if one was next to the program of a test or next to `d3dretrace.exe`. The one of the SDK is in neither folder. `d3d9_dlaa_active_test` and `core_ngx_test` fail if there is one next to them, and `replay_trace.py` refuses a folder that has one.
  The variant `msaa` of `dlaa_evidence.py` sets `d3d9.dlaa = False`.

Older sections of this file say "`d3d9.dlaa = True`" and "default `False`". They are from before.

## The game's menu selects the model

Dated 2026-12-28. With DLAA on, the anti-aliasing option of the game chooses the model, also while the game runs. **This replaces "the game has to run at High" of stage 0.**

### The mapping

| Menu | What the game asks for | DLAA | Seen in |
| --- | --- | --- | --- |
| Off | no multisampling, no FXAA | **off** | `swtor.1.trace`, frames 5920 to 6875 |
| Medium | **no multisampling**, FXAA | preset K | `swtor.AA.Medium.trace` from frame 1594 on; `swtor.1.trace`, 5488 to 5919 |
| High | 4x | **preset M** (L until 2027-01-01) | `swtor.AA.High.trace` |
| Very High | 4x and FXAA | preset M | `swtor.AA.Very.High.trace` |
| not in the menu | 2x, with or without FXAA | preset K | no capture. The game only asks whether the driver has 2x |

**Changed 2027-01-01, owner's decision: High and Very High both use M.** No level chooses L any more; `swvk.dlaaPreset = L` still does. What this means for a change between the two levels is under "Changing the setting".

- **Medium does not ask for 2x.** Its capture has one `CreateDevice` with 4 samples (the session began at Very High) and one `Reset`, with `MultiSampleType` 0. No surface has 2 samples. So "no multisampling" alone does not mean Off,
  and FXAA has to tell the two apart.
- `selectDlaaPreset()` in `<d3d9/dlaa_preset.hxx>` is the whole mapping, with one constant for Medium and one for High and Very High at the top of `dlaa_preset.cxx`.
- `swvk.dlaaPreset = J`, `K`, `L` or `M` is used at every level but Off. `default` is the mapping. N and O are declared in the SDK as reserved and are not accepted.

### FXAA

**The rule: a pixel shader has FXAA if its constant table has `fxaaQualityEdgeThresholdMin`.** 8 of the shaders of the game do, and no other. FXAA is not a pass of its own: these are second versions of the last pass over the picture (`ColorLUTRemap`, `BloomComposite`), with
FXAA in front of the color grading. They are drawn once in every frame from frame 1 on, loading screens included (5,833 of 5,834 frames at Very High, 4,539 of 4,540 at Medium, 0 at High).

- **Removed** means: for this draw, the constant is 1000 in place of 0.0833. FXAA leaves a pixel alone if the contrast around it is below that, and no contrast is above 1. The shader then returns the pixel in the middle, before the color grading,
  and skips the search. The application still reads its own value. Nothing is compiled anew, and the draw stays, because it does the color grading and the bloom as well.
- Only in frames whose scene is the picture of DLAA (`D3D9Dlaa::hasPicture`). Loading screens, frames without a camera, and everything after a failure keep the FXAA of the game.
- DLAA runs before this pass, and the interface is drawn after it.
- The other way, the shader without FXAA, was not taken: its constants are in other registers.

### Changing the setting

- **The game calls `Reset` for every change of an option**, and has released everything before. All of the 14 in `swtor.1.trace` and the one of Medium are like that.
- `decideDlaa()` knows the samples then, but not FXAA, which shows in the first frame after it. `DlaaSettingTracker` assumes that it is as before, since most resets are for something else.
- If the first frame says otherwise and that needs another model, `changeDlaaSetting()` changes it at the end of that frame: it waits for the GPU, releases the feature, creates the other one (about 30 ms) and drops the history. That frame is a loading screen.
  At most two changes for each reset, whatever the game draws.
- From Off to Medium, DLAA starts one frame late.
- **Between High and Very High nothing is created anew** (since 2027-01-01). `D3D9Dlaa::wanted` is the model that the setting asks for. If FXAA appears or disappears and it stays the same, `changeDlaaSetting()` only writes the new setting to the log:
  no wait for the CS thread or the GPU, no new feature, and the history stays. That goes for every setting with 2 samples or more, so only Off and Medium can still change the model after the first frame. If K is used because M does not work, M is not tried again for FXAA either, only at the next `Reset`.
  The `Reset` that the game itself makes for the change still drops the history, as any `Reset` does, because the surfaces are new. Until 2027-01-01 there was a second restart a frame later, for the change from L to M, also at the start of a session at Very High.
- **Off** releases the feature and its memory, and keeps the runtime. There is no analysis of draws, no jitter, no bias, and the known pipelines have the samples of the list again. Only the last pass is looked at, for FXAA.
- `applyDlaaActivity()` follows each change. With no multisampling, images have one sample either way, so DLAA can come and go without a reset.
- A model that cannot be created: K in its place, with a warning. If that fails too: the game's own anti-aliasing after a reset, or none until the next one if it happens in between.
- One line in the log for each change, now from the frontend: `DLAA: On, 3440x1440, preset M (game setting: 4x + FXAA)`, `DLAA: Off (game setting: no anti-aliasing)`.

`findDlaaColor()` is gone. It looked for a copy of the scene without multisampling, which the game never makes: it draws to a texture and reads that.

### Checked with replays

3440x1440, Release build, `d3d9.dlaa = True`. No failed call and no error or warning in the log in any of them. These are from 2026-12-28, when High was L. They were not repeated with M for both.

| Capture | Frames | Log |
| --- | --- | --- |
| `swtor.AA.High.trace` | all 1,345 | preset L |
| `swtor.AA.Very.High.trace` | all 5,834 | preset L, then M from the end of the first frame with FXAA on. No other change |
| `swtor.AA.Medium.trace` | all 4,540 | L, M, and K at the `Reset` |
| `swtor.1.trace`, 14 resets | all 12,796 | L; L at 2560x1080; L at 3440x1440; Off, and K a frame later (Medium); Off; L, and M a frame later (Very High). Nothing for the resets that change something else |

- **Medium:** 2,162 frames ready for DLAA after the `Reset`, none without a point. Steps within one pixel at strong edges of the scene go from 14.7 % to 1.7 % (frame 1700). Before it (4x and FXAA), 1,047 ready.
- **Off is the option off:** frames 6000, 6250 and 6700 of `swtor.1.trace` are equal in every pixel to a replay with `d3d9.dlaa = False`.
- **FXAA is gone** (Very High, 4085 to 4092, camera still): two runs are equal in every pixel. Against a build that leaves FXAA in, 6 to 7 % of the values differ, and there are 3 to 7 % (frame 4085) and 11 to 16 % (4088, 4092) more strong edges.
  That it is all of it is shown by `real_d3d9_dlaa_fxaa_test`: with the shaders of the game, the pass with FXAA equals the one without in every pixel.

### Time and memory of the models

3440x1440, RTX 4080, driver 621.47, DLSS 310.9.16. From `real_ngx_test` with `SWVK_TEST_NGX=1`, all in one run:

| | Evaluate, GPU, median (range), ms | Create, with the GPU | Memory of the feature | Since before the start of NGX |
| --- | --- | --- | --- | --- |
| K (J and the default are the same) | **1.01** (1.00 to 1.46) | 28 ms | 189 MiB | 397 MiB |
| L | **3.94** (3.56 to 5.49) | 23 ms | 637 MiB | 845 MiB |
| M | **2.96** (2.78 to 4.21) | 28 ms | 657 MiB | 865 MiB |

- **The measurement of the memory is corrected.** The device that is measured now comes first, and `measureLarge()` also gets the memory from before the start of NGX, with the images. The last column is that difference. It has the 208 MiB
  that the driver keeps once, which the column before leaves out as the old numbers did.
- In the game, from replays of `swtor.AA.High.trace` with a fixed model, frames 870 to 1139 for the time (time stamps of the `gputime` layer) and to 1280 for the memory. The means are of the runs without another program on the GPU:

| | GPU time per frame, mean, ms | Against 4x | Video memory, MiB | Against 4x |
| --- | --- | --- | --- | --- |
| 4x, option off | 2.01 | | 1,338 | |
| K | 2.86 | +0.85 | 1,669 | +331 |
| L | 5.83, 5.78 | +3.8 | 2,048 | +710 |
| M | 5.10, 5.09 | +3.1 | 2,065 | +727 |

  The screen was streamed the whole time, and the game itself ran during the first runs, which are left out: only differences count.
- **L and M still give the synchronization message**, one `SYNC-HAZARD-WRITE-AFTER-WRITE` for `vkCmdClearColorImage` on NGX's own `nv.ngx.dlss.resource`. Seen in one run with synchronization validation turned on from outside for all devices
  (`VK_KHRONOS_VALIDATION_VALIDATE_SYNC=1`). The settings of the test are as before, without it for that device, and there it has no message. J and K give none.

### Tests

| Test | What |
| --- | --- |
| `d3d9_dlaa_preset_test` | the mapping, names for the log, how the setting is found out |
| `d3d9_dlaa_active_test` | all levels one after the other through `Reset` with a stand-in for NGX: which features are created and released, state, images, bias, and that feature and history stay between High and Very High; a model that fails; failure in the middle |
| `d3d9_shader_analysis_test` | FXAA by the name of its constant |
| `real_d3d9_dlaa_fxaa_test` | on the driver: the constant, other shaders with the same registers, and the shaders of the game if they are there |
| `real_d3d9_dlaa_join_test` | now with the scene in a texture, as at Medium and Off |

### Not verified

- The game itself. Only replays, and no picture was judged by eye for quality at L and M.
- A capture with 2x, and changes between levels other than High to Medium to Off to Very High, and Very High to Medium.
- 4 of the 8 shaders with FXAA (those with "lens") are in no capture. All eight have the same condition with the same constant.
- A real failure of L or M.

## The lost device of preset M

Dated 2026-12-28. One replay with preset M lost the Vulkan device, the next was clean. **It is neither M nor NGX.** It happens with DLAA off as well, and version 1.0 has the same code, so it should have it too.
The cause is a clear that NVIDIA's driver (621.47) does not finish. **Worked around.**

### What happens

- `vkCmdClearColorImage` on an image **without attachment usage**: the GPU reports that it is done, the image and its memory go away, and milliseconds later something still writes there.
  If the memory is gone, the write fails (`VK_ERROR_DEVICE_LOST`, event 153 of `nvlddmkm`, no graphics exception). We clear each new texture that is not compressed, once.
- In `swtor.AA.High.trace` it was the same place in all losses: frame 659 to 661, on the loading screen, about 60 frames after the last evaluation. The game creates 38 `A8R8G8B8` textures with mips there and releases them a frame later.
- Two losses of the days before were the same, in logs that nobody had looked at: preset K (`preset-cost/out/cost_K_1`, frame 661) and the default (`build-mem`, `b_only_0`, frame 661).

### Evidence

Replays of the first 700 frames, 4 to 8 at a time, before the fix. All presets and settings of the search are in these numbers:

| | Lost |
| --- | --- |
| DLAA off | 1 of 768 |
| DLAA on, NGX not started (`d3d9.dlaaEvaluate = False`) | 3 of 489 |
| Preset M | 7 of 643 |
| Preset K, L | 0 of 68, 0 of 6 |

About 1 in 100 with DLAA. It is rarer without, which may be chance or the other layout of the memory. More load on the processor seems to make it more frequent. The dump, defragmentation and the descriptor model make no difference: lost with heaps and with descriptor buffers.

Then a program without Direct3D and NGX, only `SwvkContext`: new images, clears, release. Ten at a time with 14 busy threads, 2,000 cycles each, memory released 2 ms late, which makes it frequent:

| | Lost |
| --- | --- |
| as it was | 10 of 10, three times; without the 2 ms, 4,500 cycles: 11 of 20 |
| no clear of these images | 0 of 10 |
| **zeros copied in place of the clear** | **0 of 20** |
| the same images with `COLOR_ATTACHMENT` usage, cleared | 0 of 20 |
| one clear for each level, one level only (without the 2 ms, 4,500 cycles) | 4 of 10, 7 of 10 |
| a lock around creation, binding, destruction, recording and submission | 10 of 10 |
| a full barrier at the end of the command buffers | 10 of 10 |
| `vkQueueWaitIdle` before the release (without the 2 ms) | 5 of 10 |
| images released three cycles later (without the 2 ms) | 0 of 10 |

In the journal of one loss, the image was cleared at 0 ms, destroyed at 28 ms and its chunk freed at 32 ms; the device was lost by 34 ms. No command of ours used it in between. So by all we can see it is the driver and not our synchronization. **How the driver clears, and why it writes late, is not known.**

### What changed

- `SwvkContext::initImage()`: color images without attachment usage get copies of zeros on the transfer queue, as compressed ones do, on NVIDIA's driver (`SwvkDevicePerfHints::clearImageBug`). It is the only place that uses `vkCmdClearColorImage`.
  With the real code, the program loses 0 of 40 (2,000 to 6,000 cycles), and 3 of 10 with the hint off. The time of loading was not measured.
- **A lost device says why.** With NGX, the device has `VK_KHR_device_fault`, and the log gets the address of the fault and what of ours is there (`SwvkMemoryAllocator::describeAddress()`). Without DLAA the device is created as before; `SWVK_DEBUG=hang` does the same and more there.
  To look at a loss later: the log, and the system log of Windows for `nvlddmkm`.

Tests: `core_context_storage_test` (which images are cleared), `core_hang_test`, `core_ngx_test` (what the device asks for), `core_memory_test`; `real_context_storage_test` reads the zeros back on the driver.

### What a player sees when the device is lost

From the code and the lost replays, not tried in the game: **the picture freezes, the game goes on.** No crash and no wait. `Present` still returns `D3D_OK` and `TestCooperativeLevel` too, so the game does not know, and
a `Reset` does not help, since the Vulkan device stays the same. The game has to be restarted. All lost replays ran to their end with exit code 0.
The log gets one line for each upload from then on ("Failed to query semaphore value"). Not built: a new Vulkan device, or `D3DERR_DEVICELOST` for the game.

### For whoever repeats this

**Every start of NGX leaves 15 `nvngx_update.exe`, which end one after the other, about 80 a minute.** Hundreds of replays in a row left 5,900 of them, with 47 GB of memory. They ended by themselves after two hours. At most five starts a minute, or `d3d9.dlaaEvaluate = False`, which starts none.

### Not verified

- The game itself, other GPUs and other drivers. Whether 1.0 ever lost the device of a player this way.
- That the replay is cured is concluded from the program above. The replay alone would need about 500 runs to show it.
- In the replays, the chunk of memory was still there when the write failed, and in one of them the image as well. The program shows memory that is gone. So what makes the write fail in the replay is not fully explained.
- The unexplained message of NGX with L and M is something else and still there.

## Stage 4: object motion

**Always on with DLAA since 2027-01-01, owner's decision: the option `d3d9.dlaaObjectMotion` is gone.** It was on by default from 2026-12-29 on. A configuration that still has it is not an error, the line does nothing. In short: the vectors of moving objects are right now, still pictures do not change, moving objects are steadier with every model. **Model K gets closer to M but does not reach it**, see "K against M".

Dated 2026-12-29. Objects that move on their own get motion vectors of their own, so that DLSS does not smear them. The reason: the owner saw the cloak of the character smear in the game, with model K.
The vectors of stage 3b stay for everything else, and all conventions are the same.

### The cloak: bones, not the processor

`.clo` files among the assets are for a simulation of cloth, so the question was whether the processor writes the vertices. **It does not, in any capture that was looked at.**

| Draws to the back buffer, sampled frames | First capture, 636 | Fight, 310 | Fleet, 150 |
| --- | --- | --- | --- |
| Skinned, static vertex buffer | 24,038 | 20,350 | 26,721 |
| Skinned, dynamic vertex buffer | **0** | **0** | **0** |
| Rigid and opaque, dynamic vertex buffer | **0** | **0** | **0** |
| Blended, dynamic vertex buffer | 1,617 | 590 | 388, all of them `Particle` |

- Whatever the simulation does arrives in `BoneMatrixRotations` and `BoneMatrixTranslations`. So the bones of the frame before are enough.
- **Not known:** whether one of these captures shows a cloak like the owner's. If something were simulated into a dynamic buffer after all, `observeDlaaObject()` leaves it out, and it keeps the vectors of the camera. The way to cover it
  would be a copy of the vertices of the frame before and a second position in the vertex shader.

### How it works

**One vertex shader of our own for all objects, no variants of the game's shaders.** The study planned variants. The position is calculated in the same way everywhere:

- All 48 shaders with quaternions have the same layout: 100 rotations, 100 translations right after them, position at offset 0 with three floats, weights and bone numbers as `D3DCOLOR`. The instructions for the position come in 6 forms of the same formula.
- Rigid objects are `wvp` times the position.
- So there are **two pipelines** (rigid, skinned), created with the feature in `configure()` (`prepareObjectMotion()`) and not in a frame. No new shader of the game can cause a compilation, and the lists of known pipelines are not concerned. Offset, stride, culling and bones are dynamic.

| Step | Where |
| --- | --- |
| After each opaque draw of the base pass with the world camera (`isDlaaObject`): compare with the frame before | `D3D9DeviceEx::observeDlaaObject()`, `DlaaObjectTracker` |
| Skinned: copy the 200 rows of the bones to memory of the GPU. It is read in this frame and, as "before", in the next | `DlaaObjectRows`, two buffers of 1 MiB that take turns |
| If it may have moved: note buffers and range | `makeDlaaMotionDraw()`, `D3D9DlaaCandidate` |
| At the point: find each of them in the frame before | `takeDlaaMovingObjects()`, `DlaaObjectTracker::resolve()` |
| Then `computeMotionVectors()`, then the noted objects over it, then NGX | `SwvkContext::drawObjectMotion()`, `object_motion.vert`, `object_motion.frag` |

**Which pixels: those whose depth is that of the object**, within 8 steps of the 24 bits plus 5 % of the change to the next pixel (measured, see "The tolerance"). The shader reads the depth and there is no depth test. That replaces the pixel shader of the game: what `texkill` has cut out,
what something else covers, and what the shader of the game puts somewhere else has another depth and keeps the vector of the camera. An error in our formula can therefore only leave out a vector.

The vertex shader passes on `previous clip - current clip`, which is exactly 0 without movement, as in stage 3b. The pixel shader has `pos` from its own coordinates, without the jitter:

```text
vector = (half size * (delta.x, -delta.y) - pos * delta.w) / (w + delta.w)
```

### Matching

- Key: number of the vertex shader, vertex and index buffer, offset, base vertex, first index, count. No textures, since the game replaces them while it runs.
- Several with the same key: one with the same `world` matrix stands still. All others wait until the point, when everything that stands still has its partner. Then each gets the closest one that is left, at most 0.5 units away.
  **Both rules come from a fault in a replay:** a piece of a wall that came into view (fight, frame 1750) was taken for a copy of it that stands elsewhere, and got a vector of 1,705 pixels.
- A rigid object with the same matrix is not drawn again: the camera's vectors are right for it. **A skinned one always is**: comparing the bones would cost more than it saves, 97 % (fight) to 100 % (fleet) have moved.
- New objects, and everything after a frame that was not ready, keep the vectors of the camera.
- The object after the last one that was found is tried first, so most draws need no search.

### What does not get motion of its own

| | Decision |
| --- | --- |
| Transparent objects, particles, light blades | They write no depth, so there is one vector for them and for what is behind them. It is that of what is behind them. Particles are new vertices in each frame. If they smear, try DLSS's mask for the current color |
| Instanced objects (vegetation) | Left out. 12 of 970 moving rigid draws in the sampled frames of the fight |
| Shaders with `BoneMatrixPalette` (2) | Left out, never drawn |
| Wind and grass (`WindMatrices`) | No shader with it is drawn in any capture. Not built, since nothing could test it. The previous `WindMatrices` would have to go into the rows, with a third pipeline |
| Sky objects | They move by 0.04 pixels |
| Scrolling textures, shadows, reflections | Have no vectors, as in any game |

### Options

| | |
| --- | --- |
| `d3d9.dlaaObjectMotion` | **Removed 2027-01-01.** `False` was stage 3b, with the vectors of the camera for everything. The comparisons "with" and "without" below were made with it |
| `d3d9.dlaaDebug = motion` | Shows the vectors with those of the objects |
| `SWVK_DLAA_LOG` | New column `objects`: how many were drawn again |

**The line "DLAA analysis: ..." is only logged with `d3d9.dlaaDebug`** (any value), every 4,096 frames and at the end. The lines "DLAA: On/Off ..." are as before.

### Evidence tool

- `dlaa_evidence.py objects <dumps with> <dumps without> --frames ...` compares both kinds of vectors on the pixels where they differ.
- `dlaa_evidence.py smear` compares pictures of DLAA with the input on moving objects. Read "K against M" before using it.
- `dlaa_evidence.py run --variants none,jitter,msaa,dlaa,dlaacam --objects ...` has a variant without object motion, `dlaacam`, for all other numbers as well.
- **Since 2027-01-01, one DLL can no longer make both sides.** `dlaacam` needs `--camera-dll`, a DLL from before that has the option, and a `--preset`, because the two DLLs choose different models at High. New dumps "without" for `objects` and for `smear --mask`
  need such a DLL too. Dumps that exist can still be compared, and everything else works with one DLL. What else changed between the two DLLs is a part of the difference then.

### What the captures say

Sampled: 10 of every 200 frames from 700 on, pairs of consecutive frames, opaque draws of the base pass with the world camera.

| | Fight | Fleet |
| --- | --- | --- |
| Opaque draws per frame, median / most | 496 / 1,251 | 352 / 826 |
| Skinned that moved, per frame, median / most | 15 / 27 | 36 / 143 |
| Rigid that moved, per frame, median / most | 3 / 47 | 26 / 85 |
| Skinned without a partner in the frame before | 6 of 4,711 | 39 of 6,014 |
| Triangles of the skinned draws, most | 95,317 | 738,302 |

All skinned draws have `world`. All draws are lists of triangles. Two skinned draws in a row hardly ever have the same bones (16 of 5,235; 0 of 6,667), so sharing rows would save nothing.
143 skinned draws need about 29,000 of the 65,536 rows. What does not fit is left out.

The scripts, their results (`stats_*.txt`) and the extracted numbers (`fight.bin`, `fleet.bin`) are in `build-evidence/s4/`, which is not tracked. **The traces need not be read again**; that takes 10 and 7 minutes.

### The tolerance

Pixels that get the motion of an object, seven frames, the same frame drawn with each tolerance:

| Tolerance in steps of the 24 bits | Fight 1750 | 2300 | 3050 | Fleet 1500 | 2650 | 3230 | 3450 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | 103,202 | 27,297 | 62,409 | 199,530 | 20,070 | 35,921 | 398,908 |
| 2 | 110,633 | 29,071 | 71,434 | 219,090 | 21,571 | 37,500 | 433,340 |
| **8 (used)** | **110,747** | **29,078** | **71,449** | **219,194** | **21,570** | **37,512** | **433,346** |
| 64 | 111,944 | 29,112 | 71,468 | 219,254 | 21,560 | 37,719 | 432,915 |
| 512 | 120,406 | 30,114 | 71,720 | 220,427 | 21,883 | 38,233 | 433,739 |
| any depth | 223,842 | 128,373 | 82,073 | 228,886 | 37,289 | 136,386 | 456,539 |

From 2 to 64 steps nearly nothing changes, so our position is that of the game to within 2 steps, and 8 is in the middle of the flat part. The part for the slope makes no difference between 0 and 4 times its value.

### Results: vectors

Pixels whose vector is another one with object motion. The color of the frame before is moved with both kinds and compared with the frame, in levels:

| | Pixels | Without: RMS, above 24 | **With** |
| --- | --- | --- | --- |
| Fight, 1747 to 1751 and 3047 to 3051 | 635,716 | 62.26, 31.2 % | **37.84, 16.6 %** |
| Fleet, 1497 to 1501, 3227 to 3231, 3447 to 3451 | 1,487,916 | 26.39, 10.9 % | **10.48, 2.9 %** |

It is smaller in all 25 frames. What is left in the fight are the stripes of the player's hologram effect, see below, and one sample for each pixel at edges.

### Results: still pictures

K, against 64 positions, as parts of the error of 4x (edges of geometry / whole scene). "DLAA clearly beats 4x" in all six:

| Capture | Without | With |
| --- | --- | --- |
| `AA.High` | 0.707 / 0.675 | 0.709 / 0.675 |
| Fight | 0.651 / 0.600 | 0.651 / 0.600 |
| Fleet | 0.749 / 0.750 | 0.749 / 0.750 |

### K against M

The owner saw a cloak smear with K, less with L and hardly with M. Same frames as above, moving objects only. "Change" is the picture of the frame before, moved with the right vectors, against the picture, RMS inside / at edges: what
flickers or crawls on the object. "Detail" are the differences between neighbors as a part of those in the input.

| | Fight: change | detail | Fleet: change | detail |
| --- | --- | --- | --- | --- |
| Input, one sample | 32.5 / 67.1 | 1 | 8.2 / 18.4 | 1 |
| K, without | 29.1 / 55.6 | 0.791 | 6.1 / 13.4 | 0.726 |
| **K, with** | **27.1 / 49.1** | **0.805** | **5.6 / 11.7** | **0.772** |
| M, without | 30.6 / 59.2 | 0.870 | 6.5 / 14.2 | 0.820 |
| M, with | 24.4 / 44.3 | 0.844 | 6.2 / 13.2 | 0.830 |

- **Steadiness: K with object motion is better than M without it.**
- **Sharpness: K stays behind M.** In Fleet it makes up half of the way (0.726 to 0.772 of 0.820). The closest thing to a cloak in the captures, a creature with scales that goes along with the camera (fight, 3047 to 3051, vectors 20 pixels off before): K 0.604 to
  0.685, M 0.742 and 0.793. The scales are there again with K, but softer than with M.
- **Light that moves over a body lags with K.** On two running characters in Fleet with colored lights, the means of 5x5 pixels are 3.4 to 3.9 levels from the input with object motion and 1.5 to 2.1 without; M has 1.3 to 1.8 either way. The vectors are right there
  (moving the frame before with them leaves 6 and 10 levels in place of 53 and 23). With wrong vectors DLSS drops the history and shows nearly the input: close to it, but with stairs at the edges.
  So "smear" of `dlaa_evidence.py smear` alone is no measure of quality.
- **A loss: patterns that do not move with the body are averaged away.** The player of the fight has a hologram effect with stripes that scroll. M wipes out a part of them with object motion (frame 1750), and not without. K keeps them. No vector can describe them;
  DLSS's mask for the current color could, for shaders like `Holo`. Not built.
- **Not tested: the cloak itself.** No capture has the owner's character with a cloak that jumps. That is for the owner to look at, with K.

Crops, not tracked: `build-evidence/s4/crops_fight`, `crops_fleet` (vectors: without, with, real; picture: K without, K with, input), and in `build-evidence/s4/` `c1750.png`, `c3050.png`, `m3048.png`, `f1500.png`, `f3230.png`, `f3450p.png`, `f3450c.png` (K without, K with, M without, M with, input).

### Cost

Per frame, 3440x1440, RTX 4080, replays of a Release build with K:

| | Fight | Fleet |
| --- | --- | --- |
| Objects drawn again, mean | 20 | 68, most 282 |
| **Thread of the game**: the analysis without / with, microseconds | 82 to 86 / 100 to 105 | 80 to 84 / 98 to 103 |
| **so** | **+18** | **+18** |
| **GPU**, time stamps around the pass, mean / median / 99 % | **15** / 14 / 30 | **44** / 29 / 179 |
| CS thread, mean, two runs each | +2 (noise: 5 % to 95 % of the frames -108 to +113) | +25 (-103 to +154) |
| GPU while it is off | 0.1 | 0.1 |

- Fight: frames up to 4,096. Fleet: up to 3,584. The time stamps are from a build that is not kept, in 6,000 and 2,800 ready frames. The longest pass took 0.56 ms.
- The time of whole frames shows nothing: +0.03 ms in Fleet, -0.7 ms in the fight, which is noise of the replay. The clock of the GPU went from 1,260 to 1,750 MHz between runs and follows the load, so **GPU times of whole frames cannot show something this small**: with
  the pass 33 times in each frame, they stayed the same.
- Memory: two buffers of 1 MiB, new memory for one of them in each frame that has moving objects.

### Tests

| Test | What |
| --- | --- |
| `d3d9_dlaa_objects_test` | fake driver: matching (order, copies that come into view, far jumps, 10,000 objects), which draws are noted, no DLAA, loading screen, dynamic buffers |
| `real_d3d9_dlaa_objects_test` | on the driver, all descriptor models, synchronization validation: each pixel of a rigid and a skinned object, with something in front, a part cut out and a second copy, camera and jitter moving, against a calculation in doubles; also with a skinning shader of the game. Largest error 0.002 pixels. **Without the option (2027-01-01):** the test calculates the vectors of the camera alone as well. Every pixel of both objects differs from them while the objects move,
none does while only the camera moves, and all vectors are exactly 0 while nothing moves |
| `d3d9_dlaa_frame_test`, `d3d9_dlaa_log_test`, `d3d9_options_test`, `core_shaders_test` | registers of the bones, the new column, the option, the shaders |
| `dlaa_evidence_test.py` | the commands `objects` and `smear`, and `run` with `dlaacam`, which DLL it gets and which ones are refused |

### Not verified

- The game itself, and a cloak, see above.
- L with object motion. Other GPUs.
- Objects that leave while a copy of them comes into view less than 0.5 units away: they are taken for one that moved. Not seen.
