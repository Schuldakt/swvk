# DLAA through NGX: design for stage 3

Written 2026-12-27. Nothing in `src/` or `tests/` was changed for it. It continues `docs/DLAA_FEASIBILITY.md`, which has the DLAA
point, the two cameras, and the plan.

**Rule for this file:** our own words, plus names of functions, parameters and constants. No text or code of NVIDIA's SDK.

How sure a statement is:

- **SDK**: from the headers or the DLSS Programming Guide of the local checkout, SDK 310.9.16. The guide in it is older (310.6.0), so
  the headers win where they differ. Figures of the guide could not be displayed, only its text was read.
- **Measured**: seen on this machine on 2026-12-27 with a small program in `build-ngx/probe` (RTX 4080, driver 621.47).
- **Outside**: from another source, which is named.
- **Proposal**: our choice, not tested.

**Updated 2026-12-28, after stage 3a:** features were created and evaluated on the driver, with synthetic pictures. Corrections are marked "Measured 2026-12-28"; the numbers are in `docs/DLAA_HANDOFF.md`, section
"Stage 3a: NGX in the backend". The code is in `src/swtor-vk` (`ngx.cxx`, `ngx_api.cxx`), not in `src/d3d9` as sections 2 and 5 propose.

**Built 2026-12-27, stage 3b** (`docs/DLAA_HANDOFF.md`, "Stage 3b: the join"): the start, the fallbacks of section 9, and the way back into `T4`. As proposed, with two differences: the depth goes in as `D24S8`, without a copy to `R32F`, and a failed
feature leaves the game its multisampling at once, because it is created before the first image.

## Summary

| Question | Answer |
| --- | --- |
| Link or load | **Link the static library `nvsdk_ngx_s.lib`.** For Vulkan the SDK has no supported way to load the runtime ourselves |
| Identity | A project ID (a GUID of our own) with the engine type `CUSTOM`. No registration needed |
| Mode | `NVSDK_NGX_PerfQuality_Value_DLAA`, input size = output size |
| Flags | `MVLowRes` only. Not `IsHDR`, `DepthInverted`, `MVJittered`, `AutoExposure`, `AlphaUpscaling` |
| Color | 8 bit, gamma encoded: the LDR mode fits. Before the color grading |
| Preset | Leave it at the default, which is K for DLAA. Option for J, K, L, M |
| Thread | The CS thread, together with a lock, because NGX is not thread-safe |
| Surprise | **Using NGX starts NVIDIA's updater, a program that looks for new versions online.** See "The updater" |

## 1. Link or load

| | Link `nvsdk_ngx_s.lib` | Load the runtime with `GetProcAddress` | A second DLL of ours that links it |
| --- | --- | --- | --- |
| Supported by the SDK | yes, the documented way | **not for Vulkan** | yes |
| What is missing | nothing | The header-only variant (`NVSDK_NGX_HEADER_ONLY`) only covers CUDA. The runtime's own Vulkan entry points have other signatures than the public ones, and those for a project ID are not declared for Vulkan | nothing |
| Risk | none seen | a wrong guess is a crash in the game, now or with a later driver | one more file to install, version check between the two |
| NVIDIA code in `d3d9.dll` | a small part | none | none |
| License | allowed as object code inside an application with its own function, with the conditions in section 11 | the headers would still be used to build it, so not free of the license | the same conditions, for the second DLL |

Loading `nvngx_dlss.dll` directly, past the runtime in the driver, is out of the question: the runtime checks its signature, and going
around that is what the license forbids (4d).

**Recommendation: link.** Keep everything that includes an NGX header in one source file behind a small interface of our own. If the
owner wants a `d3d9.dll` without any code of NVIDIA, that file can move into a second DLL without a change elsewhere.

**Measured:**

- `nvsdk_ngx_s.lib` (Release, `/MT`) and `nvsdk_ngx_s_dbg.lib` (Debug, `/MTd`) link with Clang 22, `lld-link` and our static run-time library, in a program,
  in a DLL, and in a DLL through a static library as in our build. No warning, no Visual C++ DLL.
- Imports: only `kernel32`, `advapi32` and `user32`. The rule in `d3d9_dll_imports_test` (no DLL of the C++ run-time library) holds.
- The probe with all calls is 255 KB, the C++ run-time library included.
- `NVSDK_NGX_SUCCEED` and `NVSDK_NGX_FAILED` do not compile with `-Wextra -Werror` (comparison of different signs). Compare with
  `NVSDK_NGX_Result_Success`, or write our own helper.
- Do not include `nvsdk_ngx_helpers.h`: it pulls in Direct3D and CUDA. `nvsdk_ngx_helpers_vk.h` is enough.

Other variants: `_d` is for the dynamic run-time library, `_iterator0/1` for other iterator debug levels, `vs2010` to `vs2013`, `uwp` and
`khr` for other tool chains.

## 2. Build

`cmake/SwvkNgx.cmake` is done and tested by itself. It is not included anywhere yet.

| Name | Meaning |
| --- | --- |
| `SWVK_NGX_SDK_DIR` | Cache variable. If empty: the environment variable of the same name, then `NVIDIADLSS` in the source directory. An empty value is looked up again at each configure |
| `SWVK_ENABLE_NGX` | `ON`. With `OFF` an SDK that is there is ignored, for a build that must not have NVIDIA code |
| `SWVK_HAVE_NGX` | Result, `ON` or `OFF` |
| `swvk-ngx` | Interface target with headers (as system headers) and libraries. Only exists with an SDK |
| `SWVK_NGX_DLL_DIR` | Folder with the SDK's own release DLL, for tests. Never package it |

Tested: no SDK, SDK by cache variable, by environment variable, switched off, wrong folder, empty checkout, an SDK added after the first
configure, Release and Debug. A missing SDK never fails the configure.

**Lines to add later.** In `CMakeLists.txt`, after `include(cmake/SwvkShaders.cmake)`:

```cmake
# DLAA, if there is a local DLSS SDK
include(cmake/SwvkNgx.cmake)
```

In `src/d3d9/CMakeLists.txt`, after the first `target_sources`:

```cmake
# The only file that knows NGX, or a stand-in that says there is none
if(SWVK_HAVE_NGX)
  target_sources(Swtor-Vk PRIVATE FILE_SET swvk_d3d9_ngx_sources TYPE SOURCES FILES dlaa_ngx.cxx)
  target_link_libraries(Swtor-Vk PRIVATE swvk-ngx)
else()
  target_sources(Swtor-Vk PRIVATE FILE_SET swvk_d3d9_ngx_sources TYPE SOURCES FILES dlaa_ngx_none.cxx)
endif()
```

In `tests/d3d9/CMakeLists.txt`:

```cmake
swvk_add_gpu_test(real_d3d9_ngx_test ngx_real_test.cxx)
target_compile_definitions(real_d3d9_ngx_test PRIVATE SWVK_TESTS_NGX_DLL_DIR="${SWVK_NGX_DLL_DIR}")
```

The header `dlaa_ngx.hxx` has no NGX type in it, so no other file needs a macro. With the stand-in, `d3d9.dlaa = True` writes one line to
the log and changes nothing.

## 3. Call sequence

**Measured 2026-12-28:** steps 1 and 2 are left out. The extensions are a fixed list, and step 4 says if they do not suffice. A feature can be used in the command buffer that creates it.

"Game" is the thread that calls Direct3D, "CS" the thread that owns `SwvkContext`.

| | When | Thread | Calls |
| --- | --- | --- | --- |
| 1 | `d3d9.dlaa` is on and the DLL was found, before the Vulkan instance | game | `NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements` |
| 2 | instance exists, before the device | game | `NVSDK_NGX_VULKAN_GetFeatureRequirements`, `NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements` |
| 3 | device exists, **before the first back buffer** | CS, game waits | `NVSDK_NGX_VULKAN_Init_with_ProjectID` |
| 4 | right after | CS | `NVSDK_NGX_VULKAN_GetCapabilityParameters`, read, `NVSDK_NGX_VULKAN_DestroyParameters` |
| 5 | right after | CS | `NVSDK_NGX_VULKAN_AllocateParameters`, kept for the life of the device |
| 6 | size known: device creation and `Reset`, before the surfaces | CS, game waits | set parameters, `NVSDK_NGX_VULKAN_CreateFeature1` |
| 7 | each frame at the DLAA point | CS | set parameters, `NVSDK_NGX_VULKAN_EvaluateFeature_C` |
| 8 | `Reset` with another size | CS, GPU idle | `NVSDK_NGX_VULKAN_ReleaseFeature`, then 6 |
| 9 | the Direct3D device is destroyed | CS, GPU idle | `ReleaseFeature`, `DestroyParameters`, `NVSDK_NGX_VULKAN_Shutdown1` with our device, before `vkDestroyDevice` |

Steps 3 to 6 come before the surfaces because stage 0 decides there whether they really have one sample. **The decision must depend on
"DLAA works", not on the option.** Otherwise a failure leaves a picture without any anti-aliasing.

Nothing of NGX is called if `d3d9.dlaa` is off.

### Identity

| | `NVSDK_NGX_VULKAN_Init` | `NVSDK_NGX_VULKAN_Init_with_ProjectID` |
| --- | --- | --- |
| Needs | a number that NVIDIA gives out | any string in the form of a GUID, an engine type and an engine version |
| For us | only if NVIDIA assigns one | **yes**, with `NVSDK_NGX_ENGINE_TYPE_CUSTOM` |

- Generate one GUID for the project, keep it as a constant forever, and pass our version as engine version. Do not take the one of the probe or
  the example in the guide.
- **Measured:** an unregistered GUID is accepted. The runtime maps it to a general entry for custom engines.
- The guide's checklist for a release asks for an ID of the game's own. Whether NVIDIA expects one from a project like this is a question for
  NVIDIA.

### Requirements

**Measured** with `NVSDK_NGX_Feature_SuperSampling`:

| | Result |
| --- | --- |
| Instance extensions | `VK_KHR_get_physical_device_properties2` |
| Device extensions | `VK_NVX_binary_import`, `VK_NVX_image_view_handle`, `VK_KHR_buffer_device_address`, `VK_KHR_push_descriptor` |
| Offered by the driver | all of them |
| Least architecture | 0x160, which is Turing, RTX 20 (**outside**: the meaning of the number) |
| `SuperSampling.MinDriverVersionMajor` / `Minor` | 470 / 0 |
| Without the device extensions | `Init` succeeds, `SuperSampling.Available` is 0, `FeatureInitResult` is `FAIL_PlatformError` |

- The guide asks for a driver from after 3 March 2022, such as 512.15, and Vulkan 1.1. We need Vulkan 1.3 anyway. Do not check a version
  ourselves: use `SuperSampling.NeedsUpdatedDriver` and write the version it wants to the log.

What has to change in the backend:

1. `SwvkDeviceCapabilities::disableUnusedFeatures` turns off both `NVX` extensions on Windows, since only Wine used them. They have to
   stay on if DLAA wants them.
2. `VK_KHR_push_descriptor` and `VK_KHR_buffer_device_address` are not in `SwvkDeviceExtensionInfo`. The feature `bufferDeviceAddress` is already
   on. Neither is `VK_KHR_get_physical_device_properties2` in `SwvkInstanceExtensionInfo`.
3. Compare the names that NGX returns with what we know. For an unknown one, log its name and go on without DLAA, rather than enable something
   that the backend has not seen.
4. The option belongs to the frontend, but instance and device are created by the backend: hand over a flag, as `SwvkInstanceFlags` does.
5. In "safe mode", the second attempt at a device, leave them off, and DLAA with them.

### Parameters at creation

| Name | Value |
| --- | --- |
| `Width`, `Height`, `OutWidth`, `OutHeight` | size of the back buffer, all the same. At least 64x32 |
| `PerfQualityValue` | `NVSDK_NGX_PerfQuality_Value_DLAA` |
| `DLSS.Feature.Create.Flags` | `MVLowRes` |
| `DLSS.Enable.Output.Subrects` | 0 |
| `CreationNodeMask`, `VisibilityNodeMask` | 1, 1 |
| `DLSS.Hint.Render.Preset.DLAA` | from our option, before the creation |

Why these flags:

| Flag | Set | Why |
| --- | --- | --- |
| `MVLowRes` | **yes** | Sizes are the same, but it also says that the vectors are not dilated. NGX then dilates them itself, which the guide prefers |
| `MVJittered` | no | We calculate the vectors from matrices without jitter |
| `DepthInverted` | no | 0 is near, 1 is far |
| `IsHDR` | no | see "Color" |
| `AutoExposure` | no | Exposure is a matter of HDR |
| `DoSharpening` | no | No longer supported. `Sharpness` stays 0 |
| `AlphaUpscaling` | no | We keep the game's alpha ourselves |

`CreateFeature1` takes the device, which `CreateFeature` cannot know in Vulkan. It records into a command buffer. Give it a command list of its own,
submit it, and evaluate in a later one (**proposal**; the SDK does not say whether one list is enough).

### Parameters of each frame

| Name | Value |
| --- | --- |
| `Color` | the finished scene, `T4` in the feasibility study |
| `Output` | an image of our own, see section 5 |
| `Depth` | our copy of the depth, see section 8 |
| `MotionVectors` | our `RG16F` image, see section 6 |
| `Jitter.Offset.X`, `.Y` | the jitter of this frame in pixels, see section 7 |
| `MV.Scale.X`, `.Y` | 1, 1. Never 0 |
| `DLSS.Render.Subrect.Dimensions.Width`, `.Height` | full size. Do not leave them at 0 |
| `Reset` | 1 if `DlaaFrame::reset` is not clear, else 0 |
| `DLSS.Pre.Exposure`, `DLSS.Exposure.Scale` | 1, 1 |
| `ExposureTexture` | none, only for HDR |
| `DLSS.Input.Bias.Current.Color.Mask` | none, see below |
| `FrameTimeDeltaInMsec` | 0. Only for research, according to the header |
| everything else | null or 0 |

`NGX_VULKAN_EVALUATE_DLSS_EXT` sets all of them and calls the evaluation. Its structure has to be zeroed first.

**A correction to the feasibility study:** it wanted to use the mask for the current color if particles smear. The guide now says
not to use it: only the outdated preset F reads it. Particles need another idea in stage 5.

A frame that is not `DlaaFrameState::kReady` is not evaluated. The next one that is has `kNoHistory` set, and so gets a reset.

### Release, `Reset`, lost device

- A feature may only be released when no command buffer that used it is still running. `Shutdown1` comes after the last release.
- `Reset` with the same size and formats: keep the feature, and set `Reset` in the next frame (`DlaaReset::kDevice`).
- `Reset` with another size: wait for the GPU, release, create again.
- Never initialise NGX again in `Reset`. It took **1.5 to 1.8 s (measured)**, and starts the updater each time.
- `D3DERR_DEVICELOST` is only emulated by us. The Vulkan device goes on, so nothing happens to NGX.
- After a real `VK_ERROR_DEVICE_LOST`: no more evaluation. Release and shut down as usual when the device is destroyed.
- In `isInModuleDetachment()`: call nothing, like the other destructors.
- By default the memory of a released feature is kept for the next one. Set `FreeMemOnReleaseFeature` to 1 if a change of size shows that it adds up.

### The updater

**Measured, and not described as a consequence of `Init`:** four runs of the probe started at least 21 processes of `nvngx_update.exe` from the driver's
folder, 15 of them by one run, for `dlss`, `dlssg` and `dlssd`. They ended by themselves within three minutes. Three small files in
`C:\ProgramData\NVIDIA\NGX\models\config` were rewritten in that time. According to its log, the runtime also set the access rights of the folder `models`.

Each run made the queries of steps 1 and 2 and then `Init`. Which of them starts the updater was not separated, so take it that any call may.

- We do not call `NVSDK_NGX_UpdateFeature`, and it happens anyway. No parameter against it was found in the headers.
- It is NVIDIA's normal behavior for every game with DLSS, and the license has the user agree to updates. Still, **the README should say
  that `d3d9.dlaa` makes NVIDIA's driver look for updates online.**
- Tests must not do this on every run, see section 10.

## 4. Color

From `docs/SWTOR_API_TRACE.md` and the feasibility study: the scene is `A8R8G8B8`, which is `VK_FORMAT_B8G8R8A8_UNORM`. The game lights in gamma space, has
no sRGB states and no float target.

| Consequence | |
| --- | --- |
| LDR mode | It wants values from 0 to 1 in an encoding like sRGB, and works with 8 bits. That is what we have |
| HDR mode | Would be for linear colors. Wrong here, and slower |
| Tone mapping | NGX wants to run before it. The game has none. Its `ColorLUTRemap` is a color grading and comes after our point, as do depth of field and the interface |
| Exposure | not used |
| Banding | Input and output have 8 bits, and the grading comes after. DLAA cannot add precision |
| Bloom | A second target of the same format and size, with the bloom option of the game. Not an input of DLAA |

## 5. Vulkan

### Images

NGX takes a `NVSDK_NGX_Resource_VK` for each image. `NVSDK_NGX_Create_ImageView_Resource_VK` fills it:

| Member | From |
| --- | --- |
| `ImageView` | `SwvkImageView::handle()` |
| `Image` | `SwvkImage::handle()` |
| `SubresourceRange` | `SwvkImageView::imageSubresources()`, one level, one layer, one aspect |
| `Format` | `SwvkImageView::info().format` |
| `Width`, `Height` | `SwvkImage::info().extent` |
| `ReadWrite` | true only for the output |

- Fill it in each frame, after `ensureImageCompatibility()`. That function and the defragmentation give an image new memory, and with it a new `VkImage`.
- The structure only has to live until the call returns, as far as the guide tells. Keep the images alive with `SwvkCommandList::track()`.

| Image | Format | Usage | Layout for NGX |
| --- | --- | --- | --- |
| Color, the game's | `B8G8R8A8_UNORM` | `SAMPLED` | read-only |
| Motion vectors, ours | `R16G16_SFLOAT` | `STORAGE`, `SAMPLED` | read-only |
| Depth, ours | `R32_SFLOAT` | `STORAGE`, `SAMPLED` | read-only |
| Output, ours | `R8G8B8A8_UNORM` | `STORAGE`, `SAMPLED` | `GENERAL` |

- The guide wants inputs readable by shaders and the output as a storage image, and says that NGX brings them back to that state. It does not name
  the Vulkan layouts. `SHADER_READ_ONLY_OPTIMAL` and `GENERAL` are the obvious ones.
- **Measured 2026-12-28:** `GENERAL` is right for all images, with and without unified layouts. NGX records no transition for them. The proposal below is not needed.
- With unified layouts, which the backend uses where it can, all our images are in `GENERAL`. **Proposal:** transition the inputs to
  `SHADER_READ_ONLY_OPTIMAL` before the call and back afterwards. Then a barrier inside of NGX matches as well. Let the validation layer decide.
- The output has to be another image than the input. Copy it back to `T4` with a small compute shader that **writes only RGB**: depth of field reads the alpha
  of the game.
- `RGBA16F` as output lets NGX store its own data there and allocate less, says the guide. Try it once the rest works.
- **Measured:** `B8G8R8A8_UNORM`, `R8G8B8A8_UNORM` and `R16G16_SFLOAT` can be storage images on this driver, `D24_UNORM_S8_UINT` cannot.

### Command buffer

NGX records into the command buffer that we give it. It does not submit, as far as the SDK tells. **It changes the state and does not restore it.**

`SwvkContext::beginExternalRendering()` is made for this, and `DlaaView::draw()` already uses it: it ends the render pass, writes all pending barriers, and marks the
whole graphics state as dirty. What is missing:

1. **The `VkCommandBuffer`.** `SwvkCommandList::getCmdBuffer()` is private. Add a public method that returns the execution command buffer and marks it as used.
   Otherwise a list with nothing but NGX in it counts as empty.
2. **Descriptor heaps, which are the default on this driver** (from 595.84 on, except on Blackwell). Call `SwvkCommandList::invalidateDescriptorHeapBinding()` after NGX. So far only a
   test uses it.
   **Measured 2026-12-28:** that is not enough. NGX reads through the driver's own heap and gives a black picture, and later a lost device, while ours is bound. A descriptor set has to be pushed *before* the call.
3. **Descriptor buffers.** `ensureDescriptorHeapBinding()` only knows heaps, and `setDescriptorHeap()` does nothing if the heap is the same. After NGX,
   nothing would bind the descriptor buffers again. This needs a new path.
4. **A barrier.** The tracker of the context does not see what NGX does. After the call: everything before, all writes, to everything after, all reads and writes.

Test all three descriptor models with `forEachModel()`.

### Threads

- NGX is not thread-safe, not even for different features. All calls go to the CS thread. The exceptions are the queries of steps 1 and 2, before that thread exists.
- One mutex for the process in `dlaa_ngx.cxx`, for the case of two Direct3D devices. It is never contended otherwise.
- Creation, release and shutdown might use a queue; the SDK does not say. Do them while the GPU is idle and hold `SwvkDevice::lockSubmission()`.
- The callback for the log can come from any thread, several at once. `Logger` has a lock.

## 6. Motion vectors

| | |
| --- | --- |
| Direction | **from the current frame to the previous one**: position now + vector = position before |
| Unit | pixels of the render size, with fractions |
| Axes | x to the right, y **down**, origin at the top left |
| Example | An object that moved 10 pixels to the right has x = -10 |
| No motion | (0, 0) |
| Size | one for each pixel of the color image |
| Format | `RG16F` or `RG32F`, X in red, Y in green |
| Jitter | not in the vectors, and `MVJittered` not set |
| Other conventions | `MV.Scale` multiplies. We do not need it |

`RG16F` has steps of 1/16 pixel between 64 and 128 pixels, 1/1024 between 1 and 2. That is enough. `RG32F` is a cheap experiment if fast turns look bad.

### Formula for the compute shader

For the pixel in column `i` and row `k`, with the viewport at (0, 0), size `W` x `H`, jitter `(jx, jy)`, and depth `d`:

```text
ndc.x  = 2 * (i - jx) / W - 1
ndc.y  = 1 - 2 * (k - jy) / H
prev   = previousViewProj * inverse(currentViewProj) * (ndc.x, ndc.y, d, 1)
prev   = prev.xy / prev.w
vector = ((prev.x - ndc.x) * W / 2, (ndc.y - prev.y) * H / 2)
```

- **There is no `i + 0.5`.** `bindViewportAndScissor()` already moves everything by half a pixel for Direct3D 9, which cancels the pixel center.
- Both matrices are those without jitter (`DlaaCamera::viewProj`). Multiply them on the CPU with doubles and pass one matrix for each camera.
- Which camera: the sky's from `DlaaFrame::getSkyDepth()` on, the world's below. Without a sky camera, the rotation of the world camera.
- `prev.w <= 0` means that the point was behind the camera: write (0, 0).
- Moving objects overwrite this in stage 4. **Done 2026-12-29:** `docs/DLAA_HANDOFF.md`, "Stage 4: object motion".

## 7. Jitter

| | |
| --- | --- |
| Unit | pixels of the render size |
| Range | -0.5 to 0.5 |
| Axes | like the vectors: x to the right, y down |
| No jitter | (0, 0) |
| Sequence | Halton. The guide does not name the bases; 2 and 3 are usual |
| Length | 8 at least for DLAA in one place of the guide, 16 at least and better 32 in another. **Proposal: 16** |

**Measured 2026-12-28: the formula below is right**, `Jitter.Offset` is what the picture was moved by, x to the right and y down.

**Sign.** The guide only says "like the motion vectors", which can be read in two ways. NVIDIA's own renderer Donut (**outside**, MIT license, `src/engine/View.cpp` and
`src/render/DLSS-VK.cpp`) moves the *picture* by the offset, x to the right and y down, and passes the same numbers. For us:

```text
viewport.x += jx      viewport.y += jy      Jitter.Offset = (jx, jy)
```

`viewport.y` is the lower edge in our flipped viewport. Adding to it moves the picture down, so it needs no change of sign. **Prove it with the test in section 10 before
looking at the game.**

- Take the number `n + 1` of the sequence, minus 0.5. Number 0 is (0, 0) and would give the corner.
- Advance once for each frame that is evaluated, not with time.
- Everything in the picture that DLAA gets has the same jitter, and nothing after the point has any (`DlaaDrawInfo::isJittered`).
- No jitter while DLAA does not work, or after an evaluation has failed.

### Level of detail of textures

The guide recommends the bias of the native picture, plus the logarithm of the scale, **minus 1**, plus a small correction. With a scale of 1 the logarithm is 0. So it is -1 for DLAA, and
0 is the upper limit it gives for textures that flicker.

Our samplers have:

```text
game's bias + d3d9.samplerLodBias + (-0.25 from 8x anisotropy on, NVIDIA only)
```

- The -0.25 makes our mips the same as those of Microsoft's Direct3D 9. It is a part of the native picture, so **the bias for DLAA is added to it and does not replace it**.
- New option `d3d9.dlaaLodBias`, **-0.5 for the first trial** (proposal, halfway). The guide's -1 and 0 are the ends of the range to look at. The game uses `texkill` for nearly all
  materials, and sharper alpha flickers more.
- Only for draws with jitter. Not for the interface, which has its own -0.75, nor for shadow maps. `makeSamplerKey()` already has such an exception for `R32F` targets.
- Depth prepass and base pass need the same bias, or they cut out different pixels.
- Read it with `readLodBias()`, which limits it to -2 to 1 like the others.

## 8. Depth

| | NGX | The game |
| --- | --- | --- |
| Near, far | 0, 1, or the reverse with a flag | 0, 1 |
| Format | one channel, or any depth-stencil format, `D24S8` too | `D24S8`, single-sampled with stage 0 |
| Range | - | world 0 to 0.8, sky 0.8 to 1 |
| Content | what the color shows | world and sky scene. Transparent objects write none |

**Measured 2026-12-28:** NGX takes `D24S8` with a view of the depth, and gives the same picture as with `R32F`. The copy is not needed for it.

**Proposal: give NGX a copy as `R32F`,** written by the shader that calculates the vectors, which reads the depth anyway. It avoids three questions: which aspect a view and a barrier
inside of NGX have to name for `D24S8`, the layout of an image with depth and stencil, and the game's image getting new memory. It costs 20 MB at 3440x1440.

Start with the values unchanged. They rise from near to far in both parts, but a jump of the camera sits at 0.8. Whether that hurts at the edge of the sky can only be seen. If it does,
the shader is the place to change the values.

## 9. DLL, presets, log, failures

### Where the DLL comes from

**Measured** order of the runtime for `nvngx_dlss.dll`:

1. its own folder of downloaded versions, `C:\ProgramData\NVIDIA\NGX\models`;
2. our list of folders, `PathListInfo`;
3. the folder of the program is searched by default, according to the SDK. Its place in the order was not tested.

- The driver has **no DLSS for anti-aliasing of its own**. Driver 621.47 brings `_nvngx.dll` (the runtime), `nvngx_dlssg.dll` and `nvngx_dlssd.dll`. Without a DLL from the user
  `SuperSampling.Available` was 0. So the user has to bring one, as planned.
- Our list: the folder in `d3d9.dlaaPath`, if set, then the folder of our `d3d9.dll`. A relative path counts from the program's folder.
- Look for the file ourselves first, before step 1. If it is missing in all of them, write where we looked, and **do not call NGX at all**. This saves 1.8 s and the updater. The downloaded
  versions are left out by that on purpose.
- Tell the user to copy only `nvngx_dlss.dll`. The runtime also loads `nvngx_dlssg.dll` and `nvngx_dlssd.dll` from the same folder.
- Its signature has to be intact, or the runtime does not load it.
- A downloaded version may win over the user's. Write the path that the runtime reports to our log.

For local tests, in the ignored checkout:

| File | Version | |
| --- | --- | --- |
| `NVIDIADLSS/lib/Windows_x86_64/rel/nvngx_dlss.dll` | 310.9.16 | release, signature valid. Loaded by the probe |
| `NVIDIADLSS/lib/Windows_x86_64/dev/nvngx_dlss.dll` | 310.9.16 | draws a watermark. Has views of all inputs (Ctrl+Alt+F12) and changes the sign of the jitter (Ctrl+Alt+F9). Never distribute it |

### Presets

| | For DLAA |
| --- | --- |
| Default | **K**, may change with an update |
| J | like K, less ghosting, more flicker |
| K | a transformer model, recommended |
| L, M | defaults of the two fastest upscaling modes. L is sharper and more expensive, M lies between |
| E, F | outdated |
| A to D | removed |
| G, H, I, N, O | reserved, act like the default |

The guide's table for an RTX 4080 has preset K at about 0.9 ms for 2560x1440 and 2.0 ms for 3840x2160, with 144 and 307 MB. Those times are for an input of a quarter of the size, so **DLAA
will take longer**. **Measured 2026-12-28 at 3440x1440:** J and K 1.0 ms and 189 MiB, L 4.4 ms and 637 MiB, M 3.5 ms and 657 MiB.

### Options

| Option | Default | |
| --- | --- | --- |
| `d3d9.dlaa` | `Auto` since 2027-01-01, `False` before | on if `nvngx_dlss.dll` is there; see `docs/DLAA_HANDOFF.md`, "The DLL turns DLAA on" |
| `swvk.ngxPath` | empty | folder of `nvngx_dlss.dll` (was `d3d9.dlaaPath` in the proposal) |
| `swvk.dlaaPreset` | `default` | The model of the game's anti-aliasing setting. `J`, `K`, `L`, `M` for the same one at every setting but "Off". Anything else is the default, with a warning |
| `d3d9.dlaaLodBias` | `-0.5` | see section 7 |

Presets E and F are left out because they are going away.

### Log

- `LoggingCallback` to our `Logger`, with `DisableOtherLoggingSinks`. **Measured:** then no file is written to the data folder.
- The runtime writes about 200 lines during `Init`. Pass them on as debug messages only. Our own lines: one with the DLL, its version, size and preset if it works, one with the reason if not.
- `InApplicationDataPath` must be writable, or NGX may fail without a word. Use `%LOCALAPPDATA%\swvk\ngx`, next to the shader cache, and create it before.

### Failures

Each is logged once, without a dialog. "MSAA" is the path without DLAA.

| What | How it shows | What we do |
| --- | --- | --- |
| Built without the SDK | `dlaa_ngx_none.cxx` | MSAA |
| No NVIDIA GPU, or not their driver | vendor and `VK_DRIVER_ID_NVIDIA_PROPRIETARY`, before any call of NGX | MSAA |
| DLL not found by us | our own search | MSAA, NGX is not started |
| DLL not found by NGX | `GetFeatureRequirements` returns `FAIL_NotImplemented`; after `Init`, `SuperSampling.Available` = 0 and `FeatureInitResult` = `FAIL_FeatureNotFound` (**measured**) | MSAA |
| GPU or Windows too old | `FeatureSupported` with `AdapterUnsupported` or `OSVersionBelowMinimumSupported` | MSAA |
| Driver too old | `DriverVersionUnsupported`, `SuperSampling.NeedsUpdatedDriver`, or `FAIL_OutOfDate` | MSAA, log the version that is needed |
| Extension missing or unknown | compared with the driver's and our list | MSAA, device without them |
| Device creation fails with them | safe mode | MSAA |
| `Init` fails | `FAIL_FeatureNotSupported`, `FAIL_PlatformError`, `FAIL_InvalidParameter` (project ID), `FAIL_UnableToWriteToAppDataPath` | MSAA |
| Extensions not enabled | `Init` succeeds, `Available` = 0, `FeatureInitResult` = `FAIL_PlatformError` (**measured**) | MSAA, a mistake of ours |
| Refused by NVIDIA | `FeatureInitResult`, `FAIL_Denied` | MSAA. Do not work around it |
| Feature cannot be created | `FAIL_UnableToInitializeFeature`, `FAIL_OutOfGPUMemory`, `FAIL_InvalidParameter`, `FAIL_UnsupportedParameter` | MSAA until the next `Reset`, then try again |
| Back buffer below 64x32 | our own check | MSAA |
| Evaluation fails | `FAIL_InvalidParameter`, `FAIL_MissingInput`, `FAIL_UnsupportedInputFormat`, `FAIL_UnsupportedFormat`, `FAIL_RWFlagMissing`, `FAIL_NotInitialized` | Leave `T4` as it is, stop jitter and evaluation. The surfaces already have one sample, so **there is no anti-aliasing until the next `Reset`**. Say so in the log |
| Black picture without an error | wrong usage flags, says the guide | the test in section 10 |
| Release or shutdown fails | any result | log, go on |

After `Reset`, everything from the creation on is tried again, but not `Init`, unless it was never tried.

## 10. Tests without the game

### `real_d3d9_ngx_test`

On our real device from `<support/real_vulkan.hxx>`, 256x128, no window. **Exit code 77** without the SDK, the DLL, an NVIDIA device, or the environment variable `SWVK_TEST_NGX=1`. The variable is there
because each run starts the updater.

1. Query, initialise, read the capabilities, create, evaluate, release, shut down. Each result is a success.
2. **It writes something:** a constant color comes back within 2/255, not black. The alpha of the game's image is unchanged.
3. **State:** a draw before and one after the evaluation give the same pixels as without it, in all three descriptor models.
4. **Sign of the jitter:** a slanted edge and thin lines, calculated for each pixel with the offset of the frame, 64 frames, no motion. Compare with the same picture from 64 samples for each
   pixel. Do it for all four combinations of signs. The right one has the smallest error, by a clear margin.
5. **Direction of the vectors:** the same pattern moves 3.5 pixels per frame to the right, and in a second run down. Compare the right, the reversed and no vectors.
6. **Reset:** change to another picture with `Reset` = 1. Nothing of the old one is left.
7. Change the size, twice. Create the device a second time in the same process.
8. A folder without the DLL: the reason is in the log, and nothing fails.

The rule for these tests is that any message of the validation layer is an error. NGX may cause some of its own. If so, report them before a filter is added.

### Vectors, without NGX

The check from the feasibility study, for a replay of the trace: take the previous frame's picture at `pixel + vector` with a linear filter, and compare it with the current one.

- Without jitter, so that both have the same samples. Leave out pixels that were covered or outside before: the depth, moved the same way, must fit.
- Expected: a median difference of about 0 on static surfaces. As a control, reversed vectors and none must be clearly worse in frames with movement.
- Separately for depths below and above 0.8, which tests the choice of the camera.
- A synthetic scene with known matrices comes first. It gives the exact vector for each pixel.

### In the game, by the owner

Turn, walk, stand still, a cut, the map, the character screen, `Alt+Tab`, another resolution. First with the `dev` DLL and its view of the vectors.

## 11. License: decisions for the owner

**This is a reading by a program, not legal advice.** The text is `NVIDIADLSS/LICENSE.txt`, version of 14 March 2024. Numbers in brackets are its sections, S is the supplement.

Our repository has the zlib license. It does not ask for source code, so linking does not by itself put the SDK under an open source license (4e). `LICENSE` has to say that it does not cover NVIDIA's part.
The first line of `CMakeLists.txt`, `docs/PORT_HANDOFF.md` and `docs/DLAA_FEASIBILITY.md` still call the project MIT.

| | Decision | What the text wants | Proposal |
| --- | --- | --- | --- |
| 1 | **Does the public `d3d9.dll` have DLAA in it?** | Linked code may be distributed as object code in an application with its own function (1c, 2a), under terms that protect NVIDIA as much as theirs (2c) | Not at first. `release.yml` has no SDK, so its builds have none without any change. Users who want DLAA build it themselves with their own SDK |
| 2 | If yes: which terms for the binary? | see 1 | A notice for the binary, separate from the zlib text |
| 3 | If yes: credits and marks | Name the SDK and show NVIDIA's marks in splash screen, about box and credits (S 7.1b). Samples go to NVIDIA two weeks before, and no answer means no (S 7.2c) | Ask NVIDIA what fits a DLL without a screen of its own. README and log are what we have |
| 4 | Notify NVIDIA? | Before a commercial release, which includes a plug-in for a commercial application (S 4) | Our release is free, but the game is commercial. Ask, or notify anyway |
| 5 | Naming NVIDIA on the project page | Only with their approval (S 7.1a), never as if they supported it (4c) | Keep to facts: "needs an NVIDIA RTX GPU and your own `nvngx_dlss.dll`" |
| 6 | Symbols | The published `d3d9.pdb` would describe NVIDIA's linked code too | No public symbols for a build with DLAA |
| 7 | NVIDIA only | The SDK is for systems with NVIDIA GPUs (S 1) | Done by the check before the first call |
| 8 | Cloud gaming | Only with NVIDIA's vGPU software (S 3) | Nothing to do, but know it |
| 9 | Updates | The user agrees to them by using it (S 6.1). NVIDIA may turn off an integration with bad defects (S 6.2) | Say in the README that NVIDIA's updater runs |
| 10 | Where the user gets the DLL | We do not ship it, so the duties for shipping it are not ours. The guide calls the `dev` DLL not for release | Point to NVIDIA's own repository. Do not offer a download, nor a script that fetches it |
| 11 | Indemnity and liability | Whoever uses the SDK answers for use outside of the license (4g) | The owner should read 4, 11 and 12 before a release with DLAA |

A second DLL (section 1) moves these duties to that DLL. It does not remove them.

### Owner's decisions (2026-12-28)

- **DLAA is linked into the public `d3d9.dll`** (decision 1: yes), and the SDK's terms are accepted for that binary. No second DLL.
- **The user supplies `nvngx_dlss.dll`.** We never ship it and offer no download of it.
- **Credit NVIDIA and show their marks as they specify** (decision 3). How that looks for a DLL without a screen of its own is still to be
  worked out before the first release with DLAA; the table above notes that the text asks for NVIDIA's approval of it (S 7.1, S 7.2c).
- **No notification to NVIDIA** (decision 4): the owner's position is that a free open source project is not a commercial release because
  the game it loads into is commercial. The table above reads S 4 differently; the decision is the owner's.
- **NVIDIA only** is accepted as given.
- Still to decide before that release: symbols for a build with DLAA (6), the README text (5, 9, 10), the notice for the binary (2).
- The owner has read the license and takes this use to be the one it is written for (2026-12-28). The one thing to keep to: the SDK must
  never come under an open source license (4e), so **our repository only links to NVIDIA's repository**. `NVIDIADLSS` is a git submodule
  of `https://github.com/NVIDIA/DLSS` at `v310.9.16` (9981c635); no file of the SDK is ever copied into a tracked file. `LICENSE` says that
  our licenses do not cover it.
- The notice "This software contains source code provided by NVIDIA Corporation." is in `LICENSE` and `README.md` (owner, 2026-12-28).
  It also goes at the top of every source file of ours that is derived from NVIDIA's sample or helper source, and into the notes of every
  release whose binary is built with the SDK.
- For the build this means: both workflows already check out submodules, so `release.yml` has the SDK once `cmake/SwvkNgx.cmake` is
  included. The Streamline checkout is not used and stays a local, ignored folder.

For questions the license names `nvidia-rtx-license-questions@nvidia.com`. Points 1 to 4 fit into one mail.

## 12. Order of work

1. The CMake lines, `dlaa_ngx.hxx`, the stand-in, options.
2. Backend: extensions, access to the command buffer, binding of heaps and descriptor buffers.
3. `dlaa_ngx.cxx` and parts 1 to 3 of the test.
4. Parts 4 and 5: signs. **Not later than this**, everything after depends on them.
5. The compute shader for vectors and depth, with the check that needs no NGX.
6. The copy back to `T4`, "DLAA works" as the condition for stage 0, fallbacks.
7. A replay of the trace, then the owner in the game.

## 13. Open questions

**Answered 2026-12-28:** layouts (`GENERAL`, no transitions of ours); the same command buffer (yes); queues (never used); descriptor state (NGX binds nothing, but needs heaps out of the way); the sign of the jitter; messages of the validation layer (none, but one of NGX with
synchronization validation and the presets L and M); time and memory. The rest is open.

**The SDK does not say:**

- which Vulkan layouts it expects by name, and which barriers it records itself;
- whether a feature may be evaluated in the command buffer that created it;
- whether creation, release or shutdown use a queue;
- which descriptor state it leaves behind with `VK_EXT_descriptor_heap`;
- how to turn the updater off, and which call starts it;
- the sign of the jitter without doubt, and the bases of the Halton sequence.

**To be tested:**

- Does it work inside `swtor.exe`? The runtime looks up profiles by the name of the program.
- Does a downloaded DLSS win over a newer one from the user?
- Messages of the validation layer that NGX causes.
- Time and memory at 3440x1440. How long the creation takes, since it happens in every `Reset` with a new size.
- The depth range with the step at 0.8.
- The best bias for textures, and 8, 16 or 32 positions of the jitter.
- Particles, now that the mask is no longer an option.

**For NVIDIA:** points 1 to 4 of section 11, and whether they want to assign an application ID.
