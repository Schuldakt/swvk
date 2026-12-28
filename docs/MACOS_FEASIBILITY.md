# SWVK on macOS: is it possible, and is it worth it?

Research of 2026-12-26. Nothing was built or run, and no Mac was available. Numbers in brackets like [K1] are the sources at the end.

**How sure is it:** "Read" means taken from source code or a project's own text on that day. "Reported" means somebody else's claim or
measurement. "Inferred" is a conclusion of this document. Everything about SWVK running on a Mac is inferred.

## Answer in short

- **It looks possible with little code.** SWVK already is a Windows DLL, which is the form Wine needs. The newest KosmicKrisp source has 52 of our 53
  required features. The missing one, `fillModeNonSolid`, is needed only for wireframe and point fill. The game sets wireframe but was never seen drawing with it.
- **The project the owner means is almost certainly `d9mt`**, shipped in the app "SWTOR on Mac". It turns Direct3D 9 directly into Metal 4 and has this
  game as its main target.
- **`d9mt` is a sibling of SWVK.** It uses DXVK's Direct3D 9 frontend and the same shader parser (`dxbc-spirv`), with Metal 4 in place of Vulkan.
- **SWVK on KosmicKrisp should beat Broadsword's own setup (Wine and OpenGL). It will probably not beat `d9mt`**, because it adds a layer and has the
  same frontend. No measurement of either exists.
- **Rosetta is the largest risk in time.** Apple ends general Rosetta support after macOS 27. The game and today's Wine setups are x86-64.
- **Recommendation:** do the cheap experiment (stage 1) before deciding on a branch. If the aim is only a better picture on a Mac, compare the cost
  of adding SWVK's features to `d9mt`.

## 1. How the game runs on macOS today

There is no native game client. Broadsword announced "a native Mac launcher, not a native Mac game client" in September 2024 [S1]. The launcher went into
open beta on 2024-12-17, for Apple Silicon and macOS 14 or later, and runs the Windows game through a compatibility layer [S2]. Whether it has left beta was
not found; one player still called it a beta around the release of 8.0 (search excerpt only, the page could not be opened) [S3].

| Way | Direct3D 9 goes to | State | Suits this game? |
| --- | --- | --- | --- |
| **Official Mac app** | OpenGL, on an older Wine [S4] | supported by Broadsword | the baseline |
| **SWTOR on Mac** 0.1.18.1 (2026-12-24) | **Metal 4, through `d9mt`** | unofficial, changes every few days, macOS 26 or later [S4][S5] | made for it; needs the official app |
| **Mach9** 0.9.0 (2026-12-26) | Metal, through its own `mtld3d` | arm64 Wine with the FEX emulator, **no Rosetta** [M1] | no report for this game found |
| CrossOver | OpenGL (`wined3d`) or its old DXVK on MoltenVK | commercial | one report of the launcher failing in CrossOver 26 [S3] |
| Tools that patch CrossOver | newer DXVK on KosmicKrisp | beta, "patching can break games" [W3] | not reported |
| DXMT | not at all: Direct3D 10 and 11 only [M2] | active | no |
| D3DMetal (Apple's toolkit) | made for Direct3D 11 and 12. One secondary source also names 9; **not confirmed** | active | no evidence |
| Whisky | not examined. As far as known it is no longer maintained | - | no |

**`d9mt`, read from its README [D1]:**

- Written by neo773 (June 2026). The fork by Jan Drlý added 64-bit builds and is the one in the app. The driver is under the zlib license, its bridge to Metal under the LGPL.
- Compiles shaders to Apple's own bytecode, so no shader source is compiled while playing. It keeps shader and pipeline caches and compiles known pipelines in the background.
- "On an M5 Max it renders correctly and holds 60 fps with vsync at 4K." The author's machine ran without anti-aliasing [D2].
- Known gaps: stutter the first time in an area, no gamma ramps, **no mipmap LOD bias on M1 to M4**, little testing on macOS 26.
- MetalFX upscaling of the 3D scene exists since 0.1.17 (spatial, so it does not replace anti-aliasing) [S4].

**What is reported for speed:** the project's site shows 31 FPS for the official app and 60 for its own, "same Mac, same scene", but labels it "sample data" and names no
Mac [S4]. Treat it as advertising. **Known problems:** rare GPU errors that freeze the whole screen, less video memory on 8 and 16 GB Macs, rare freezes linked to Rosetta [S4][S5].

**Anti-cheat and account:** no kernel anti-cheat was found to block Wine, and the official app itself uses Wine. The author of SWTOR on Mac says he cannot promise that an account
will not be banned, and that Broadsword does not support such layers [S4]. The same holds for SWVK.

**The DX12 client matters here too.** SWTOR on Mac already runs it experimentally through a second translator, Mullion [S5]. If Broadsword moves to it, every Direct3D 9 project loses its purpose.

## 2. The two Vulkan drivers

| | KosmicKrisp | MoltenVK |
| --- | --- | --- |
| Status | conformant Vulkan 1.4, announced September 2026 [K2]; called "production ready" by LunarG [K3] | **deprecated by Khronos**, kept up by the community [V1] |
| Recommended for | Apple Silicon | Intel Macs and iOS [V1] |
| Needs | macOS 26 and Metal 4, M1 or later [K1] | macOS 12 or later |
| Version | Mesa 26.3.3 is the release branch, 27.0 in development | 1.4.2 of 2026-07-20 |
| Comes with | Mesa, LunarG's Vulkan SDK for macOS [K4], builds for Wine in arm64 and x86-64 [W1] | Vulkan SDK, CrossOver, Wine builds |

**Performance, by LunarG** (M3 Pro, macOS 27, September 2026 [K3]):

| | Metal | MoltenVK | KosmicKrisp |
| --- | --- | --- | --- |
| Aztec Ruins, high | 14,416 | 10,864 | 11,672 (81 % of Metal) |
| Aztec Ruins, normal | 38,274 | 26,991 | 27,747 (72 % of Metal) |
| 3DMark Wild Life, Android emulator | - | 29,893 | 29,595 |

These are limited by the GPU and come from the vendor. In reports from others, one benchmark found KosmicKrisp "equal or slower everywhere" (search excerpt, not opened) [K5], and
DXVK on KosmicKrisp needed 17.4 ms per frame in an Unreal 4 test where DXMT needed 4.7 ms, but was within 10 % in a light game [W2]. That is Direct3D 11, but it is the
closest comparison of "through Vulkan" with "directly to Metal" that was found, and it is not favorable.

**Known limits of KosmicKrisp:** no pipeline libraries, descriptor heaps, descriptor buffers or transform feedback. Metal's shader compiler has bugs that it works around, and M1 and
M2 on macOS 26 are its most fragile case [K1]. Allocating over the recommended limit on macOS 26 can crash the whole system; it guards against that since 2026-11-16.

**Under Wine: yes, it works today, unofficially.**

- Wine's Mac driver creates its surface from `VK_EXT_metal_surface` and otherwise loads whatever Vulkan library it was built for. `VK_KHR_win32_surface`, which we ask for, is provided by Wine itself [W4].
- Mach9 uses KosmicKrisp as its only Vulkan driver [M1]. The Sikarugir project publishes builds for Wine [W1].
- ROSilicon, an app for another game, runs a current DXVK with Direct3D 9 on it, as an option. Its first patch "makes the features KosmicKrisp lacks optional". When that was merged on 2026-11-29 the game had not been played on it yet [W5].
- Upstream DXVK finds no adapter on it, because of `fillModeNonSolid` [W2]. **SWVK would fail the same way today.**

## 3. What SWVK needs

From `src/swtor-vk/device_info.cxx` (`kFeatures`, `checkCompatibility()`), compared with the feature tables in the source of both drivers on 2026-12-26 [K6][V2]. The instance and
device need **Vulkan 1.3**, a graphics queue, and 256 bytes of push constants (unless descriptor heaps are used). KosmicKrisp offers exactly 256, MoltenVK 4,096.

**Not checked:** reports of vulkan.gpuinfo.org for real devices. A feature in the source can still be off on some Mac.

### Required features

| Required by SWVK | KosmicKrisp 26.3.3 | KosmicKrisp main | MoltenVK 1.4.2 | Our workaround |
| --- | --- | --- | --- | --- |
| Vulkan 1.3 | yes (1.4) | yes (1.4) | yes (1.4) | - |
| **`fillModeNonSolid`** | **no** | **no** | yes | easy: make it optional and fill solid instead. No draw with wireframe was seen in the traces |
| **`geometryShader`** | **no** | yes, since 2026-10-29 | **no** | easy: make it optional. No built-in shader and nothing in `src/d3d9` uses one |
| **`nullDescriptor`** | yes | yes | **no** | medium: bind real dummy resources everywhere |
| **`robustBufferAccess2`** | yes | yes | **no** | medium: weaker guarantee, needs a check of what the game reads out of bounds |
| **`depthClipEnable`** | yes | yes | **no**, comes with 1.4.3 | easy to medium: wait, or use depth clamp |
| **`shaderCullDistance`** | yes | yes | **no** | easy: D3D9 has no cull distance |
| `maintenance5`, `maintenance6`, `khrLoadStoreOpNone` | yes | yes | yes | - |
| `textureCompressionBC` (DXT textures) | depends on the device | depends on the device | depends on the device | M1 and later Macs are expected to have it; read it from the log |
| `sampleRateShading`, `samplerAnisotropy` (16x), `dualSrcBlend`, `independentBlend`, `depthClamp`, `depthBiasClamp` | yes | yes | yes | - |
| `timelineSemaphore`, `synchronization2`, `dynamicRendering`, descriptor indexing group, `bufferDeviceAddress` | yes | yes | yes | - |
| `shaderInt8`, `Int16`, `Int64`, 8 and 16 bit storage, `scalarBlockLayout`, `vulkanMemoryModel`, subgroup size control | yes | yes | yes, partly by GPU | - |
| The remaining required features (`multiViewport`, `occlusionQueryPrecise`, `imageCubeArray`, `hostQueryReset`, ...) | yes | yes | yes, partly by GPU | - |

**KosmicKrisp needs one or two features relaxed. MoltenVK 1.4.2 needs five, two of them with real work, and is deprecated: do not target it.** That also means no Intel Macs, which the official app excludes too.

### Used when available

| Optional | For | KosmicKrisp main | Without it |
| --- | --- | --- | --- |
| **Graphics pipeline library** | compile shaders when created, link at the draw | **no** | **the most important gap.** Whole pipelines are compiled at the first draw, which stutters. The store of known pipelines (`pipeline_store.cxx`) becomes essential |
| Descriptor heap, descriptor buffer | cheaper binding | no; heaps are on LunarG's list [K3] | the legacy path exists and is tested |
| Dynamic state 3: depth clip, sample locations | fewer pipelines | yes | - |
| Dynamic state 3: sample count, sample mask, alpha to coverage | fewer pipelines | no | only matters together with pipeline libraries |
| `robustImageAccess2`, feedback loop layout | safe reads, sampling the bound target | yes | - |
| Custom border color | shadow borders and similar | experimental, `MESA_KK_EXPERIMENTAL=custom_border` | falls back to the closest fixed color. Check the shadow edges |
| `VK_EXT_depth_bias_control` | exact depth bias with a float depth format | no | **check the shadows**: the game uses very small bias values, and its `D24S8` becomes a float format |
| `depthBounds` | not used by this game as far as known | M5 or later | - |
| `logicOp`, `largePoints` | rare states | yes | - |
| `wideLines` | wide lines | no | lines of width 1 |
| Non-seamless cube maps | D3D9's cube edges | no | seamless, hardly visible |
| Memory budget | reported memory | yes | - |
| Memory priority, pageable memory | behavior when memory is short | no | - |
| Present wait, present id, swapchain maintenance | latency, switching vsync | yes in the driver | - |
| Present timing | pacing | no | off |
| `VK_EXT_full_screen_exclusive` | exclusive fullscreen | not passed on by Wine | already optional |
| `VK_NV_low_latency2`, NGX, CUDA | Nvidia only | no | off |
| Transform feedback, sparse, stream output | not needed by D3D9 | no | - |

### Other points that were asked for

- **`D24S8`:** Apple Silicon has no such format, and KosmicKrisp's table has none. `D3D9VkFormatTable` already replaces it with `D32_SFLOAT_S8_UINT`, as it does for AMD. The interface still reports `D24S8` to the game.
- **MSAA:** 4x is supported on Apple GPUs. Resolves of depth: KosmicKrisp has sample zero, average, minimum and maximum, for stencil all but average. Our depth resolve picks from what the driver reports.
- **A tile-based GPU:** every interrupted render pass stores and loads all attachments. `d9mt`'s analysis puts one at about 600 MB with 4x MSAA in 4K [D2]. SWVK treats this as DXVK does and has not been
  tuned for it. **This is the most likely source of real GPU work on our side.**
- **LOD bias:** the game uses -0.75 on one sampler. Metal's samplers have a bias only from M5 on. KosmicKrisp
  adds it in the shader (`kk_nir_lower_descriptors.c`), while `d9mt` ignores it on M1 to M4. A small advantage in sharpness for SWVK.

## 4. Ways to do it

### A. The Windows DLL inside Wine (recommended)

`game → d3d9.dll (SWVK) → winevulkan → Vulkan loader → KosmicKrisp → Metal`

**The build stays as it is.** The DLL is built on Windows and copied to the Mac. No Apple toolchain and no cross-compiling. The run-time library is linked statically, so nothing has to be installed.

What was removed from the project was the *compile-time* support (`__WINE__`, MinGW, Linux). The run-time support was kept on purpose, and it is all there:

| In our code | On Wine |
| --- | --- |
| Loads `winevulkan.dll` first, then `vulkan-1.dll` | right order |
| `env::isWineVulkan()`, the correction of Wine's timestamps, the log to Wine's console | present |
| `VK_KHR_win32_surface` | provided by Wine |
| `D3DKMTCreateDCFromMemory` (`GetDC` of a surface), `D3DKMTEscape` with Wine's present rectangle | implemented in current Wine [W4] |
| `NtDelayExecution` | the code already expects Wine's version |
| SRW locks, condition variables | implemented |
| `SetThreadPriority` | exists; on macOS it probably has little effect (not verified) |
| `ChangeDisplaySettingsExW`, `EnumDisplaySettingsW` | works, but Wine emulates or refuses modes. **Expect trouble with fullscreen and Retina.** Prefer a borderless window |
| Window procedure hook (`SetWindowLongPtr`), `SetWindowPos` | works. Order and number of messages can differ |
| `SetCursor`, `SetCursorPos` | works; mouse look was slow enough in Wine that SWTOR on Mac patches it |
| `ReplaceFile`-style writes (`MoveFileExW`, `FlushFileBuffers`) | implemented |
| `SetFileInformationByHandle` with `FileRenameInfoEx` | unfinished in Wine. Only the C++ library contains the call, for functions that we do not use |
| Shared handles | not ported, not needed |

**Cost:** small to reach the first picture: two features made optional, a rule for KosmicKrisp where drivers are told apart, a log of what is missing. **Medium** for good quality: shadows, fullscreen,
fewer interrupted passes, pipeline warm-up. Installation is a separate cost: a Wine build with KosmicKrisp is needed, and the official app's own Wine does not have it.

### B. A native macOS or Winelib build

**Not useful.** The game is a Windows program and stays in Wine. A native library would need a Windows-side stub and a call bridge, plus a macOS toolchain, a second standard library and the platform branches
that were just removed. It saves little: Wine's Vulkan forwarding is already a thin native call. Large cost.

### C. Others

| | What | Cost | Verdict |
| --- | --- | --- | --- |
| **C1** | Bring SWVK's own features to `d9mt` as contributions or a fork | medium per feature | **worth a serious look.** Same frontend, Metal already done, players exist. It is MinGW-built and not in our style, and features written for Vulkan passes have to be redone for Metal |
| **C2** | A Metal backend in SWVK | very large | repeats what `d9mt` did |
| **C3** | A with Mach9 in place of a Rosetta-based Wine | like A | **the way past macOS 27.** Its Wine and KosmicKrisp are native arm64, only x86 code is emulated |
| **C4** | C3 plus an ARM64EC build of our DLL | medium | our code would run natively next to the emulated game. Clang and the Windows SDK can target it, but removed ARM branches and SSE code would have to come back. Later, if ever |

### Rosetta 2

- **SIMD is no problem.** We set no `-mavx` or `-march`, so the build uses SSE2 only, and the AVX path in `util/bit.hxx` is not compiled with Clang. Rosetta now also translates AVX and AVX2, not AVX-512 [A1].
- **The end is announced.** General support lasts through macOS 27. After that only a subset remains, for "older unmaintained gaming titles" [A1][A2]. SWTOR is maintained, so do not count on it.
- This hits the official app and `d9mt`'s current engine as well. SWTOR on Mac says its engine after Rosetta "is not decided" [S5]. So the problem is not ours alone, but a branch started now has to plan for C3.

## 5. Would it run better?

**Honest expectation (inferred, no measurement exists):**

| Compared with | Expectation | Why |
| --- | --- | --- |
| Official app (OpenGL) | **better, probably clearly** | Apple's OpenGL is old and no longer developed, and the official app's Wine is old too. The unverified 31 against 60 FPS of `d9mt` points the same way |
| DXVK on KosmicKrisp | about equal | same design. We gain from warm-up and tuning for one game |
| **`d9mt`** | **equal at best, more likely somewhat slower** | the same frontend, but we add Vulkan, Wine's forwarding and Mesa. It is already tuned on this game and on Apple's GPUs |

**Where the time goes.** In our timing of a trace on Windows (`D3D9_HANDOFF.md`, "Timing"), the DLL took about 0.7 ms per frame on the main thread, and the rest was not ours. That tool replays a file, so it does
not show the game itself. Still, the game's own thread is widely the limit, and then:

- **The CPU side cannot gain much from any graphics DLL.** Rosetta and Wine slow the game's own code whatever we do.
- Extra work of Vulkan and Mesa mostly falls on our other threads and does not slow the game directly, as long as cores are free.
- **On small Macs (M1, M2, Air) at high resolution with 4x MSAA the GPU is the limit.** There `d9mt` can control passes and memory directly, and we can only hope that KosmicKrisp does well. LunarG's own figures leave 20 to 28 % to Metal.

**What must be measured,** on one Mac, at one place, with the same settings: official app, `d9mt`, SWVK. Median and 99 % frame time, slow frames in a first and a second session, CPU time of the game's thread, and GPU time. Do it on a
crowded place (CPU) and in an open landscape at full resolution with 4x MSAA (GPU).

### What our planned features mean on a Mac

| Feature | On macOS |
| --- | --- |
| **Compiling pipelines ahead of time** | helps more than on Windows, because there are no pipeline libraries and shaders are translated twice (SPIR-V to Metal's language, then Metal's compiler). `d9mt` has this already, so it closes a gap and gives no lead |
| Better filtering, resolves in linear light, fog, sharpening and shadow options | carry over: plain Vulkan and shader work. **This is what SWVK would have over `d9mt`** |
| Shading per sample | works, but expensive on small Macs |
| **DLAA / NGX** | not available: Nvidia only |
| **MetalFX temporal** | the Apple counterpart. Takes jittered color, depth and motion, the same inputs as DLAA, so the work on motion vectors would not be lost. That it accepts equal input and output size (pure anti-aliasing) is **not confirmed** |

**Reaching MetalFX from SWVK is hard.** Wine refuses `VK_EXT_metal_objects` and hides the Metal memory extension from programs [W4], so a Windows DLL cannot get at the Metal textures. It needs a changed driver or a native helper library. MacLauncher does it with a
changed KosmicKrisp that accepts DLSS calls [W6]. A temporal anti-aliasing of our own in plain Vulkan would work on every platform and avoid all this.

## 6. Plan

### What the owner has to provide

1. **A Mac:** model, chip, memory, macOS version. It has to be Apple Silicon with **macOS 26 or 27**. Do not update to macOS 28.
2. How the game runs there today: official app, SWTOR on Mac or CrossOver. Which resolution, Retina or not, and the game's settings.
3. The goal in one sentence: more speed, a better picture, or independence from `d9mt`? The answer decides between A and C1.
4. Time to play and send logs. Nobody else can test this.

### Stages

| Stage | What | Go on if |
| --- | --- | --- |
| **0. Look at what exists** (no code) | Install SWTOR on Mac and play. Note speed, picture and stutter against the official app | something is missing that SWVK would give |
| **1. First experiment** | (a) Run `vulkaninfo` with KosmicKrisp. (b) Put the current `d3d9.dll` and `tools/demo/d3d9_window` into a separate Wine prefix of Mach9, or of a Wine with a Sikarugir build, with `WINEDLLOVERRIDES=d3d9=n`. **Expected: it stops with "Device does not support required feature 'fillModeNonSolid'"**, which proves that everything before it works. (c) Make the two features optional and try again | the demo window draws |
| **2. The game** | The same with the game, in a copy of the prefix so that the official install stays untouched. Check shadows, interface, alpha, fullscreen | it is playable for an hour |
| **3. Measure** | The comparison of section 5 | **not clearly slower than `d9mt`**, or the picture is worth the difference |
| **4. The branch** | KosmicKrisp profile, warm-up of pipelines, fewer interrupted passes, shadow bias, a way to install | - |
| **5. After Rosetta** | Move to an arm64 Wine, then judge ARM64EC | - |

Stages 0 and 1 need no branch. The changes of stage 1 are harmless on Windows and can live in `main`: unused features become optional.

### Main risks

| Risk | Weight |
| --- | --- |
| `d9mt` stays ahead, and the branch has no users | **high** |
| Rosetta ends with macOS 28 (expected in autumn 2027) | **high**, but shared by all |
| Stutter without pipeline libraries | high in the first session, lower later |
| Broadsword moves to the DX12 client | medium to high, for the whole project |
| Faults in KosmicKrisp or in Metal's compiler, worst on M1 and M2 | medium; the driver changes weekly |
| The project was made Windows-only on purpose; no Mac in CI | medium: every change can break it unnoticed |
| An account is punished for a changed graphics DLL | unknown; no case found |

## Open questions

| Question | What settles it |
| --- | --- |
| Which Mac, which macOS, which goal? | the owner |
| Does SWVK create a device on KosmicKrisp? | stage 1 |
| Is it faster or slower than `d9mt`? | stage 3 |
| Do shadows survive without exact depth bias and custom border colors? | stage 2 |
| Does the official app's launcher accept another Wine and prefix with SWVK? | SWTOR on Mac shows that it can be made to; its method could be reused |
| Does the game run on Mach9 (FEX)? | try it; no report found |
| Does MetalFX temporal accept equal sizes? | a small Metal program, `supportedInputContentMinScale` |
| Which Macs report which features? | `vulkaninfo` from stage 1, or vulkan.gpuinfo.org |

## Sources

Read on 2026-12-26 unless noted.

| | |
| --- | --- |
| S1 | Vulkk, 2024-09-21, <https://vulkk.com/2024/09/21/swtor-getting-native-mac-client-more-details-on-7-6-producer-letter-q3-2024-recap/> (search excerpt) |
| S2 | Swtorista on the open beta of 2024-12-17, <https://swtorista.com/articles/swtor-mac-launcher-is-in-open-beta-testing-all-mac-users-may-download-the-mac-launcher/> |
| S3 | CodeWeavers forum, <https://www.codeweavers.com/compatibility/crossover/forum/star-wars-the-old-republic?msg=360049> (search excerpt, page refused access) |
| S4 | SWTOR on Mac, <https://swonmac.com/>, release 0.1.18.1 of 2026-12-24 |
| S5 | <https://github.com/jdrly/swtor-on-mac>: README and `docs/adr/0001` |
| D1 | <https://github.com/jdrly/d9mt>, fork of <https://github.com/neo773/d9mt> (created 2026-06-10): README |
| D2 | `d9mt`, `docs/gpu-4k.md` |
| K1 | Mesa, <https://docs.mesa3d.org/drivers/kosmickrisp.html> and its list of workarounds |
| K2 | LunarG, 2026-09-25, <https://www.lunarg.com/kosmickrisp-achieves-vulkan-1-4-conformance-on-apple-silicon/>. The page also prints 2025; Mesa's history (1.4 exposed 2026-07-14) fits 2026 |
| K3 | LunarG at XDC 2026, <https://www.lunarg.com/wp-content/uploads/2026/09/XDC-2026-KosmicKrisp-LunarG.pdf>. The percentages of Metal are computed here |
| K4 | Vulkan SDK 1.4.363.0, 2026-09-29, <https://www.lunarg.com/lunarg-releases-vulkan-sdk-1-4-363-0/> |
| K5 | <https://github.com/kaeawc/simee/pull/396>, 2026-11-27, M3 Max (search excerpt) |
| K6 | Mesa `src/kosmickrisp/vulkan/kk_physical_device.c`, `kk_format.c`, `kk_sampler.c`: branches 26.2, 26.3 (26.3.3) and main (27.0.0-devel), <https://gitlab.freedesktop.org/mesa/mesa> |
| V1 | MoltenVK README and `Docs/Whats_New.md`, <https://github.com/KhronosGroup/MoltenVK> |
| V2 | MoltenVK main, `MVKDevice.mm` and `MVKExtensions.def` |
| W1 | <https://github.com/Sikarugir-App/mesa-kosmickrisp/releases>, 20261128_1 of 2026-12-04 |
| W2 | <https://github.com/yassinsolim/mac-game-compat-lab>: README, results of November and December 2026 |
| W3 | <https://github.com/macprotips/GPTK-Patcher-Tool/releases/tag/v1.4.0>, 2026-12-07 |
| W4 | Wine 12.0-rc3: `dlls/winemac.drv/vulkan.c`, `dlls/win32u/vulkan.c`, `d3dkmt.c`, `dib.c`, `dlls/winevulkan/make_vulkan`, `dlls/kernelbase/file.c`, <https://gitlab.winehq.org/wine/wine> |
| W5 | <https://github.com/victormlourenco/ROSilicon/pull/36>, 2026-11-29 |
| W6 | <https://github.com/procrastinine/maclauncher-kosmickrisp> and `docs/runtimes/CROSSOVER.md` of MacLauncher |
| M1 | <https://github.com/athei/mach9>: README, `docs/internals.md`, 0.9.0 of 2026-12-26 |
| M2 | <https://github.com/3Shain/dxmt>: README |
| A1 | Apple, "About the Rosetta translation environment", <https://developer.apple.com/documentation/apple-silicon/about-the-rosetta-translation-environment> |
| A2 | Apple support, <https://support.apple.com/en-us/102527> |

MetalFX: <https://developer.apple.com/documentation/metalfx/mtlfxtemporalscaler>. Phoronix refused access and was not used.
