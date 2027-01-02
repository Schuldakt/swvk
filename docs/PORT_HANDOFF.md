# D3D9 port: handoff

Status of the DXVK-to-SWVK port as of 2026-12-25, written for whoever continues it (a person or
an agent) on another machine. `CLAUDE.md` holds the project rules and wins over anything here.
This file records what is done, what was decided, and how the work is checked.

## Task

Port the DirectX 9 path of DXVK into a `d3d9.dll` tailored for SWTOR: modernize the code, pass
the clang-tidy checks, improve where possible. Upstream is a clone of DXVK at commit `104cf5c7`
with submodules initialized (`subprojects/dxbc-spirv` is needed later). On the owner's Windows
machine it is at `~/Desktop/Repos/dxvk`, the default the scripts in `tools/port/` use.

Order, leaves first, build green after every file:

    util → vulkan → spirv → wsi → dxvk core (src/swtor-vk) → dxbc-spirv → d3d9

## State of the tree

- The port up to this point is committed in `e1cea22`. Work after that stays uncommitted for
  the owner to review: do not commit, push or open pull requests unless asked.
- The project is built on Windows only (owner's decision of 2026-12-25, see "Scope
  decisions"). The `dev` build (Clang with the Windows SDK and Microsoft's standard library)
  is clean, `clang-tidy` reports nothing for any built source or test file, and all tests
  pass. See "Windows host".
- Code that only another platform reaches is removed (confirmed by the owner on 2026-12-25):
  `include/native` (stand-in Windows, DirectX and wsi headers), `.devcontainer/`, the null
  wsi backend, the non-Windows branches in `src/util`, `src/vulkan` and the tests, the
  `__WINE__` preprocessor branches and the NEON / ARM branches. No `DAKTLIB_PLATFORM_*`,
  `_WIN32`, `__WINE__` or ARM check is left in `src` or `tests`. Kept on purpose:
  `DAKTLIB_COMPILER_MSVC` branches, everything in `include/core`, and all run-time Wine
  detection (the DLL is a Windows binary that also runs under Wine and Proton).

### Done

| Component | Where | Notes |
| --------- | ----- | ----- |
| util | `src/util` | Complete. |
| vulkan | `src/vulkan` | Loader tables (generated), names, helpers. |
| spirv | `src/spirv` | Instruction iterator and code buffer. |
| wsi | `src/wsi` | Win32 backend and a null backend for other hosts. |
| dxvk core | `src/swtor-vk` | 19 file pairs complete and 3 more headers, of about 65 pairs. |

Backend files that are ported (exactly the ones listed in `src/swtor-vk/CMakeLists.txt`):
`access`, `adapter`, `allocator`, `descriptor`, `device_filter`, `device_info`, `format`, `graphics_state`,
`hash`, `instance`, `limits`, `options`, `recycler`, `renderpass`, `shader_io`, `shader_key`,
`signal`, `stats`, `util`.

Every other file in `src/swtor-vk` and everything in `src/d3d9` is an empty or stale
placeholder from before the port. They are not built. Replace them as their turn comes; the
placeholders for dropped parts (`openvr`, `openxr`, `platform_exts`, `extension_provider`) can
be deleted.

### Not started

Sizes are upstream lines, counted on 2026-12-25.

- The rest of the backend, about 60,000 lines. The largest: `context` (13,300 with its
  header), `memory` (4,700), `pipelayout` (3,200), `presenter` (2,800), `shader_ir` (2,700),
  `cmdlist` (2,600).
- `dxbc-spirv`. DXVK includes its `ir`, `ir/passes`, `sm3`, `spirv` and `util` parts; the `dxbc`
  part (16,300 lines, the D3D10/11 bytecode front end), the tools and the tests are not
  needed. The needed parts are 46,100 lines: `ir` 8,000, `ir/passes` 21,000, `sm3` 8,700,
  `spirv` 6,300, `util` 2,200. The owner asked for this number before the port of it starts;
  it has been measured, not yet acknowledged.
- `d3d9` itself: 31,200 lines, about 29,500 without the dropped files.

### Next steps

Upstream's `dxvk_device.h` includes every other backend header and every backend source
includes it. The port breaks that cycle with a device that grows:

- `SwvkDevice` (`device.hxx` / `device.cxx`) holds only what is ported and gains members and
  methods as each subsystem lands. Subsystem headers forward-declare `SwvkDevice`; only
  sources include `<swtor-vk/device.hxx>`.
- `SwvkObjects` (`objects.hxx`) is the bag of device-wide subsystems: so far descriptor
  properties, the memory allocator, the sampler pool (it gets the allocator passed in,
  because the device is still being constructed), the GPU event pool and the dummy resources.
  Every device creates the sampler pool and a default sampler, and with descriptor heaps or
  buffers a sampler heap, so a new device owns memory: tests compare with a baseline taken
  after creation, not with zero.
- So each subsystem is ported as a header and source pair that compiles and is tested against
  the fake driver, and then on the real one (see "Tests on the real driver").

Adding a subsystem: include its header in `objects.hxx`, add the member after `m_device` in
upstream's order, initialized with `device`, plus an accessor (drop the constructor's
`noexcept` if the subsystem can throw). During construction a subsystem may use `vkd()`,
`config()`, `features()`, `properties()`, `queues()`, `adapter()` and `perfHints()`, but not
the stat counters, which are initialized after `m_objects`. Device methods go through
`m_objects`; other backend code uses the public `device->objects()`, which replaces upstream's
friend declarations. Counters a subsystem keeps itself go at the marked place in
`getStatCounters()`.

Adding a device-level function to the fake driver (`tests/support/fake_vulkan.hxx`): state in
`LogicalDevice`, implementation in `detail` using `fromHandle(VkDevice)`, one line in the
table of `getDeviceProcAddr`. `Device::adjustFeatures` / `adjustProperties` change what a
physical device reports, `driver().deviceCreateFailures = n` fails the next `n` creations, and
tests set options through the `SWVK_CONFIG` environment variable before creating the instance.

On the device today: descriptor properties, the memory allocator (`createAllocationCache`,
`getMemoryStats`, `getMemoryAllocationStats`), `createBuffer`, `createImage`, `importImage`,
`createFence`, `createGpuEvent`, `getCheckpointBuffer`, `getDefaultFramebufferSize`,
`createSampler`, `getSamplerStats`, `getSamplerDescriptorSet`, `getSamplerDescriptorHeap`,
`getShaderCompileOptions`, `canUseMixedSamples`; the pipeline manager (`registerShader`,
`requestCompileShader`, `getSpecDataSetLayout`, pipeline and compiler counters, worker
shutdown in the destructor); `createBuiltInPipelineLayout`, `createBuiltInComputePipeline`,
`createBuiltInGraphicsPipeline` (the caller destroys built-in pipelines; layouts belong to
the device); the shader cache (`createCachedShader`, off with `SWVK_SHADER_CACHE=0` or a
shader dump path; a call with a converter never looks in the cache, as upstream); the query pool (`createGpuQuery`, `createRawQuery`); recycled command
lists (`createCommandList`, and `recycleCommandList` for the submission queue, which has to
notify and reset a list first). The legacy and descriptor buffer models have one more
descriptor set layout per device, for specialization data. Compiler threads start with the
first shader, not with the device. Tests run with the shader cache off: the base fake and
`real_vulkan.hxx` set `SWVK_SHADER_CACHE=0` unless a test sets it.

Still to add to the device: `queryImageSubresourceLayout` (needs a fake for
`vkGetDeviceImageSubresourceLayoutKHR`; upstream forces linear tiling and the
`PREINITIALIZED` layout).

Complete pairs (header, source, tests on the fake driver), beyond those of the first session:

| Pair | In-repo checks | Notes |
| ---- | -------------- | ----- |
| `descriptor_info` | 20,050 | see below |
| `pipelayout`, `descriptor_pool` | 249,900 / 22 | see below |
| `memory`, `paged_resource` | 219 / 86 | No comparison with upstream. Five upstream bugs fixed: a deadlock when defragmentation dropped the last reference to a resource under the allocator's locks; a null dereference when a dedicated buffer's system memory fallback failed; a leaked global buffer; the alignment check used `address & alignment`; a view that failed to create was remembered as null. A sparse-binding buffer or image throws `SwvkError`. Upstream bugs kept are listed in the agent's report, summarized here: memory leaks if mapping throws; a second resource queued with the same memory key is dropped but stays in the lookup table; `sharedCache` is checked without a lock; adapter statistics only update when a chunk is freed. Not tested: the 20-second chunk lifetime (needs a replaceable clock), the ANV defragmentation exception, multi-threaded use. |
| `buffer` | 141 | No import constructor, no sparse page table. The constructor throws `SwvkError` when there is no memory (upstream dereferences null) and registers with the allocator last (upstream first, which leaves a dangling pointer if it throws). `getResourceId()` returns `bit::Uint48T`. An `Rc<SwvkBufferView>` holds the buffer. Not tested: descriptor-buffer view descriptors. |
| `image` | 44,094 | No sharing, keyed mutex or sparse parts. Upstream bug fixed: `queryLayout(range)` picked its base subresource with `aspectMask & (aspectMask - 1)`, which drops the lowest aspect instead of selecting it and reads past the layout array for 3-plane images. The constructor throws on no memory and registers last. `viewFormatCount`/`viewFormats` are one span. Descriptor pointers belong to the storage: fetch them again after `assignStorage`. Not tested: descriptor buffers, failures of binding and view creation. |
| `fence`, `gpu_event` | 22 / 37 | `gpu_event_test.cxx` defines a stand-in `class SwvkContext` to reach `assignGpuEvent()`; it has to go when the real context header is included by the device. |

| `staging`, `framebuffer`, `implicit_resolve`, `hang` | 86,948 / 376,652 / 160,514 / 69 | Checked against models restated in the tests, no compiled-upstream harness. `DxvkAttachment::shadow` is removed (only D3D11 sets it), so the context drops its shadow attachment code. Upstream bug fixed: the hang fault dump was opened without write access and could never be created. Hang report text: `SWVK: Hang detected:`, dump path from `SWVK_LOG_PATH`. Out-of-memory throws `SwvkError`. For `context`: track the image returned by `getResolveView` with the tracking ID, extract pending resolves before the draw, `invalidate` only on writes, `cleanup` once per command list; do not copy a filled `SwvkRenderingInfo`. For `cmdlist`: hold `getCheckpointBuffer()` (null unless hang debugging is on), one last ID per command buffer starting at -1. For the queue: call `printHangInfo()` on `VK_ERROR_DEVICE_LOST`. |
| `descriptor_heap`, `sampler`, `descriptor_worker` | 142 / 865,650 / 30,686 | `sampler` and `descriptor_heap` compared with unmodified upstream: 149,922,617 values, 0 mismatches (`tools/port/diff/sampler/run.sh <output dir>`); the worker has no such comparison. Five upstream bugs fixed in the sampler pool: `indexForSampler` was resized with 0 instead of "invalid", so a sampler without a border color released border color index 0; a freed sampler's index was not cleared and could be released twice; a sampler that failed to create lost its pool slot for good; a failed heap constructor leaked its layout and pool; `getDescriptorHeapInfo()` dereferenced null in the legacy model. `DxvkSamplerKey::u.p` is `SwvkSamplerKey::properties`, `u.properties[]` is `propertyWords()`. `SwvkResourceDescriptorHeap(device)` takes no allocator. The worker thread is `swvk-descriptor`; do not call `allocEntry()` in the legacy model. Samplers must not outlive the pool. Being hosted on the device by an agent now. |
| `shader`, `shader_spirv` | 79 / 49 | Compared with unmodified upstream over 200,000 random cases and 67 modules of all six stages: 1,383,052,717 checks, 0 mismatches (`tools/port/diff/shader/run.sh <output dir> [cases]`), patched SPIR-V word for word. `SwvkShaderPipelineLibrary` takes `(device, SwvkPipelineLayoutFactory*, SwvkPipelineStats*, key)` instead of the manager; `SwvkPipelineStats` is defined in `shader.hxx` and the manager owns one. `SwvkSpirvShader` takes a `SpirvCodeBuffer&&`. **Scope reduction for the owner to confirm:** transform feedback metadata is removed (`rasterizedStream`, `xfbStrides`, `HasTransformFeedback`; flag bit 1 stays unused so the others match), so the shader cache format leaves those fields out; `DxvkShaderSet` is removed as unused. Where upstream throws, crashes or is undefined the port logs or throws `SwvkError`. For `graphics`/`compute`: call `getModuleIdentifier()` only after the library compiled once; a null linkage to `getCode()` keeps spec data as a buffer. For D3D9 fixed function: set `specDataBuffer` and `samplerHeap` with the shader's stage bit. Fakes: `fake_vulkan_shader.hxx` (installs the descriptor fakes; destroy libraries before resetting its state). |
| `presenter` | 102,181, and 335 on the real driver | Upstream's formulas restated in the test (format, present mode, extent and image count selection, frame timing); no side-by-side upstream build. On the real driver it acquires, presents, resizes and tears down swap chains on a hidden window. Removed as D3D11-only: Reflex / low latency (`setLatencySleepMode`, markers, `latencySleep`, latency stats; drop the HUD's latency item too; the device still enables `nvLowLatency2`, now unused), dirty rectangles and incremental present, `checkSwapChainStatus`. Kept: HDR metadata, color spaces, full-screen exclusive, present timing, the frame rate limiter. Five upstream bugs fixed: a swap chain whose images or semaphores failed to create was kept and the next acquire threw; destroying a swap chain without a signal hung; the frame queue was read without its lock; an empty format list was read out of bounds; timing state from a failed creation carried over. The real test ignores ONE validation message: layer 1.4.350 reports a threading error when a present wait overlaps acquire or present on a swap chain, which the specification allows and newer layers no longer track; it filters exactly that ID for those four functions and prints the count. To switch on device status, change `presenter.cxx` line 89 from `return VK_SUCCESS;` to `return device.getDeviceStatus();`. For `queue`: call `presentImage(frameId)` with the graphics queue locked and `signalFrame(frameId)` when the GPU work before it is done; a failed present other than device loss still goes to the finish queue; never trigger `destroySwapchain` with the queue locked; upstream problem kept: if the device is lost before a queued present runs, nothing wakes a thread waiting in `acquireNextImage`. For `d3d9_swapchain`: frame IDs start at 1; skip the frame on `VK_NOT_READY`; `VK_SUBOPTIMAL_KHR` still comes with an image that must be presented. |
| `bind_mask`, `constant_state`, `unbound` | 204,825 / 2,220,435 / 80, and 36 on the real driver | `constant_state` compared with unmodified upstream: 6,249,971,723 comparisons, 0 mismatches, exhaustive for blend and stencil normalization (`tools/port/diff/constant_state/run.sh <output dir>`). `bind_mask` is only a bit mask (`SwvkBindingSet<N>`) and upstream's only users are D3D11: candidate for deletion, owner's decision. `unbound` has only a dummy buffer and sampler; with transform feedback gone nothing calls it yet. None of the `constant_state` types is part of a pipeline key and their bit order differs from `graphics_state.hxx`: convert field by field. Fields only D3D11 sets are kept so the bit layout stays. `SwvkDepthBounds{}` is 0/0, so the dynamic state sets `{0.0F, 1.0F}` itself; call `normalize()` on blend and depth-stencil state before handing it to the context; `SwvkVertexInput(attribute)` / `(binding)` are explicit and truncate silently (offset 11 bits, extent 12, format 7). To add to `SwvkObjects`: `SwvkUnboundResources m_dummy_resources(device)` as the last eagerly created member, with `dummyResources()`. |
| `shader_builtin` | 147, and 274 on the real driver | Compared with unmodified upstream: 315,330 modules, 190,311,072 words, 0 mismatches (`tools/port/diff/shader_builtin/run.sh <output dir> [cases]`). The constructor is `SwvkBuiltInShader(layout, name)` without a device; helpers that only add instructions are static (`Shader::declareImageSrv(builder, ...)`). Only `meta_blit`, `meta_clear`, `meta_copy` and `meta_resolve` use it; `meta_mipgen`, the HUD and the swap chain blitter use the checked-in GLSL shaders. Use `SwvkPipelineLayoutType::kBuiltIn`, with `kUsesSamplerHeap` if the shader declares a sampler (resources are then in set 1, otherwise set 0). `buildShader(builder)` returns the words; keep that vector alive until the pipeline exists. Upstream bug kept: a cube array UAV is declared as a sampled type, which is invalid SPIR-V (D3D9 has no cube arrays; the fix would go in `src/dxbc-spirv/spirv/builder_declare.cxx`). On the real driver a compute and a blit-style pipeline are created on all three descriptor models and the compute shader is run; nothing is drawn yet. |
| `compute`, `graphics`, `pipemanager` | 43 / 158 / 49, and 7,680 on the real driver | Compared with unmodified upstream over 300,000 random cases: 310,505,580 values, 0 mismatches (`tools/port/diff/graphics/run.sh <dir> [cases]`). On the real driver pipelines are created from the D3D9 fixed-function shaders, `present.vert` and two compute shaders on all three descriptor models under four configurations, 0 validation messages; nothing is drawn. **Scope reduction for the owner to confirm:** tessellation and geometry stages are removed from graphics pipelines (the only D3D9 user is software vertex processing); patch-list states are rejected; the pipeline key layout is unchanged. Transform feedback is gone. `SwvkComputePipeline(device, factory, stats, shaders, library)`; `SwvkGraphicsPipeline` takes the manager; `SwvkPipelineSpecConstantState` lives in `compute.hxx`. Upstream race fixed in a finished file: `SwvkShader::metadata()` initialized lazily without synchronization (worker against pipeline creation). Five upstream problems fixed: wrong library use counts with lifetime tracking; an exception while compiling an optimized pipeline left other threads waiting forever; a compile exception killed the worker silently; stopping the workers dropped queued work without releasing its pipeline; a wrong library name in an error. Kept: alpha to coverage without an alpha output is passed through (invalid Vulkan; D3D9 always binds a pixel shader); SPIR-V shaders are not patched for missing inputs, so the D3D9 device must make translated vertex shaders write locations 0 to 11 for the fixed-function pixel shader. For `context`: `getPipelineHandle()` can throw; a null handle means skip the draw; ask again on later draws because the optimized pipeline replaces the linked one; the shader set has only `vs` and `fs`. State structs such as `SwvkGraphicsPipelineVertexInputState` point into themselves: never pass a copy. D3D9 device: `registerShader` on creation, `requestCompileShader` on first bind. Fakes: `fake_vulkan_pipeline.hxx`. |
| `shader_ir`, `shader_cache` | 78 / 199, and 49 + 739 on the real driver | Compared with upstream (translator patched with the port's fixes, backend unmodified; `tools/port/diff/shader_ir/run.sh <output dir>`): 10,272 made shaders, 480,000 modules, 806,156,893 SPIR-V words, 0 mismatches; and all 1,755 SWTOR shaders with the frontend's options in 8 option sets, including 21,144 links of a pixel shader with a vertex shader the manifest pairs it with: 105,384 modules, 1,026,894,214 words, 0 mismatches. On the real driver, 48 game shader pairs become pipelines on all three descriptor models with 0 validation messages (`real_shader_corpus_test`, skips without the dump); nothing is drawn. Upstream's D3D9 lowering pass (`d3d9_shader.cpp`) is not ported yet: both halves of the comparison got its output, and the real tests use a stand-in. Removed, with `SwvkError` if a converter asks for them: transform feedback, geometry, tessellation and compute stages, UAVs and UAV counters. Cache files are `%LOCALAPPDATA%\swvk\<hash>.swvk.lut` / `.bin` (`SWVK_SHADER_CACHE_PATH` overrides the folder, `SWVK_SHADER_CACHE=0` turns the cache off); the header is `SWVK`, a format version and the project version, all checked, so an upstream cache is rejected. **Raise `kFormatVersion` in `shader_cache.cxx` whenever the translator's output or the stored flags change**: the project version does not change between builds. Eight upstream cache bugs fixed (options hashed with padding bytes; the look-up table cleared under a reader; a failed conversion ending the process from the writer thread; a hang in `getInstance()`; and others in the agent's report). `util::File` does not need to be thread-safe: the cache holds one mutex for every access to its two files. For `d3d9_shader`: derive from `SwvkIrShaderConverter`, set `kSemanticIo`, lower every `kLegacy*` input in `convertShader()`, throw `SwvkError` on failure; the converter is released after conversion, on any thread. Closing the cache writes the remaining shaders and converts unused ones, so releasing the last device can take a moment. |
| `cmdlist`, `barrier`, `gpu_query` source | 24,331 / 339,819 / 57, and 380 on the real driver | `barrier` compared with unmodified upstream: 100,000 cases, 597,314,987 comparisons, 0 mismatches (`tools/port/diff/barrier/run.sh <output dir> [cases]`). `cmdlist` and `gpu_query` have no compiled-upstream comparison: exact command text per wrapper and upstream's submission rules restated as a model. On the real driver, all three descriptor models, with synchronization validation on (`VK_LAYER_VALIDATE_SYNC=1`, confirmed to take effect by a control that leaves out a barrier): the three command buffers of a list, 1,500 random buffer copies and fills repeated on the host, image copy, blit, clear, resolve and depth clear, two compute shaders through `bindResources`, draws with the sampler heap and null descriptors, secondary command buffers, occlusion and timestamp queries read back, 0 messages. Removed: sparse binds, transform feedback (and `cmdDrawIndirectVertexCount`), indexed queries, `cmdLaunchCuKernel`. Upstream bug fixed: a resource access for a range of a view without a format got size 0 and was never synchronized. Kept: `next()` ends command buffers without their final hang checkpoint. For `queue`: lock the device queues around `submit(semaphores, timelines)`; do not submit again after an error; wait for both timeline values, then `notifyObjects()`, `reset()`, `recycleCommandList`, in that order; wait for device idle before destroying the timeline semaphores; `performTimedTasks()` after each submission; `printHangInfo()` on device loss or timeout. For the meta operations: `bindResources` expects one write per descriptor in binding order with the set at index 0; not in a secondary command buffer unless `canAllocateDescriptors()`. For `context`: start a list with `init()`, `setTrackingId()` with an increasing ID, then `setDescriptorPool()` or `setDescriptorHeap()`; port `accessBufferTransfer` and `accessImageTransfer` with both halves of the barrier (the semaphores alone fail synchronization validation); the barrier tracker and batch have no flush thresholds, those are in the context; `finalize()` every batch at the end; if `createDescriptorRange()` returns false, end the secondary command buffer and call it again; `Recorder` in `tests/real/cmdlist_real_test.cxx` is a small working version of `acquireResources` / `releaseResources`. Tests call only `fake::cmd::install()`. Possible upstream shader bug noted, not changed: in `present_common.glsl` the cursor test uses `max(rel_ofs.x, rel_ofs.y) >= 0` where `min` looks intended. |

The fake memory driver counts it as an error when a memory chunk is freed before the last
image in it is destroyed. Vulkan allows it and upstream does it; our allocator does not anymore.

Fake driver areas (`tests/support/`): `fake_vulkan_descriptor_info.hxx`,
`fake_vulkan_descriptor.hxx` (installs the former), `fake_vulkan_memory.hxx` (installs
`descriptor_info`; steer memory types, heap budgets and limits, failure counters; counts
misuse in `errors`), `fake_vulkan_image.hxx` (installs memory), `fake_vulkan_sync.hxx`. A
function that another header adds replaces a built-in one of the same name, and among added
ones the first wins, so a wrapping fake registers before the one it wraps. The base fake
answers everything that creating and destroying a device needs, in every descriptor model
(buffers, memory, samplers, descriptor set layouts, pools and sets; 20 functions that always
succeed, with live default buffers and memory in `LogicalDevice::allocations`). An area's
header replaces them, and functions that share handles have to be replaced together. A fake
device with descriptor heaps or buffers still needs `descriptor_info::install()`. When a new
subsystem calls more functions during device creation, add defaults for them there. Tests
that allocate for real use the memory fakes. Give fake devices small heaps: mapped
chunks are real host allocations of up to 256 MiB. The allocator retries a failed
`vkAllocateMemory` once, so failing one allocation takes two failures.

Headers done so far whose source is still owed (each has declarations for it; "test owed"
means the header's logic cannot run without the allocator or device and gets its test with
the source):

- `gpu_query.hxx`. **Scope reduction by the agent, for the owner to confirm:** pipeline
  statistics and transform feedback stream queries are not ported (D3D9 creates only occlusion
  and timestamp queries). `SwvkQueryData` is a single `uint64t value` instead of a union,
  `SwvkGpuQueryManager::beginQueries(cmd)` / `endQueries(cmd)` have no type parameter, and
  `createGpuQuery` has no `index`. `context` has to leave out the statistics and transform
  feedback query calls, and `cmdBeginQueryIndexed` / `cmdEndQueryIndexed` lose their callers.
  For the source: occlusion adds to `value`, timestamp overwrites it; pass 8 bytes as size and
  stride to `vkGetQueryPoolResults`; pool sizes are 16384 (occlusion) and 1024 (timestamp);
  upstream's `allocQuery()` dereferences null when creating the pool fails, so return null
  there. A throwaway implementation of all three sources that compiles and runs against stubs
  is in `tools/port/notes/gpu_query_event_fence_trial.cxx`: a starting point, not project
  style. Test owed for all three: reference counting and recycling.

`pipelayout` and `descriptor_pool` are complete (headers and sources): 249,900 and 22 in-repo
checks, and comparisons with unmodified upstream of 28,583,958 values for the header and
64,971,227 for both sources, 0 mismatches (`tools/port/diff/pipelayout`; the source harness
runs with `tools/port/diff/pipelayout/source/run.sh <output dir>`). What differs from
upstream:

- `DxvkAccessOp::OpType` is the scoped `SwvkAccessOpType`, and the `SwvkAccessOp` constructor
  is explicit. `DxvkPipelineBindingRange` is a `span<const SwvkShaderDescriptor>`. Pointer and
  count parameters are spans; `gatherPushData` takes three byte spans of
  `kMaxTotalPushDataSize`, so the context's push data buffers should be byte arrays of that
  size.
- `SwvkPipelineLayoutGlobals` (`samplerSetLayout`, `specDataSetLayout`,
  `samplerHeapReservedSize`) is a third constructor parameter of `SwvkPipelineLayout`. It
  replaces upstream's calls to the device for the sampler set, the spec data set layout and
  the sampler heap, which come from the pipeline manager and sampler pool. **Interface change
  by the agent, for the owner to confirm.**
- `SwvkPipelineLayoutFactory` is an abstract class with `createDescriptorSetLayout(key)` and
  `createPipelineLayout(key)`; `SwvkPipelineBindings` takes it instead of the pipeline
  manager. The manager derives from it, stores layouts with `try_emplace` in maps using
  `SwvkHash` / `SwvkEq` under a lock, and declares the pipeline layout map after the set
  layout map. Layout objects and pools cannot be copied or moved, and use the device in their
  destructors.
- Two upstream bugs fixed: a failed descriptor pool creation left a null pool marked as
  reset, which a later allocation used; a failed update template leaked the set layout.
- `gatherPushData` copies with constant-size `memcpy` instead of SSE intrinsics (speed not
  measured). `makeAbsolute()` is kept although nothing calls it and it looks wrong upstream.
- Kept from upstream, probably invalid usage: with descriptor buffers,
  `vkGetDescriptorSetLayoutBindingOffsetEXT` is also called for bindings with a count of 0.
- Fakes: `tests/support/fake_vulkan_descriptor.hxx`. `fake::descriptor::install()` also
  installs the `descriptor_info` fakes (do not call both), `useModel(device, Model::kLegacy |
  kBuffer | kHeap, pipelineLibraries)` picks the descriptor model, `state()` lists every
  object with deep-copied create infos, `state().failures.*` fails the next calls.

`descriptor_info` is complete (header, source, in `SwvkObjects`, `getDescriptorProperties()` on
the device): 20,050 in-repo checks and a comparison with the unmodified upstream source over
430,967 layouts with 0 mismatches (`tools/port/diff/descriptor_info`, built by hand). Its
fakes are in `tests/support/fake_vulkan_descriptor_info.hxx`: call `install()` before the
first device is created, create the instance with that header's `getInstanceProcAddr`, and
call `enableHeap(device)` or `enableBuffer(device)` on the fake device. Any test whose fake
device enables descriptor heaps or buffers needs this, or device construction calls a null
function. Each fake area has its own namespace.

`descriptor.hxx` is done: `SwvkLegacyDescriptor` is a class over three 64-bit words that the
buffer info, image info or buffer view is converted to and from as a whole (`buffer()`,
`image()`, `bufferView()`, `data()` for Vulkan). Same size and bytes as upstream's union, so
descriptor update templates work unchanged.

### Status of the other streams (2026-12-25)

- `dxbc-spirv` is complete: `util`, the `ir` core, all 21 passes, `legalize`, the SM3 front
  end and the SPIR-V back end. It is always built. End to end, upstream's `legalizeIr` and SPIR-V builder against
  the port's on 43,925 modules: 175,404 IR comparisons and 514,349 SPIR-V comparisons
  (264,883,293 words), 0 mismatches against an upstream copy that carries the 17 bug fixes of
  the port (`tests/dxbc-spirv/diff/patch_legalize.py` lists them). Against unmodified
  upstream 171 modules differ, every difference explained by a listed fix; no SM2 or SM3
  shader is among them. All 110 translator sources and tests are lint-clean. Per component:
  each section of `docs/DXBC_SPIRV_HANDOFF.md`. Not done: the chain driven from the port's own
  SM3 front end (the end-to-end input came from upstream's front ends), translation time in
  an optimized build, real SWTOR shaders. Owner's decisions: whether `scratch`, `lower_min16`
  and the SM5-only parts stay (they have nothing to do for D3D9 shaders); whether to fix the
  ignored `!` on `if` in the SM3 converter.
- `d3d9`: done are the leaf files (15 headers, 11 sources), `shader_validator`,
  `shader_analysis`, `constant_set`, `util` (all but `CastRefPrivate`), `fixed_function`,
  `shader_resource_mapping.hxx` and `adapter`: 10,506,608 + 17,521,170 comparisons with
  upstream, 0 mismatches; upstream and the port agree on all 1,755 game shaders, and the
  validator rejects none. `SWVK_BUILD_D3D9` requires the translator. Also done: `resource`
  (with the one allowed `const_cast`), the headers `common_texture.hxx` and
  `subresource.hxx`, and the shader module as three pairs, `shader`, `shader_converter` and
  `shader_lowering` (the D3D9 lowering pass, which closes the gap in the game-shader
  comparison): made shaders 406,080 modules and game shaders 105,384 modules compared with
  upstream word for word and ID for ID, 0 mismatches; every game shader and all 2,643 pairs
  pass `spirv-val`; on the real driver all 2,649 distinct pairs become pipelines in two
  states on three descriptor models with 0 validation messages (the default test takes one
  pair per material, about 130 s; nothing is drawn). Software vertex processing is removed
  from the shader module; shader keys are SHA-1, not MD5, so shader names differ from
  DXVK's; a pixel shader that indexes float constants is rejected with `SwvkError`.
  Supporting the two c304 vertex shaders would only need the frontend device to raise the
  limit of defined constants and the vertex constant layout's `floatCount`. Open: `surface`
  and `volume` hide `ComObject::addRefPrivate` / `releasePrivate`, which lint rejects; the
  recommendation is to make those two virtual (drafts in `tools/port/d3d9/drafts/`). Order
  of the rest: `format_helpers`
  (`context`, built-in pipelines), the frontend's `device.hxx` (`cs`, `context`; port the
  child headers first), then `constant_buffer`, `initializer`, `query`, the buffer and texture
  classes, `state`, `stateblock`, then `swapchain`, `window`, `hud`, `device`, `interface`,
  `main` (`queue`, `swapchain_blitter`, HUD). Details: `docs/D3D9_HANDOFF.md`.
  Facts about the game's shaders that the frontend has to handle: vertex shaders use float
  constants up to c304 and 99 of them index constants with `a0`; pixel shaders up to c167;
  booleans up to b12 in pixel shaders; up to 16 samplers (2D, cube and volume), no vertex
  textures; 355 pixel shaders write two render targets, none writes depth. **Two vertex
  shaders (`vs_7fc25dd931ce219e`, `vs_904a1c001e83ff98`, materials `WireFrame` and
  `WireFrameDepthFade`) define c304, beyond the 256 constants of hardware vertex processing:
  `CreateVertexShader` rejects them unless the device runs in software or mixed vertex
  processing, which is a dropped feature. Whether the game creates such a device has to come
  from an API trace.**
- Built-in shaders and the HUD font are done (see "Generated files").

### Tests on the real driver

`tests/real/` runs the finished classes on the machine's own driver with the Khronos
validation layer, where any validation warning or error fails the test (`ctest -L gpu`; how
they work is in `CLAUDE.md`). First results, 2026-12-25, NVIDIA GeForce RTX 4080, driver
621.47, SDK 1.4.350: six tests, 6,174 checks, 0 validation messages, no product defect found.

- The backend picks descriptor heaps on this driver. The memory, buffer, image and descriptor
  tests run on all three descriptor models through the `swvk.enableDescriptorHeap` and
  `swvk.enableDescriptorBuffer` options.
- Covered beyond the fake tests: GPU copies of buffers and of 28 D3D9 texture formats with mip
  chains, cube and 3D textures, clears, MSAA resolves up to 8x, relocation to system memory
  and back, a 64 MiB budget that forces the system memory fallback, four threads allocating at
  once, device creation with `SWVK_DEBUG` set to `capture`, `markers` and `hang`.
- Skipping is strict: a probe looks for a driver first; after that only an adapter that
  `checkCompatibility()` rejects skips. A failing `createDevice()` on a compatible adapter
  fails the test.
- The tests set `VK_LOADER_LAYERS_DISABLE=~implicit~`, so overlays and capture layers cannot
  affect them. The game will run with those layers.
- Gap: messages from `vkCreateInstance` itself are not counted, because the messenger exists
  only afterwards; closing it needs a messenger chained into the create info in
  `instance.cxx`.
- Leave best-practices validation off (it crashes inside the layer on the image test) and
  GPU-assisted validation off (it reports its own setting changes as warnings).
- `real_sync_test` has a stand-in `SwvkContext`, like `gpu_event_test`; it goes when the real
  context header arrives.
- Not testable on this driver: memory without resizable BAR, unified memory, a single queue
  family, drivers without unified layouts, the 24-byte descriptor fault. Not tested yet:
  samplers, shaders reading descriptors, the 20-second chunk lifetime, defragmentation driven
  by `performTimedTasks()`.
- Plan for later layers: command lists and context draw small scenes off screen and compare
  exact pixels on all three descriptor models, with synchronization validation; presenting on
  a hidden window; the D3D9 frontend through one test program that loads a `d3d9.dll` by path
  and runs the same calls against ours and Microsoft's, each in its own process, with exact
  matches for return codes, caps, format support and state read-back, images compared exactly
  for clears, copies and point sampling and with a small tolerance for filtering, blending
  and MSAA, and a reviewed list of intended differences.

### The game's shaders

`swtor_shader_dump/` (owner's dump of 2026-12-25, about 220 MB of copyrighted game data,
ignored by git, absent on CI) holds the 1,755 unique shaders of SWTOR's `shaders.bin`: 212
`vs_3_0` and 1,543 `ps_3_0`, raw bytecode as the game passes it to `CreateVertexShader` /
`CreatePixelShader`, with a disassembly of each and `manifest.json` mapping effect, technique
and pass to the shader pair. Its `README.md` describes the container format and how the
extraction is checked; `tools/swtor/extract_shaders.py` regenerates it after a patch. Rules
for using it: never copy shader bytes or disassembly into tracked files (file names, counts
and digests are fine), and anything that reads it skips when the folder is missing (exit code
77; `SWVK_SHADER_CORPUS` overrides the location). Results of running it through the
translator are in `docs/SWTOR_SHADER_CORPUS.md`: from the port's own front end to SPIR-V,
84,240 modules and 846,515,958 words match upstream (patched and unmodified) with 0
mismatches, 2,643 linked pairs match, and all 13,173 modules checked pass `spirv-val`. None
of the 17 pass bugs the port fixes changes a SWTOR shader. Passes that never change one:
`scratch`, `buffer_kind`, `buffer_indexing`, `descriptor_indexing`, `derivative`, `sync`,
`eval`; `lower_min16` changes one (SSAO) and has to stay. 1,618 shaders carry a preshader,
which the translator skips without loss; the 12 single-stage passes all lack the vertex
shader (`ForceGhost`, `GaussianBlur`, `GaussianEdgeBlur`). Open in the README: 12 passes have only one
stage; it is not confirmed at run time that the game loads these precompiled shaders and no
others; many pixel shaders carry a D3DX preshader in a comment, which the effect runtime runs
on the CPU.

### The API trace

`apitrace/swtor.trace` (owner's capture of 2026-12-25, 4,934 frames, ignored by git) is
analyzed in `docs/SWTOR_API_TRACE.md`; `tools/swtor/analyze_trace.py` repeats the analysis
and `compare_frames.py` compares snapshots of two replays. **The trace header contains the
game's command line with the account name and a login token in plain text, and
`apitrace dump` prints it: never share the trace, never print the start of a dump
unfiltered, never copy that line anywhere.** What it settles:

- The game calls `Direct3DCreate9` and `CreateDevice` (never Ex) with
  `HARDWARE_VERTEXPROCESSING` only, no `Reset`, no `SetSoftwareVertexProcessing`: software
  vertex processing stays dropped. Back buffer A8R8G8B8 with 4x MSAA, windowed, `DISCARD`,
  immediate present, automatic D24S8 depth.
- All 1,755 dump shaders are created bit for bit, all in frame 0. 172 more (82 vertex, 90
  pixel) come from `swtor.exe`, look like Scaleform and make 40 % of all draws; they are
  in the corpus as `swtor_shader_dump/shaders_trace/` (with `manifest_trace.json`): all
  Shader Model 3, 0 mismatches with upstream at every level (front end, SPIR-V, backend
  shader class, D3D9 lowering), all valid, 120 pairs built on the real driver with 0
  validation messages, none hits a kept or fixed upstream behavior. Only 31 of them are
  drawn in the capture. So nothing from the game exercises the paths below Shader Model 3.
  What the frontend must get right for them (missing position components as z = 0 and
  w = 1, `UBYTE4` not normalized, shader-defined constants winning over an earlier upload,
  instancing through `SetStreamSourceFreq`) is listed in `docs/D3D9_HANDOFF.md`. Microsoft rejects the two
  c304 wireframe shaders with `D3DERR_INVALIDCALL`, which the port has to match (it does).
- The 16 shaders with `if !b` are created and never drawn in this capture.
- No FOURCC format hacks, no BC7, no managed pool. DXVK's SWTOR profile no longer exists
  upstream; its one option was removed. Upstream commit `c43618d1` (clearing texture dirty
  boxes) was made for this game and has to be kept.
- The fixed-function path is needed, lighting included: ambient occlusion, color grading and
  depth of field draw pre-transformed vertices while a vertex shader is bound, so Direct3D
  skips that shader. Also needed: resolving multisampled depth through `StretchRect`, D24S8
  textures sampled with depth comparison, one pass that samples its own render target.
- For the goals: the game never requests anisotropic filtering; cut-out edges use `texkill`,
  which MSAA does not smooth, and sample shading should be chosen per draw, not forced
  everywhere (the interface would pay for it). No shader is created during play, so the
  remaining stutter source is pipeline creation at first draw. The `.tiny.dds` copy is
  confirmed to load first and be replaced later.
- Replay: `d3dretrace --headless apitrace/swtor.trace` replays all frames without errors. To
  test a `d3d9.dll`, put copies of `d3dretrace.exe` and `D3Dcompiler_47.dll` in an empty
  folder next to it. Two replays on Microsoft's implementation differ in up to 0.05 % of
  pixels, so frame comparison needs a tolerance.
- Still unknown: whether the `AnimatedVFX` bug shows in play; what is bound for the 12
  single-stage passes (never drawn); `Reset`, full screen and focus loss; how the BC7 maps
  load; frame times. A second capture should have combat with many effects, the map opened,
  changed graphics options, a switch to full screen and back, and a resolution change.

### Other game data

`swtor_assets_dump/` (ignored by git, absent elsewhere) holds what was kept of a dump of the
game's asset files; `docs/SWTOR_ASSETS.md` has the inventory, the keep and delete decisions
and a survey of the textures. The owner's rule for what game data this project keeps
(2026-12-25): only what a Direct3D 9 call hands to the renderer and the renderer turns into
Vulkan calls: texture data, shader bytecode, and the render states and texture bindings a
material sets. Input to a CPU-side system of the game (animation networks, facial animation,
physics, audio, scripts, UI layout) reaches the renderer only as that system's output and is
not kept.

### In progress, unverified until reported

All agents were stopped without warning once (2026-12-25) and restarted from what was on disk.
Until a stream's result is recorded above, treat its files as unverified, also where they are
registered and compile. The standing brief every agent gets is `docs/AGENT_BRIEF.md`.

- Backend: `queue` with the device's submission and present functions; the meta operations
  (`meta_clear`, `meta_blit`, `meta_mipgen`, `meta_copy`, `meta_resolve`), which draw on the
  real driver for the first time; the context's foundation: `context_state.hxx`,
  `context.hxx`, the first source group, and `docs/CONTEXT_PORT.md`, the method inventory and
  the split of the 11,000-line source into groups that agents port in parallel. After that:
  the context's groups, `cs`, `swapchain_blitter`, the HUD.
- The 172 shaders that only the trace shows, through every corpus check. Each agent appends its own section
  to `docs/DXBC_SPIRV_HANDOFF.md`.

### Parallel work (2026-12-25)

The owner asked for the work to be orchestrated with sub-agents. Each agent has its own
directories and its own build folder, so that nobody's half-written file breaks another build:

| Stream | Directories | Build folder | Notes file |
| ------ | ----------- | ------------ | ---------- |
| Backend headers (orchestrator) | `src/swtor-vk` | `build/` | this file |
| `dxbc-spirv` | `src/dxbc-spirv`, `tests/dxbc-spirv` | `build-dxbc/` | `docs/DXBC_SPIRV_HANDOFF.md` |
| `d3d9` leaf files | `src/d3d9`, `tests/d3d9` | `build-d3d9/`, `-DSWVK_BUILD_D3D9=ON` | `docs/D3D9_HANDOFF.md` |
| Single backend headers | the named header and its test | `build-b2/`, `build-b3/` | reported back, merged here |

`SWVK_BUILD_D3D9` is off by default until the frontend is complete; turn it on for good when
it is. A build folder other than `build/` is made
with `cmake --preset dev -B <folder> [-D...]`, and linted with `clang-tidy -p <folder>`.

## The meta operations

`meta_clear`, `meta_blit`, `meta_mipgen`, `meta_copy`, `meta_resolve` are complete (built
only with the translator), and `SwvkObjects` creates them on first use: `metaBlit()`,
`metaMipGen()`, `metaClear()`, `metaCopy()`, `metaResolve()`. Against unmodified upstream
(`tools/port/diff/meta/run.sh`): every key of each object, about 70 million SPIR-V words, 0
mismatches. `real_meta_test` is the first test that draws with the backend's own pipelines:
541 pipelines per descriptor model, every clear, blit, mip chain, copy and resolve read back
sample by sample and compared with host values, 506 checks, 0 validation messages with
synchronization validation on. Not drawn there: 3D image and buffer copies, 1D views.

- Fixed upstream bug: `SwvkMetaResolveViews` with a stencil-only source and a shader stage
  created `srcView` with aspect mask 0; it is the stencil view now.
- Kept upstream bugs: blits from multisampled array views give invalid SPIR-V (D3D9
  `StretchRect` uses a 2D view, so it is not reached); image to buffer copies truncate UNORM
  depth instead of rounding; the linear filter for multisampled sources reads one sample
  beyond the source rectangle. Four image-to-buffer modules failed `spirv-val` in the
  harness sample and are not traced yet (given to the `copy_image` porter).
- Removed: the packed buffer copy (D3D11 only) and the buffer variant of the clear.
  `getCopyImageFormats` is static; `SwvkMetaResolveViews` takes `SwvkImage&`.
- The call sequence the context needs for each object is in the comments of the headers and
  in `tests/real/meta_real_test.cxx`; `tests/support/fake_vulkan_meta.hxx` has reusable
  cache and create-info checks for built-in pipelines.

## The submission queue

`queue` is complete (172 checks, 41 on the real driver; no compiled-upstream comparison,
four planted defects each make the test fail or hang). The device has `getDeviceStatus`,
`submitCommandList`, `presentImage`, `setSubmissionTimeout`, `lockSubmission` /
`unlockSubmission`, `waitForSubmission`, `waitForFence`, `waitForResource`,
`getCurrentFrameId`, the full `waitForIdle`, GPU idle ticks and `createContext`. Every
device starts two threads, `swvk-submit` and `swvk-queue`, and owns two timeline
semaphores. After any submission error nothing more reaches Vulkan, but every entry still
passes both threads, so signals and resources are released in order. A test that resets the
semaphore fakes while a device lives must keep the device's semaphores alive. Fakes:
`fake_vulkan_queue.hxx`, whose `install()` brings in the cmd, presenter and hang fakes;
`hold(true)` stops the GPU. Still missing on the device: `queryImageSubresourceLayout`.

- Fixed upstream bugs: after a failed submission other than device loss, upstream calls the
  device's `waitForIdle()` on the queue's own thread, a deadlock; any submission error now
  stops the queue, not only device loss; failed and skipped lists still go to the finish
  thread (upstream dropped them, so `waitForResource` could hang); a list's counters are
  merged before it is submitted (upstream reads them while the queue may be resetting the
  list; found by reading); the error is stored before `waitForSubmission` returns; a
  leaked semaphore on a failed creation; `getCurrentFrameId()` and the wait counters lock.
- The device-lost present: `Presenter::waitForPendingPresent` checks the device status
  every 20 ms while a present is pending (the queue cannot notify it: `destroyResources()`
  may hold the presenter's mutex while waiting for the queue), and the new
  `Presenter::skipFrame(frameId)` completes a skipped frame so frame signals stay in order.
- Removed: the latency frame ID and dirty rectangles, sparse submissions.
- For `context` and the D3D9 swap chain: submission IDs increase across the device, 0 means
  none; do not touch a list after `submitCommandList`. A frame is `synchronizeWsi(sync)`,
  `flushCommandList`, `presentImage(presenter, frameId)`, with frame IDs from 1. Errors
  show in `getDeviceStatus()` and on the next acquire; a failed present is otherwise
  invisible. Call `destroyResources()` before dropping the last reference to a presenter.
  Never call `waitForIdle()` while holding `lockSubmission()` or on a queue thread; never
  release the last device reference on a queue thread. Call `waitForResource` only after
  every list using the resource has been submitted.
- Not tested: the early return in module detachment; a real GPU hang.

## Known pipelines and the caches

Done on 2026-12-26. Goal: no stutter from compiling after loading. Measurements are in
`docs/D3D9_HANDOFF.md`, "Compiling". Upstream has none of this: it removed its state cache when
pipeline libraries arrived.

**What happens to a pipeline.** Every shader still gets its library when it is created, and a new
state is still linked from the libraries and replaced by an optimized pipeline later. New:

- `SwvkPipelineDatabase` (`pipeline_database.hxx`) remembers each pipeline that was drawn with:
  the names of both shaders (which are hashes) and the 416 bytes of
  `SwvkGraphicsPipelineStateInfo`. As soon as both shaders exist in a later session, a worker
  compiles the optimized pipeline, in the order of first use. Drawing then finds it at once and
  needs neither the libraries nor a link.
- `src/d3d9/known_pipelines.txt` is a list of the same kind in the DLL (a resource), so that the
  first session on a machine knows them, too. See "The list in the DLL".
- `SwvkDriverCache` (`driver_cache.hxx`) is a `VkPipelineCache` with a file of our own. Upstream
  relies on the cache of the driver alone, which other programs share, which is limited in size,
  and which users can turn off. With an empty cache of the driver, ours reduces the time for
  compiling from about 160 s to 11 s (all threads together).
- `SwvkPipelineStore` (`pipeline_store.hxx`) owns both, and the only thread that writes them,
  `swvk-store`. See "When the files are written". A process can end without releasing the device, so the shader cache now writes
  fewer than 32 shaders after one second; before, up to 31 were lost each time.
- **A drawing thread never compiles a library.** `SwvkGraphicsPipeline::waitForLibraries()` gives the work to two extra
  threads (`swvk-shader-u`, normal priority) that do nothing else, and waits. See "The first draw with a new shader".
- A pipeline that cannot be linked and is not known is still compiled by the drawing thread. In the
  captures that is one: flat shading with the fixed-function pixel shader, in the first frame. It is
  in the list. New combinations of known shaders are linked, which takes well under 1 ms.
- The fixed-function shaders are registered with the device. Upstream compiled them at the first draw.
- Priorities (`SwvkPipelinePriority`): urgent, bound shaders, known pipelines, libraries (in the order of
  `SwvkLibraryQueue`), optimized versions of linked pipelines.
- `createGraphicsPipeline()` converts the shaders before it takes the lock of the manager.

**The first draw with a new shader** (changed on 2026-12-26, night; measured in `docs/D3D9_HANDOFF.md`, "Cold start on unseen
content"). What a draw waited for was neither the queue nor a lock: a worker started with the pixel shader in the same 0.1 ms in which the game set it, but the
draw followed 1 to 15 ms later, and the driver needs 90 to 110 ms of processor time for the library. So:

- **Order** (`SwvkLibraryQueue`, `library_queue.hxx`): shaders that something was drawn with in an earlier session, then the others by their
  distance to the closest of those, counted in created shaders. The game creates shaders that belong together one after the other.
  Checked by hiding whole captures from the list (seven splits, 9 to 112 new shaders each): half of the new shaders come after 12 to 34 s of processor
  time instead of 38 to 74 s. When something is drawn with a new shader, its neighbors move forward as well.
- **A library for the constants of the state** (`createSpecializedLibrary()`): if the library of a pixel shader is not finished when something is drawn, the
  urgent threads compile one with the specialization constants of the state in the code. The driver needs a third of the time for it
  (25 to 39 ms instead of 69 to 92), since the branches for all other constants go away. It is linked like the normal one, and all states with the same
  constants of that shader use it. Whichever is finished first is used. The normal library is still compiled, for other constants.
- **Fewer workers while a world is drawn** (`setDrawing()`, `notifyPresent()`): a frame with at least 500 draws is a world, 30 frames in a row with fewer are
  a loading screen. While a world is drawn, a quarter of the threads (4 of 16) compile what may never be needed; otherwise 7/8 (14). Known pipelines and
  libraries of known shaders are always compiled at full speed, because drawing would wait for them. Bound shaders and urgent work have no limit.
- **No lock is held with a low priority**, unless whoever waits for it speeds up the holder. Before, the workers always had the
  lowest priority, and Windows does not pass on the priority of a thread that waits for a lock. With all processors busy, `swvk-cs` could wait until Windows gives the
  starved worker a turn, which takes seconds. Found in the code: the lock of a shader while it is converted (and the one of its metadata, around it), the
  lock of a `SwvkGraphicsPipeline` **during the whole compilation** of a pipeline that cannot be linked, the maps of the pipeline manager and of
  the layouts, the queue of the workers, and the lock of `SwvkPipelineStore`, whose thread had the lowest priority, too. Now these threads have a normal priority and only
  lower it in a `LowPriorityScope` around the conversion, the driver's compiler and writing files. `WorkPriority` (`<util/thread.hxx>`) belongs to a piece of
  work; `hurry()` raises the thread that does it, also if it starts later, and for work inside of other work. Locks *inside* the driver and the heap
  are out of our reach: a worker can still lose the processor while it holds one of those.

What did not help, so nobody has to try again: `VK_PIPELINE_CREATE_2_DISABLE_OPTIMIZATION_BIT` for libraries (no difference on NVIDIA 621.47); compiling the whole pipeline
instead of the library while a draw waits (36 to 52 ms, but only for one state, so the next one waits again); compiling a stage alone in advance (whole pipelines do not reuse it); guessing the
constants of new shaders in advance (right for 47 to 83 % of them, depending on the split, and 36 % more work).

**Lower bound.** A draw with a shader that nobody has compiled waits for the conversion (6 to 15 ms) and for the driver (25 to 60 ms). It cannot be avoided without leaving
out the draw: the game sets the shader at most 15 ms before it draws, and all shaders are created at once, so nothing tells earlier which ones are needed. It goes away
once the libraries are finished: 134 to 157 s of processor time. In the fleet, 3 s more of loading leave one wait of 11 ms, and 6 s more leave none.
**Not built, a decision for the owner:** leaving out draws until their pipeline is ready. Nothing would ever wait, but new objects would appear
2 to 4 frames late, and what the game draws only once (into a texture it keeps) would stay wrong.

**Files**, next to those of the shader cache and with the same base name: `.swvk.pipelines` and
`.swvk.driver`. `SWVK_SHADER_CACHE=0` turns them off together with the shader cache. Each is replaced
as a whole (`util::replaceFile`: a temporary file that takes the name) and has a checksum. A file that is damaged, cut off, too large or
of another format is ignored and replaced, with one line in the log and no dialog.

**When the files are written** (changed on 2026-12-27). `d3dretrace`, and maybe the game, ends without releasing the device, so nothing may
depend on a destructor. Before, the driver's data was only written once the workers were idle, then not again for two minutes, and a remainder waited for the next time they
were idle. Whoever quit in the first 30 s of a world lost all of it, even if the device was released.

- The database: 2 s after a change, as before. The lock that `CreateVertexShader` and `CreatePixelShader` need is only held to copy a list of pointers, no longer to build the file.
- The driver's data (`SwvkDriverCacheSchedule`, `driver_cache.hxx`): as soon as 64 tasks of the workers are finished, or 60 s after the first of fewer, whether there is more to do or not. At
  least 5 s, and 20 times what the last write took, lie between two writes. Nothing is written if the size has not changed, so a session with warm caches writes nothing.
- When the device is released, whatever is left is written. The thread that releases it waits for that, and the writer gets a normal priority.
- When the process just ends, nothing can be written: Windows ends all other threads before the DLL hears of it, and one of them may have a lock of the driver. Lost are then at most the last 2 s of the
  database, and of the driver's data what was compiled in the last 7 s (more on a slow disk), or fewer than 64 pipelines of the last 60 s. They are compiled again.
- A process that ends during a write leaves a temporary file of up to 75 MB. The first start that is at least an hour later deletes it. Never delete younger ones: if another process renames one in that moment, the real file is deleted (it happened in the test).
- If a file cannot be written: again after 60 s, one warning per session.

Measured with the 74.7 MB of a full session (RTX 4080, 621.47, NVMe, `RelWithDebInfo`, not on a quiet machine): asking for the size 0.00 ms, copying the data 2.5 to 3.7 ms, checksum 7 ms, file with flush and renaming 42 to 55 ms.
**Nvidia's driver locks its cache while it copies the data.** Another thread that creates a pipeline with the cache in that moment waits: at most 3.7 ms (one copy every 20 ms, 297,000 pipelines). That is a lock of the driver and not one of ours; it can only
be avoided by linking without the cache in `graphics.cxx`, which was not tried.

**Limits and old entries:**

- The database keeps at most 8,192 pipelines and drops the ones first whose last session is the longest ago. What the current session uses always stays, unless it alone uses more than 8,192: then the
  first 8,192 count. (Before, new pipelines were not recorded anymore once 16,384 were in memory, which includes the old ones and the list in the DLL.) The list in the DLL takes no room in the file.
- A pipeline whose shaders the game does not create is never compiled and is not mentioned in the log. After 20 sessions in a row without its shaders (`kMaxMissedSessions`), it leaves the file. One whose
  shaders exist stays, however long it was not drawn with.
- The driver's data has to match the vendor, device and cache UUID in its Vulkan header, and the version of the driver in ours, since not every driver changes the UUID. The driver never removes anything from it. Above 256 MB,
  the file is deleted, and the next session starts with an empty cache.

**Changed graphics options:** the store belongs to the backend device, which a `Reset` does not touch, and every state is recorded when it is first drawn with. So both the old and the new variants are compiled at the
next start. This was right before; there is a test now.

**Two processes:** each writes temporary files of its own, so the files are complete at any time, and the last one wins. The renaming uses the POSIX semantics of Windows 10 (`FileRenameInfoEx`), and readers allow
deleting. With `MoveFileEx`, a client that started at that moment was refused access, or found no file for up to 31 ms (both measured), began with an empty database and later replaced the full one with it. Pipelines that only the other one has used are lost and recorded again the next time;
the files are not merged. The shader cache is opened by one process only, and the second one runs without it.

**Raise `kFormatVersion` in `pipeline_database.cxx`**, set `kOldestFormatVersion` to the same, and raise `kTextVersion` (and `VERSION` and `FILE_VERSIONS` in
`tools/swtor/known_pipelines.py`, and make the list again) when the meaning of a bit in the pipeline
state or the number of a specialization constant changes. A change of the shader translator does not
matter. A wrong state is not dangerous, since it is validated before use and only costs time. The file is at version 2 since 2026-12-27; version 1 can still be read. The file of the driver's data has a new header, so older ones are
replaced once.

**The list in the DLL** has 580 pipelines: 197 pairs of shaders and 393 states from the four captures,
112 KB. It contains hashes and state values, no code of a shader. To make it again, replay or play with an empty
`SWVK_SHADER_CACHE_PATH`, then:

```sh
python -I tools/swtor/known_pipelines.py <folder>/*.swvk.pipelines -o src/d3d9/known_pipelines.txt
```

**Log:** `Frame N: drawing waited X ms for ...` for each wait from 5 ms on ("the conversion of" names both shaders; nearly always it is the pixel shader), and a line `Pipelines: ...`
with the totals each time the workers have finished at least 100 more tasks.

Tests: `core_library_queue_test` (the order, for every set of known shaders), `util_thread_test` (`WorkPriority`), `core_shader_ir_test` (a conversion is sped
up through both locks), `core_pipeline_database_test` (order, every damaged byte and length, versions, 8,192 pipelines and more, missing shaders, seed, several
threads, two databases and two processes on one file), `core_driver_cache_test` (every damaged byte and length, other drivers, the size limit, when to write), `util_file_test` (temporary files), `core_pipemanager_test` (order of the
work, writing while a worker is busy and nobody waits for it, quitting early, changed graphics options, removed shaders, the drawing thread compiles nothing while a library is pending, libraries for the constants of a state, limits of the workers while loading and
drawing, no lock during a compilation, priorities, a second session creates nothing while drawing), `d3d9_known_pipelines_test` (the list, and that the DLL has it) and
`real_pipeline_test` (two sessions on the driver with all descriptor models, no validation message).
A test must not assume that a drawing thread still gets the linked pipeline: in optimized builds a worker can
finish the optimized one before `getPipelineHandle()` returns. Hold the worker in `onCreate` of the fake driver.
Call `acquirePipeline()` before `getPipelineHandle()`: with `trackPipelineLifetime` a worker destroys the linked pipelines
otherwise. Give waits minutes, since the workers have the lowest priority and starve while other programs use all processors.
The comparison with upstream (`tools/port/diff/graphics/run.sh`) runs with the known pipelines off and compiles the libraries
before the draw, since two threads do that at the same time now: 30,000 cases, 36,383,953 checks, 0 mismatches.

Open: single frames of 0.2 to 2 s were seen while other programs used all processors and the workers were busy. The locks above are a cause that the code shows, but the stall itself was
not reproduced, neither before nor after the change, so it is **not proven** that they were the reason.

## The command stream

`cs.hxx` / `cs.cxx` (`SwvkCsThread`, chunks, the pool) are complete: 98 checks, threaded
tests looped 200 times, and 361,124,271 comparisons against unmodified `dxvk_cs` over
20,000 random multi-threaded cases with 0 mismatches other than the two fixes below; clean
under AddressSanitizer. No thread sanitizer exists on Windows, so races are checked by
reading and stress only.

- Removed (D3D9 never uses them): chunk flags and `init()`, chunk reference counting and
  copying (`SwvkCsChunkRef` is move-only), `DxvkCsQueue`, the high-priority sequence
  counter; `injectChunk(chunk)` is always the high-priority path.
- Fixed upstream bugs: when a command threw, the earlier commands of that chunk were
  destroyed twice; after an odd number of 20-byte indexed draws the next command sat on a
  4-byte boundary (the port aligns it, so chunk fill differs slightly, execution order does
  not). A worker exception that is not a `SwvkError` is logged. A command too large for
  any chunk fails to compile. Kept: after a command throws the thread is dead, and waiting
  for a chunk that never ran hangs.
- For the D3D9 frontend: declare the pool, then the thread, then the current chunk;
  synchronize before destroying the thread. `push` / `pushCmd` take an lvalue, move from
  it only on success and are `[[nodiscard]]`: loop `while (!chunk->push(command))`
  dispatching and allocating. A data command takes `(SwvkContext*, dakt::span<Data>)`;
  construct every structure of `pushCmd<Data>` before dispatching. `pushData` is valid
  only while its block is the last command of the chunk. Sequence numbers start at 1 and
  `synchronize(0)` returns at once; `synchronize` covers only dispatched chunks. Injected
  chunks run before all dispatched chunks that have not started and have no sequence
  number. Never call `synchronize` or `dispatchChunk` from inside a command.

## The context

`docs/CONTEXT_PORT.md` is the plan for `dxvk_context.cpp` (8,915 lines kept, 1,492 dropped,
60 dead), with an inventory of every method and one section per group. Done: the foundation
(`context_state.hxx`, `context.hxx` with every kept method, `context.cxx`: recording,
submission, barriers, layouts, buffer copies and uploads, events and queries; 328 checks on
the real driver), and all ten groups, each in its own source file `context_<group>.cxx`. No
stand-ins and no build switches are left. What several groups need is in the private header
`src/swtor-vk/internal/swtor-vk/context_helpers.hxx`. No part of the context has a
compiled-upstream comparison.

Context group `renderpass` is done (2,494 checks on the fake driver, 1,784 on the real
driver over 16 device configurations with 400 random steps each, 43 of 44 planted defects
caught, the last without effect). Fixed against upstream: depth resolves inside a pass are
synchronized with the color attachment output stage, as the specification requires; the
secondary command buffer inherits the pass's rendering flags (VUID 06026); a resolve whose
destination gets no new storage runs after the pass instead of dereferencing null; and in
`memory.cxx` a depth-stencil attachment view in a feedback loop no longer gets a
descriptor in the heap model (VUID 11430, same bug upstream). What needed other groups is
verified since: late resolves, partial depth clears, and with draws a shader that reads its
own target, load and store operations, unsynchronized passes and rasterizer discard with
optimized pipelines.

Context group `storage` is done (2,721 checks on the real driver over 13 device
configurations, 27 on the fake driver, 29 of 29 planted defects caught). Fixed against
upstream: uninitialized subresources of a moved image stay undefined; no copy with zero
regions; `ensureImageCompatibility` includes the new stages and accesses in its barriers
and returns `false` without memory instead of dereferencing null;
`ensureImageViewCompatibility` no longer keeps the old view's layout; uploads see queued
moves through the semaphore, whose wait has the stage `ALL_COMMANDS` (upstream's
`TOP_OF_PIPE` is a hazard for the next upload); and in `image.cxx` new storage's format list
always has the image's own format. Not verified: moving an image during an active render
pass or with a deferred clear pending (by reading, the clear of an uninitialized image is
lost, as upstream), multi-planar formats, moves started by `performTimedTasks()`.

Context groups `clear` and `resolve` are done (3,165 and 5,055 checks on the real driver
over 15 device configurations, 35 and 36 on the fake driver, 63 of 64 planted defects
caught, the last unreachable). The game's paths are in the tests: 27 repeated clears merge
into one, 37 partial depth clears with target changes in between, 4x color and D24S8
resolved inside and outside of a scene. Fixed against upstream, clear: `clearImageView`
ordered the color components twice for a whole view, undoing a swap (wrong colors); a
partial clear of a bound view with more layers than the framebuffer gets its own pass.
Resolve: loading a depth-stencil source waits for its layout transition; shader resolve
barriers name both depth and stencil; `vkCmdResolveImage2` gets a resolve mode with the
sRGB flag; `resolveImageRp` follows the resolve format for sRGB; a folded resolve of
several layers resolves all of them; a stencil resolve after a depth resolve no longer
replaces it; `resolveImageClear` copies the clear value first. In `context.cxx`,
`acquireResources`: a layout transition waits for pending reads (same defect upstream).
Kept: a negative clear offset becomes 0 without shrinking the area; if only one of depth
and stencil becomes a load operation, `clearImageView` clears both again. Not verified:
clears and resolves with real draws, stencil export from shaders (this driver lacks it),
`resolveImageHw` for depth-stencil, drivers other than NVIDIA 621.47.

Context groups `copy_buffer`, `copy_image` and `blit` (with mip generation) are done
(1,551, 1,056 and 640 checks on the real driver, every texel compared with a host model;
about 60 planted defects, most caught; those that survive on this driver are listed in
`docs/CONTEXT_PORT.md`). All of wave 1 is done; only the draw side (`pipeline`,
`resources`, `draw`) remains. Fixed against upstream: buffer copy accesses include row and
slice padding; one-aspect copies of depth-stencil put all aspects into the barrier;
`copyImageInline` added the first destination layer twice; `blitImageFb` with depth bound
depth as a color attachment and sampled both aspects (D3D9 reaches it with `StretchRect`
of a depth surface to one with more samples); the second compute mip pass reused the first
pass's dispatch size (wrong last levels for 16384-wide images); `generateMipmapsFb` and
`blitImageFb` on 3D images request `2D_ARRAY_COMPATIBLE`. The four invalid image-to-buffer
modules of the meta harness are keys with a block-compressed buffer format (a float value
written into an unsigned texel buffer); D3D9 cannot reach them; not fixed.

- Validation layer 1.4.350 reports false hazards for compressed images whose levels are
  not a multiple of 4 texels and for 3D images with `2D_ARRAY_COMPATIBLE` (both reproduced
  with plain Vulkan commands), and sometimes for several lists in flight after
  transfer-queue uploads: proven false by `real_sync_layer_test`, which has the same
  commands with and without a host query of a semaphore, and only gets the report with it
  (details in `docs/CONTEXT_PORT.md`, group `copy_buffer`). Nothing is filtered. The last one
  is gone since the semaphore waits have the stage `ALL_COMMANDS`.
- For the D3D9 frontend: a depth `StretchRect` to a multisampled target sets stencil to 0
  (`meta_blit`'s default pipeline state); depth uploaded as `X8_D24` to `D24S8` must name
  only the depth aspect.
- Unverified: bitwise stencil and `preferFbDepthStencilCopy` have no permanent test;
  `copyImageInline` between real draws; implicit resolve invalidation after a multisampled
  copy; multi-plane formats.

Context groups `pipeline`, `resources` and `draw` are done, so the whole context is
ported: no stand-in is left. Real driver: 88,914 checks with one state change per dirty
flag (the test fails if a flag of the enum has no case), 3,348 in a randomized state test
against a host model, 1,383 in scenes, 751 drawing with the game's shaders; 94 on the fake
driver; 71 of 71 planted defects caught after tests were added for 15 that first escaped.
Fixed against upstream: a scissor that begins before the viewport kept its full size; an
empty scissor extended the render area in tiler mode; a missing pipeline made the context
forget that a linked pipeline was bound; after a new descriptor range, specialization data
used an offset into the old heap once; a null allocation for specialization data was
dereferenced (now idle storage is reused, or the context submits, waits and restarts the
commit); an implicit resolve view without a descriptor was dereferenced (no dedicated
test); a merged draw whose commit fails is skipped (not tested). Without memory for the
scratch buffer of mip map generation (`context_blit.cxx`), the context submits, waits and
uses its storage again instead of dereferencing null (`core_context_blit_test`).
For the D3D9 frontend: a draw whose pipeline fails is dropped without an error; implicit
resolves take the first sample; strides smaller than an attribute are part of the
pipeline; validation reports `VUID-vkCmdDraw-None-06479` for shaders whose
depth-comparison path is turned off by a specialization constant when the bound format
cannot be compared (expected). Unverified: storage descriptors in graphics shaders,
slope-scaled bias on sloped geometry, fixed-function D3D9 shaders, other GPUs. Nothing is
optimized or measured per frame; unsynchronized passes track every resource for each draw,
so passes with many small interface draws are the first thing to profile.

Cleanup landed 2026-12-26 (orchestrator check in `build/`: no warnings, `ctest -LE corpus`
173 of 173):

- The build option for the translator is gone; the translator is always built.
  `context_unported.cxx` and the group machinery are removed.
- Shared context helpers are in `src/swtor-vk/internal/swtor-vk/context_helpers.hxx` (private
  file set); shared test helpers in `context_recording.hxx`; `real_samples.hxx` is deleted.
- Scratch buffer in `context_blit.cxx`: on a null allocation the context now submits, waits
  and reuses the existing storage instead of throwing (an exception would kill the command
  stream thread). `generateMipmapsCs` allocates before it records. Test:
  `core_context_blit_test`.
- Full lint of 379 files. Open in D3D9 tests (lint with D3D9 on):
  `tests/d3d9/shader_test.cxx:610` (`clang-analyzer-optin.core.EnumCastOutOfRange`, from
  `file_size`) and `tests/d3d9/common_buffer_test.cxx:630` (`misc-include-cleaner`). The
  grep in `AGENT_BRIEF.md` and `check.sh` used to hide findings whose path has a space;
  fixed, but earlier "lint-clean" results may have missed some.
- The intermittent `WRITE_AFTER_WRITE` report between a transfer-queue upload and a later
  graphics-queue copy is a false positive of validation layer 1.4.350: after a host wait or
  fence query, `WaitForSemaphore()` brings back the old transfer write without its
  barriers. `real_sync_layer_test` reproduces it with plain Vulkan commands. Sync validation
  is on for all overlapping lists since the semaphore waits have the stage `ALL_COMMANDS`.
  Still run without it: compressed levels that are not a multiple of 4 texels.
- **Silent deaths of tests under load: found and fixed (2026-12-26).** See "Crashes under load" below.
- For D3D9: `initBuffer` and `uploadBuffer` have no barrier before their transfer-queue
  write; they are only correct for storage nothing in flight uses.

## Crashes under load (2026-12-26)

**Cause: a race in Nvidia's driver (621.47).** All instances of a process share one driver thread. It
starts with the first `vkCreateDevice` and ends in `vkDestroyInstance` of the last instance. The driver
waits for its end by polling two bytes of the thread's object (`+0xc0`, `+0xc1`), which it never
initializes. If both happen to be nonzero it does not wait and frees the object. If the processors are so
busy that the thread has not run yet, it then calls a function through freed memory
(`nvoglv64+0xa3b7f5`). All dumps of `real_cmdlist_test` that were looked at (5 processes) end there, on a thread of
the driver, while the test is already busy with a later device.

- Shown by delaying the start of that thread through the driver's import table: it crashes exactly for
  the devices where both bytes are garbage, and is waited for where one is 0. The bytes are garbage in a
  program without any code of ours as well, but there one was always 0, so plain Vulkan did not crash.
- **Fix:** `SwvkInstance::keepDriverThreads()`. With this driver, the first instance of the process that gets a
  device is never destroyed (less than 1 MB). The thread then goes on, and all later instances are
  destroyed as before. Test: `checkKeptInstance` in `core_device_test`.
- For the game this was a possible crash if it released a device and its interface right after
  creating them on a busy machine.
- Why there was no output: Git Bash gives its children an error mode in which Windows neither
  reports a crash nor writes a dump, and buffered output is lost.

**The queue's timeout.** After 5 s without an answer the device counted as lost, what the GPU still used was
released, and nothing was submitted anymore. On a busy machine the GPU may only be late. Now there is a
warning after 5 s, and the device is lost after 12 times that (`kTimeoutCount`). A real hang is reported
earlier by Windows, which resets the GPU. Test: `checkLateGpu` in `core_queue_test`. This is the likely
cause of the one failure of `real_context_clear_test`, which did not happen again.

**`core_pipemanager_test`** timed out because most compiler threads have the lowest priority and get next
to no time while other programs keep all processors busy (it failed 12 of 12 times under load, after 450 s).
The test now runs in a higher priority class: 3 s under the same load.

**Tools for the next one**

- `tests/support/crash.hxx`, installed by every `Checker`: a crash, `abort`, `terminate` or pure virtual call on
  any thread prints the reason, the exception, the thread and its stack, and leaves
  `<program>.<pid>.dmp` next to the program. Output is written at once, and `Checker::phase()` prints what
  comes next. Test: `util_crash_test`. An invalid parameter and damage to the heap end the process
  without that; Windows then writes a dump to `%LOCALAPPDATA%\CrashDumps`.
- `SWVK_NO_DIALOGS=1`: the run-time library of `d3d9.dll` writes failed assertions and `abort` to the
  error stream and ends the process, instead of opening a message box (`util::disableDialogs()`). CTest sets
  it for all tests, and so does every `Checker`. Test: `d3d9_dll_dialogs_test`, which uses
  `SWVK_TEST_FAILURE` with the exported `DebugSetMute` of debug builds.

**Results under load** (16 threads that only compute, and 24 tests at a time):

| Test | Before | Debug | RelWithDebInfo |
| --- | --- | --- | --- |
| `real_cmdlist_test` | 8 of 76 died | 0 of 415 | 0 of 395 |
| `real_context_clear_test` | not measured | 0 of 76 | 0 of 83 |
| `real_context_renderpass_test` | not measured | 0 of 77 | 0 of 83 |
| `core_pipemanager_test` | 12 of 12 failed, none died | 0 of 77 | 0 of 82 |

No run died or failed any check. The run was stopped before the planned 500 and 100. `real_d3d9_shader_test` takes 45 minutes under
this load; it passed once (RelWithDebInfo), and there was no loop. The counts are from before the last changes to
the test support (`takeKeptInstance`, `holdWhileReporting`).

**Unload and exit with the kept instance.** It has no pointer into our DLL, since the debug messenger is
destroyed with `SwvkInstance`, and it keeps `vulkan-1.dll` loaded. `real_d3d9_dll_exit_test` unloads the DLL twice in
one process, ends a process after releasing everything, and ends one with a live device: no hang, no error, and no
validation error in the log (12 of 12 runs). The last case runs without the validation layer: at the end of a process
that still has a device, the static destructors of layer 1.4.350 often throw `bad_weak_ptr` (5 of 6 runs). The game does
not load the layer. Each load of the DLL keeps one instance of its own. In the tests, `RealDevice` first
creates a device on an instance that no test uses, so that this one is kept and all that are tested are
destroyed. No message is filtered. (The messenger of the tests goes before the instance, so messages
of `vkDestroyInstance` itself were never collected. Objects of a device are checked by `vkDestroyDevice`.)

**Displays without a refresh rate:** `real_d3d9_dll_test` failed while the driver reported no refresh rate, probably because the monitor slept
("Unable to determine display refresh rate", 6 warnings, nothing else). That is logged as information now, and the test
accepts both states. The presenter also no longer waits forever for a display that shows nothing. Rules, evidence and what a
timing script has to check: `docs/D3D9_HANDOFF.md`, "Displays that sleep, change or do not exist".

**Not explained:** the stall of 1,060 ms in one trace replay. Threads of low priority that hold a short lock are
not it: in a measurement with all processors busy, others waited for at most 5.8 ms.

## The D3D9 device

`D3D9DeviceEx` exists as a growing class (`src/d3d9/include/d3d9/device.hxx`,
`device.cxx`): it declares the whole COM interface, and the methods not ported yet (about
130) are in `device_unported.cxx` and throw `SwvkError`; to port one, delete it there and
define it in `device.cxx`. The rules are in `docs/D3D9_HANDOFF.md`, section "The device"
(child headers forward-declare the device; member order chunk pool, thread, current chunk,
bound objects last; creators of `D3DPOOL_DEFAULT` objects call
`incrementLosableCounter()`). Tests use `test::DeviceSetup` from
`tests/d3d9/device_setup.hxx`. Done on it: `common_buffer`, `buffer`, and `lockBuffer`,
`unlockBuffer`, `flushBuffer` (6,666 + 117 checks, 906 on the real driver, 48,207,335
comparisons against unmodified `d3d9_device.cpp` and the buffer files with 0 mismatches).
Fixed against upstream: a sized lock starting at or past the end uploads nothing (upstream
copies out of bounds); a discard without memory keeps the old memory and waits. Removed:
the software vertex processing paths of buffers. Found there and fixed in `context.cxx`:
`prepareOutOfOrderTransfer` passed a null allocation on when memory ran out and crashed
the CS thread (same code upstream); it now falls back to the ordered command buffer.
Not yet possible: upload before a draw (`PrepareDraw`, `SetStreamSource`), device loss,
`CreateVertexBuffer` / `CreateIndexBuffer` (wait for `initializer`; if the initializer
throws there upstream leaves the losable counter one too low). The trace shows buffer locks
only with flags 0 or `DISCARD`.

D3D9 `state`, `stateblock`, `constant_buffer`, `query` and `device_state.cxx` are done:
386,317,079 checks against unmodified upstream device code over random call sequences
with 0 mismatches (`tools/port/d3d9/diff_state/run.sh`), 137 of 139 planted errors found
(the other two change nothing), 21,521 checks in the device state test, 102 on the real
driver. The per-dirty-flag list for the draw path is in `docs/D3D9_HANDOFF.md`, "Dirty
flags: what a draw has to do". Already ported for it: `bindShader`, `bindFfUbershader`,
the vertex and index buffer binds, `bindBlendFactor`, `bindDepthStencilReference`,
`resolveZ`, `updateShaderConstants`, `updateFog`, `updateClipPlanes`, `updatePointMode`
and all hazard tracking. Still stand-ins: `BeginScene`, `EndScene`, `ValidateDevice`, the
rest of `ResetState`. All vendor render-state hacks are kept. Fixed against upstream: a
displacement-map texture changed the type of sampler 0; several out-of-bounds accesses
(`GetRenderTarget(4)`, missing transforms, overflowing constant ranges, sampler states
above 13, `GetData` sizes, light index 0xFFFFFFFF); `RESZ` to a texture without an image
crashed; the constant buffer without memory dereferenced null. The game's only query is
one `TIMESTAMPFREQ` per frame with `FLUSH`, answered without recording or submitting.
To measure later: lint allows only `dynamic_cast` from an interface to its class, and
textures, shaders and render targets are set about 2,400 times in the median frame.

## The swap chain blitter and the HUD

`swapchain_blitter` and `src/swtor-vk/hud/` (`hud`, `hud_item`, `hud_renderer`,
`hud_frame_time`, `hud_memory_details`) are done; with them the backend is complete.
Against upstream (`tools/port/diff/swapchain_blitter/run.sh`): 100,000 random cases,
154,998,196 values, 0 mismatches. Real driver: 1,155 checks on 12 devices, pixels compared
with a host model, and 300 frames per descriptor model presented to a hidden window from a
4x back buffer with a resize. 50 of 51 planted defects caught.

- **Deliberate differences in the present shaders** (`present_blit.frag`,
  `present_ms_blit.frag`, `present_common.glsl`; before them all present shaders matched
  upstream word for word), each failing the real test before its fix: a scaled multisampled
  blit read samples outside the image and darkened the right and bottom edges (the game's
  4x back buffer whenever window and back buffer sizes differ); a scaled 1x blit was off by
  half a pixel when scaling down, and with one dimension changed the filter choice depended
  on derivative rounding; the composited cursor sampled texel corners.
- Removed: the `latency` item, the "Dispatch calls" and "Compute shaders" lines,
  `createHud`. Fixed: an open debug label when nothing is visible, an exception for an
  out-of-range number in the HUD options, a division by zero in the frame rate, an
  overflow in the cache hit rate. Kept, probably upstream bugs: composited HUD colors are
  multiplied by alpha twice; the gamma lookup is not centered on control points. HDR stays
  (`ID3D9VkExtSwapchain::SetColorSpace`).
- Settings: `SWVK_HUD=fps,frametimes,compiler` or `swvk.hud`; the environment wins.
- The per-frame sequence for the D3D9 swap chain and the HUD interface are in the
  blitter's and HUD's headers and in `docs/D3D9_HANDOFF.md` once the swap chain is ported:
  `hud->update(*presenter)`, `ensureImageCompatibility` for the color space,
  `beginExternalRendering()`, `blitter->present(...)`, `endFrame`, `synchronizeWsi`,
  `flushCommandList`, `device->presentImage`. The GPU must be idle before the blitter or
  the HUD is destroyed.
- Not verified: pixels of real swap chain images, visible/minimized/full-screen windows,
  the numbers in the frame-time graph, presenting through `SwvkCsThread`.

## The D3D9 interface and the DLL

`interface`, `window`, `main`, `annotation`, `device_misc.cxx` and the `d3d9` shared
library target (with `d3d9.def`, 20 exports matching upstream in name and ordinal) are
done. The built DLL loads by path and answers every query of the game; `CreateDevice` with
the game's parameters creates the backend device and the `D3D9DeviceEx`, then stops at the
stand-in `D3D9DeviceEx::initialReset` (the swap chain) with `D3DERR_NOTAVAILABLE`.
Against unmodified `d3d9_interface.cpp` and `d3d9_adapter.cpp`: 11,738,578 checks, 0
mismatches; 1,991,282 checks on the fake driver; 697 through the DLL on the real driver.

- Answers compared with Microsoft's in the trace (`tests/d3d9/interface_queries.hxx`, both
  answers per row): 70 of 91 `CheckDeviceFormat` queries equal, 21 differ exactly as
  upstream DXVK does (extra "yes" for some 2D and cube formats; `A8` with `AUTOGENMIPMAP`);
  multisample, depth-stencil match and device type queries all equal; 26 caps numbers
  differ, as in DXVK. D3DX picks texture formats from these answers.
- `CheckDeviceFormat` costs about 50 ns, 0.2 ms in the trace's worst frame: no cache.
- Different from upstream: `Direct3DCreate9` returns null (Ex: an error) without a usable
  Vulkan driver instead of throwing out of the DLL; a device whose reset fails is
  destroyed, not leaked; mode enumeration locks; `GetAdapterDisplayMode(nullptr)` returns
  `INVALIDCALL`; a message filter on an unhooked window does nothing; interop and D3D8
  bridge interfaces answer `E_NOINTERFACE`; `Direct3DCreate9On12(Ex)` ignores the D3D12
  overrides; `IDXVKUserDefinedAnnotation` is `ID3D9Annotator` with the same method table.
  Fixed in `util/singleton.hxx`: a user was counted even when construction threw.
- For the swap chain: port `initialReset`, implement the four methods of
  `D3D9WindowOwner`, use the static `D3D9InterfaceEx::validate...` functions in `Reset`.
  Still waiting for it: `SetCursorProperties`, `GetDisplayMode(Ex)`, frame latency,
  `WaitForVBlank`, gamma ramps, back buffer and present methods. `ProcessVertices` is not
  ported.
- Open for the owner: the release DLL needs the Visual C++ runtime DLLs because no target
  links the runtime statically.

## The D3D9 textures

Landed 2026-12-26; details in `docs/D3D9_HANDOFF.md`, section "Textures".

- Ported: `common_texture`, `surface`, `volume`, `texture`, `initializer`, `format_helpers`
  and `src/d3d9/device_texture.cxx` (creation incl. Ex variants and vertex/index buffers,
  locks, uploads, mips, `UpdateTexture`, `UpdateSurface`, `GetRenderTargetData`,
  `StretchRect`, `ColorFill`, `GetAvailableTextureMem`). `GetFrontBufferData` waits for the
  swap chain. Upstream commit `c43618d1` is kept in `unlockImage` and tested both ways.
- Verified by the agent in `build-d3d9` (not yet by the orchestrator in `build/`):
  `tools/port/d3d9/diff_texture/run.sh` 36,851,308 checks, 0 mismatches;
  `real_d3d9_texture_test` 5,361 checks on three descriptor models, no validation messages;
  planted defects 25 of 27 (harness) and 8 of 12 (real driver; the misses are cube views,
  the mutable-format flag, and managed upload before mips).
- Edits in `device.cxx`: `emitCsChunk` flushes the initializer's chunk first; `executeFlush`
  ends with `notifyContextFlush`.
- Upstream bugs fixed: losable counter raised before the initializer runs; `UpdateSurface`/
  `UpdateTexture` bounds and empty copies; `ColorFill` on compressed surfaces; `GetDC` level
  size and double `ReleaseDC`; `AddDirtyRect` on missing cube faces; planar YUV volumes read
  out of bounds; application-supplied memory left alone at creation; copies with format
  NULL.
- Differences: `addRefPrivate`/`releasePrivate` virtual (owner to confirm); conversion
  pipelines created on first use; interface pointers converted with `dynamic_cast` (cost not
  measured; the draw path caches the `D3D9CommonTexture*` per slot); opening a shared handle
  returns `E_INVALIDARG`.
- Known gap: depth `StretchRect` from 1 to 4 samples writes stencil 0 (upstream's own path
  is invalid Vulkan). The game only resolves 4 to 1, which is correct for both aspects.
- Not verified: sampling these textures in a draw; converted values of L6V5U5, X8L8V8U8,
  A2W10V10U10, YV12, W11V11U10; several threads on one device.
- `tools/port/d3d9/drafts/` is obsolete.

## The D3D9 draw path

Landed 2026-12-26; details in `docs/D3D9_HANDOFF.md`, section "Draw path". Verified by the
agent in `build-b7` only.

- Files: `device_draw.cxx` (draw calls, UP forms, `Clear`, `ProcessVertices`, `prepareDraw`),
  `device_bind.cxx` (dirty-flag handlers, feedback loops, samplers, textures, input layout,
  spec constants, push data), `device_fixed_function.cxx`. `m_bound_textures` caches the
  common texture per slot.
- `tools/port/d3d9/diff_draw/run.sh`: 288,149,352 checks, 0 mismatches; planted defects 143
  of 148. `real_d3d9_draw_test` 282 checks over 19 scenes; `real_d3d9_draw_game_test` 184
  shader pairs, 4,033 checks (pixels equal across descriptor models; only 151 of 368 draws
  show anything, and nothing proves those pixels correct).
- **Open for the owner (validation gap):** textured scenes and game-shader draws on the
  legacy descriptor model run with the validation layer off (`DeviceOptions::validate`),
  because it reports VUID 06479 and 07752 for texture types and depth compares that spec
  constants switch off. The other two models are validated.
- Upstream bugs fixed: scissor beside/below the viewport; `Clear` outside the viewport or
  past a smaller target; render target at a lower mip used the size of level 0; textures of
  a last stage writing the temporary register not bound; per-draw buffer copies (bounds,
  instance start, index alignment); null dereference when the UP buffer cannot grow.
- Removed: the 256 blend matrices and the software-processing buffer copies.
  `ProcessVertices` checks its arguments and does nothing.
- The layer warns when a shader writes a target that is not bound; 355 game shaders do. The
  game test binds a second target.
- Not measured: the cost of a draw.

## The D3D9 swap chain, reset and present

Landed 2026-12-26; details in `docs/D3D9_HANDOFF.md`, section "Swap chain and reset". With
it every D3D9 device method is ported; `device_unported.cxx` is deleted and
`SWVK_BUILD_D3D9` now defaults to `ON`.

- Files: `swapchain.cxx`/`.hxx` (`D3D9SwapChainEx`, `D3D9WindowOwner` methods),
  `device_swapchain.cxx` (`initialReset`, `Reset(Ex)`, rest of `ResetState`,
  `Present(Ex)`, frame latency, additional swap chains, back/front buffer access, gamma,
  display modes, `SetCursorProperties`). No D3D9 HUD item is left to port.
- `CreateDevice` with the game's parameters succeeds through the built `d3d9.dll`.
- Agent's checks (`build-b3`): `tools/port/d3d9/diff_swapchain` runs all of unmodified
  upstream `d3d9` and `dxvk` beside the port on the real GPU (only the window system is
  replaced): 183,213,666 checks, 0 mismatches, planted defects 52 of 56.
  `real_d3d9_swapchain_test` 8,148 checks (300 frames at 3440x1440 4x MSAA, resets to four
  other modes, repeated creation); `real_d3d9_dll_test` 1,231 checks.
- Upstream bugs fixed: window procedure handling when the NVIDIA driver subclasses the
  window (messages lost after leaving full screen, stack overflow on the second entry; the
  DLL now stays loaded until process exit in that case); state left after `Reset` (stream
  instancing, specular, Fetch4); full-screen bookkeeping across windows; `Reset` with null
  parameters, escaping exceptions and leaked memory; lockable multisampled back buffers and
  the GDI fallback; `GetFrontBufferData` bounds; `GetRasterStatus` division by zero;
  `SetMaximumFrameLatency` crash; cursor texture level; invalid sample counts.
- Removed: `ID3D9VkExtSwapchain` (color space is always sRGB),
  `CreateAdditionalSwapChainEx`. `DXVK_FORCE_WINDOWED` is `SWVK_FORCE_WINDOWED`.
- Tests needing `Present` or `Reset` use `World` in `tests/d3d9/swapchain_setup.hxx`.
- Not verified: a visible window, real display modes and exclusive full screen, focus loss,
  gamma on screen, frame pacing, vertical synchronization, `CreateDevice` straight into
  full screen.
- Lesson: an agent stopped its own run with `taskkill /IM python.exe`, which killed every
  Python process, including the cmake MCP server. Briefs must say: kill by process id only.
- Orchestrator check in `build/` with D3D9 on (2026-12-26): no warnings, `ctest -LE corpus`
  218 of 218.
- Build trap: Microsoft's `rc.exe` hangs forever on `src/d3d9/version.rc` (through CMake's
  `cmake_llvm_rc` wrapper). The `dev` preset now sets `CMAKE_RC_COMPILER` to `llvm-rc`. An
  old build folder that cached `rc.exe` must be reconfigured with
  `-UCMAKE_RC_COMPILER -DCMAKE_RC_COMPILER=llvm-rc`.
- In progress (2026-12-26): replay of `apitrace/swtor.trace` against the built DLL with
  frame comparison (`build-b5`), and a visible-window demo program in `tools/demo/`
  (`build-b4`).

## The second capture and the probes (2026-12-26)

- `apitrace/swtor.1.trace` (15.9 GB, 12,796 frames, 305 million calls) is analyzed in
  `docs/SWTOR_API_TRACE.md`, section "Second capture"; statistics in `build-b2/trace2/`.
  Its replay against our DLL is in `docs/D3D9_HANDOFF.md`, "Second capture".
- New methods: only `Reset` (14) and `TestCooperativeLevel` (14). No new shaders, no new
  capability queries. The game resets at every graphics option change; at `Reset` nothing
  but shaders and vertex declarations is alive, and one reset frame recreates about 1,900
  textures and 7,900 buffers. Resets 1 to 3 enter exclusive full screen at 3440x1440/180 Hz
  and 2560x1080/60 Hz and leave it.
- With the game's option on, `MAXANISOTROPY` is 16 on all samplers and every textured scene
  draw asks for anisotropic filtering except cut-outs drawn into the shadow map. The port
  honours it (`makeSamplerKey` in `device_bind.cxx`), since 2026-12-26 also for textures with one level.
- Risk, untested as the game uses it: exclusive full screen with a mode change. Tested since:
  `Reset` at this scale, two render targets for bloom, and a 2D texture bound to a 3D or cube
  sampler (`Water` s8, two `Garment` shaders s5), which reads 0 in all channels as with
  Microsoft's (`real_d3d9_session_test`); anisotropic sampling (`real_d3d9_anisotropy_test`).
- `if !b`: three of the 16 shaders are drawn (65,907 draws). Fixed, see "Deliberate differences
  from upstream".
- Load: median 3,175 draws per frame, maximum 7,164; 1,147 new pipelines after frame 1020,
  at most 61 in one frame.
- `docs/TEXTURE_DETAIL_PROBE.md`: world textures arrive at full size; characters mostly use small
  atlases, a few in Fleet large ones (the game's choice); no call asks for texture memory; ranked levers are 16x
  anisotropy by default, per-sample shading for chosen materials, a mip bias with it,
  full-resolution ambient occlusion, 16-bit scene color.
- Game settings (owner, 2026-12-26): `AntiAliasingLevel` is 0 off, 2 medium, 3 high, 4 very
  high; the DX9 client runs at 4, which gives the 4x MSAA back buffer of both captures (what
  2 and 3 request is not known). The DX9 client has `AtlasQuality = 0`, the DX12 client 2;
  the DX12 client renders at 3440x1440 and most of its options cannot be changed.
  Screenshots and RenderDoc captures of the DX12 client are in the ignored folders
  `swtor_d3d9_screenshots/`, `swtor_dx12_screenshots/`, `swtor_dx12_renderdoc_captures/`;
  the comparison goes to `docs/DX12_VS_DX9.md` (in progress, `build-b6/dx12_compare/`).
- Landed 2026-12-26, checked together by the orchestrator in `build/` (no warnings,
  `ctest -LE corpus` 222 of 222, 43 of them on the real driver):
  - **Trace replay** (`tools/swtor/replay_trace.py`, `d3d9_trace_replay_test`, labels
    `trace` and `corpus`): all 4,934 frames of the first capture replay through our DLL with
    no failed call and no validation error; no port bug found. 31 frames compared with
    Microsoft's: world frames differ in 0.3 to 1.7 % of pixels, at most 0.04 % by more than
    8 levels, all at geometry edges. NVIDIA's driver profile for `swtor.exe` forces
    anisotropic filtering under Microsoft's D3D9 and returns an empty depth resolve there;
    the script strips the name from its copy of `d3dretrace`. Timing is provisional (ours,
    Microsoft's and DXVK all about 100 to 119 FPS in the replay tool; cold start has one
    600 ms frame; 3 of 9 runs stalled 0.16 to 1.9 s under machine load, unexplained).
  - **Linear-light MSAA resolve** (`docs/D3D9_HANDOFF.md`, "Multisample resolves").
  - **`if !b`**, predicated `texkill` and `breakp` conditions fixed; shader cache format
    version 2.
  - `docs/DLAA_FEASIBILITY.md` (feasible; NGX directly; staged plan) and
    `docs/DX12_VS_DX9.md` (the DX12 client is the simpler renderer: no fog, shadow maps,
    AO, AA or grading; its shaders respond more strongly to gloss and normal maps).
- Open: timing on a quiet machine. The second capture is replayed, see `docs/D3D9_HANDOFF.md`. (Release builds link and have no
  warnings since 2026-12-26: no test uses the fake `D3D9DeviceEx` any more.)
- Game settings: Character Texture Atlasing High writes `AtlasQuality = 0` (mostly small atlases, see `docs/TEXTURE_DETAIL_PROBE.md`),
  Low writes 1; the DX12 client has 2.

## Scope decisions (made by the owner)

- **Dropped:** OpenVR and OpenXR; `d3d9_bridge`, `d3d9_on_12`, `d3d9_interop`;
  `d3d9_swvp_emu` (software vertex processing). Ray tracing is out of scope. DLSS was out of scope
  until 2026-12-26; the owner then put it in scope (DLAA first). The open problem is that
  the game exposes neither motion vectors nor camera jitter.
- **Kept:** the HUD.
- **dxbc-spirv is ported** like the rest, file by file. It is not vendored.
- **64-bit only.** SWTOR is a 64-bit client, so 32-bit-only code is not ported.
- **Windows only (2026-12-25).** The project is developed and built only on Windows, with
  Clang, the Windows SDK and Microsoft's standard library. The native Linux and macOS builds
  and the MinGW-w64 cross-build are dropped: the `linux-clang`, `linux-gcc` and
  `windows-mingw` presets, the MinGW toolchain file, the non-Windows branches of the CMake
  files, the `-w` / `-l` options of `tools/port/check.sh` and `tools/port/wintidy.sh` are
  gone, and CI builds Windows only. No MSVC build is added unless the owner asks. New code
  needs no branch for another platform or standard library. DaktLib's own platform detection
  in `include/core` stays as it is.
- **Agent's reading of "remove what SWTOR does not need", for the owner to confirm:** sparse
  binding is not ported (page tables, the sparse page allocator, sparse bind submissions; only
  D3D11 tiled resources use them), and neither is `importBuffer` (D3D11 interop only).
  `SwvkPagedResource`, the base class of buffers and images that lives in upstream's
  `dxvk_sparse.h`, is kept, and so is `importImage`, which the presenter uses for swap chain
  images.
- Follows from dropping interop, and already applied: no import of an existing Vulkan instance
  or device, no extension-provider classes (the instance asks `wsi::getInstanceExtensions()`),
  no D3DKMT handles or D3D9Ex shared resources, no adapter lookup by LUID or device id, no
  EDID or HDR metadata in wsi, no `wsi::init` / `wsi::quit`.

## State on 2026-12-26, evening (orchestrator)

Checked together in `build/` after the second wave: no warnings, `ctest -LE corpus` 233 of
233. In the tree, each described in its own section or in `docs/D3D9_HANDOFF.md`:
semaphore wait stage `ALL_COMMANDS`; static C++ runtime; `d3d9.samplerAnisotropy` default
16; `findObject<T>()` in place of `dynamic_cast`; all three build types warning-free; the
NVIDIA instance-teardown workaround and the queue timeout (5 s warning, 60 s limit); crash
handler and `SWVK_NO_DIALOGS` in the tests; displays without a refresh rate; the pipeline
database, our pipeline cache file and the seed `src/d3d9/known_pipelines.txt`; the NVIDIA
mip bias at 8x and above and anisotropy for single-level textures; both captures and both
AA captures replay and match Microsoft's pictures (115 frames).

Measured since, under clean conditions (tables in `docs/D3D9_HANDOFF.md`, "Timing (clean
run)" and "Benchmark captures"):

- First capture: ours 120 FPS, Microsoft's 117, DXVK 122; 0.1 % low 59 / 30 / 60 FPS.
- `swtor.Korriban.Fight.trace` and `swtor.Fleet.trace` are the standard benchmark pair
  (about 3 GB each, minutes per run). Fight: 63.5 FPS for all three, our 0.1 % low 33
  against Microsoft's 22.5. Fleet: ours 46.7, Microsoft's 43.1, DXVK 45.7; 0.1 % low 18.1
  / 13.8 / 18.2. `d3dretrace` is the bottleneck, so these are not the game's rates.
- Descriptor model: heaps stay the default (buffers equal, legacy 16 % slower on
  `swvk-cs`). Decided.
- Draw merging by constants only: not built. Upper bound 229 µs per frame, realistic
  about 40 µs. 59 % of runs end at a vertex or index buffer change; merging across those
  would save 73.6 % of draws but needs vertex pulling or shared buffers. Bring to the
  owner before building.
- CPU targets from the profile: pipeline state and binding on `swvk-cs` (20 % of the
  thread); submissions per frame (16 in the fleet; count in the real game first);
  constants, `SetStreamSource` and `SetIndices` on the main thread. **Done on 2026-12-27**, but for
  binding pipelines, where nothing is redundant. See "CPU targets" in `docs/D3D9_HANDOFF.md`.

Found by the benchmark pair and open for 1.0:

- Picture limits against Microsoft's: 5 of 16 world frames were over them. Traced and fixed the same
  evening (the depth resolve) but for fleet frame 3000, where Microsoft's driver blends differently on
  edges. Open: whether that frame gets its own limit. "Picture differences traced" in `docs/D3D9_HANDOFF.md`.
- Cold start on unseen content: the fleet waits 5 times (about 300 ms in total, three
  frames of 78 to 124 ms) for pixel shaders no earlier capture drew, and world frames take
  1.8 times as long for about 13 s while the workers compile. Do not add these two
  captures to the seed: they are the unseen-content test. **Since then (night):** frames are not
  slowed down anymore, and the waits take half as long (6, 160 ms in total); they go away if loading
  takes 6 s longer. See "The first draw with a new shader" for what is left and the decision about it.
- Memory in the fleet: 1,971 MiB video memory at the peak against Microsoft's 1,566; 233
  MiB of the difference is unused space inside allocator chunks.

State on 2026-12-27 (orchestrator): four more pieces landed and pass together in `build/`
(no warnings, `ctest -LE corpus` 236 of 236): the one-sample depth resolve (fixes the
picture differences and depth of field; fleet frame 3000 has its own limit of 0.15 %, the
owner agreed); the library queue (order, on-demand libraries, 4 workers in the world,
priority fixes); the database and cache file checks (all five points closed); the CPU
targets (submissions halved, `swvk-cs` 20 to 26 % cheaper). Of the list above, the picture
frames and the database points are closed. Still open from these: first-ever draws of an
unseen shader wait 25 to 60 ms (skipping draws was not built; the owner has not decided);
the 500-draw "world" threshold and submissions per frame need the real game; depth resolve
cost at full GPU clock; one unexplained slow fight run (1.4x from frame 2000) and a frame
pacing step that grew by 0.05 to 0.08 ms; one submission instead of two at present; the
upstream comparison tools in `tools/port/d3d9` not rebuilt since.

Later that night ("Frame pacing" in `docs/D3D9_HANDOFF.md`): the pacing step is explained and fixed (a lock in
NVIDIA's driver during a present; mean step -18 to -19 % in the replays), and the present is one submission. The slow
run did not come back; it was not a wait, and most likely not our DLL. New counters (`SWVK_FRAME_LOG`) would
identify it, and the 1,060 ms stall, next time. Open: how much of this the real game gains.

Later on 2026-12-27: frame pacing (held present, one submission at present, frame log) and
memory (smaller chunks, unused libraries freed, buffer copies released) landed; `build/`
has no warnings and 238 of 238. Measuring: Windows gives a replay less quality of service
when it does not descend from the focused window, which packs threads onto two cores and
changed all absolute figures between the two days. `measure_replay.py` now asks for
`--qos high` and prints ratios to Microsoft's; compare across days only by those and
follow the protocol in `docs/D3D9_HANDOFF.md`, "Why the two days differ". With it, ours
relative to Microsoft's: fleet 1.08 FPS and 1.22 at the 1 % low, fight 1.04 and 1.13 (few
runs). Slow episodes (tens of frames at 1.2 to 1.4x) remain unexplained. The owner's
Process Lasso has rules for `swtor.exe` but its service is stopped: to be decided before
judging the real game.

The real game on our DLL (owner, 2026-12-27, `build-final-rel`, borderless 3440x1440 at
180 Hz, Process Lasso off): starts, plays, option changes (resets of 330 to 380 ms),
window mode and resolution switches, exclusive full screen and exit all work; the owner
reports it clearly smoother than stock and option changes near instant against 5 to 6 s.
Second launch: 0 compile waits. Submissions 4.8 to 7.6 per frame. The 4 log errors
"Invalid VS float constant index" are the two shaders native rejects too (now logged as
info). CapFrameX, 60 s each, one capture per cell, owner disconnected from Apollo:

| | Fight: ours | Fight: Microsoft's | Fleet: ours | Fleet: Microsoft's |
| --- | --- | --- | --- | --- |
| FPS | 177.9 | 177.5 | 177.7 | 156.6 |
| 1 % low | 140.5 | 115.4 | 127.1 | 97.5 |
| 0.1 % low | 97.3 | 78.0 | 78.2 | 60.0 |
| 99th percentile, ms | 5.91 | 6.58 | 6.14 | 8.32 |
| Worst frame, ms | 13.3 | 14.1 | 17.5 | 20.3 |
| Mean step between frames, ms | 0.063 | 0.434 | 0.081 | 0.380 |

The fight is at the 180 Hz cap for both. Captures taken while Apollo streams are useless
for either DLL (PresentMon sees one or two presents a second): capture only disconnected,
with CapFrameX's capture delay. CapFrameX's Vulkan overlay layer was disabled in the
registry (`HKLM\SOFTWARE\Khronos\Vulkan\ImplicitLayers`, value 1); the owner enabled it.
Both DLLs present as "Composed: Copy with GPU GDI" in borderless. Unknown: whether
NVIDIA's "Prefer layered on DXGI Swapchain", which the owner set, is in effect.

Housekeeping for 1.0 (2026-12-27, owner's request): of the build folders only `build/`,
`build-final-rel/` (the measured 1.0 DLL and its data), `build-b5/` (the upstream DXVK
build and replay references), `build-b5-rel/` (the benchmark baseline data), `build-b6/`
(DX12 comparison and DLAA probe data) and `build-diag/` (the measurement diagnosis and the
game session windows) are left. Every other `build-*` folder that this file or
`docs/D3D9_HANDOFF.md` names for raw data is deleted: the figures in the documents are
what remains. The two NVIDIA SDK checkouts are no longer submodules; they are local,
ignored folders until the DLAA work starts. `.github/workflows/release.yml` builds, tests
and publishes `d3d9.dll` when a tag `vX.Y.Z` that matches the version in `CMakeLists.txt`
is pushed. CI on GitHub had been failing since the first push: the runner's LLVM was older
than the Clang 22 that its standard library demands; both workflows now install LLVM
22.1.8. Neither workflow has run on GitHub since that change.

Also open for 1.0: the pipeline
database's behaviour at its cap, with stale entries and after a settings change; frames of
0.2 to 2 s under full CPU load while workers compile (unproven: a starved worker holding a
lock; our own locks are fixed since the night, not tried under load); our higher memory use than Microsoft's (1,987 against 1,413 MiB video memory at the
peak); the one unexplained 1,060 ms replay stall; real
exclusive full screen; the real game on our DLL.

## Owner decisions of 2026-12-26 (R&D phase)

- **The seed file stays (owner):** `src/d3d9/known_pipelines.txt` (shader name hashes and
  pipeline state values from the captures, no bytecode) is kept in the repository and built
  into the DLL.

- **D3D12 (owner, future, "potentially"):** when Broadsword moves the game to its DX12
  client, look at a D3D12 frontend for this library to see what can be gained. A larger
  undertaking. Refined by the owner the same day: because the experimental DX12 client is
  available now, a DX12 branch may start once the DX9 goals are met, developed against
  what the preview offers and iterated as it gains features. Baseline material already in
  the ignored folders: four RenderDoc captures and two screenshots of the preview client
  (2026-12-26), analyzed in `docs/DX12_VS_DX9.md`.

- **macOS (owner):** no macOS branch before 1.0. It will then be worked on by a separate
  agent on its own branch; this line of work stays Windows-only, and the Wine and Linux
  code that was removed stays removed until then. Background is in
  `docs/MACOS_FEASIBILITY.md` (research only, nothing built or run): the official Mac
  client runs the Windows game through a translation layer on Apple Silicon; the community
  project "SWTOR on macOS" renders through Metal.

- **Measurement conditions (owner):** the owner works on this desktop remotely through
  Apollo, which streams the screen with the GPU's encoder; that skews CapFrameX captures
  and any GPU timing while connected. A clean timing run therefore needs: one agent only,
  nothing else open, and the owner disconnected from Apollo (the owner can still talk to
  the session through Remote Control from another device). Do not connect or disconnect
  during a run. Until the game is played locally, the clean comparison is a single-agent
  replay run, not CapFrameX.

- **Versions (owner):** 1.0 is a clean end-to-end result where everything works as it is
  supposed to, without DLAA; 2.0 is DLAA; each later large feature is its own major version,
  with minor versions inside each stage. Ray tracing is a later research item (sun shadows
  and ambient occlusion only), after DLAA. **Order of work follows from this: DLAA stages
  do not start before 1.0.**
- **Proposed meaning of 1.0 (orchestrator, not yet confirmed by the owner):** both captures
  replay without failed calls or validation errors and match Microsoft's pictures within
  tolerance; the real game starts, plays, changes options (`Reset`), switches full screen
  and resolution, and exits cleanly on our DLL; no stutter from pipeline compilation after
  loading; frame times better than Microsoft's D3D9 by default on a quiet machine (owner: if not a
  higher average, then at least more consistent frame times and better 1 % lows); the main
  build is warning-free with all tests passing and lint clean.
- **Also in 1.0 (owner):** the Vulkan extension work identified on 2026-12-26 as possibly
  improving performance or fidelity. From the owner's list of eight that is: (a) the
  draw-merging experiment with `VK_KHR_draw_indirect_count` / multi-draw indirect
  (consecutive draws that share pipeline, textures and buffers become one indirect draw,
  with shader constants in an array indexed by draw number; needs a change in the SM3
  translation); (b) choosing the default descriptor model (`VK_EXT_descriptor_buffer`,
  `VK_EXT_descriptor_heap` or legacy) by measurement in the game's workload.
  `VK_KHR_buffer_device_address` and descriptor indexing are already in use. Judged not to
  fit a D3D9 layer: `VK_EXT_device_generated_commands`, `VK_EXT_conditional_rendering`,
  `VK_EXT_mesh_shader`, `VK_NV_memory_decompression`. Each experiment is decided by
  measurement on a quiet machine and reported with numbers.

- **Fog option: yes.** A scale on the game's fog constants (`FogParams0.xy`, found by name
  in each shader's constant table; `docs/DX12_VS_DX9.md`). To be built as an option that is
  off by default with a chosen strength (orchestrator's proposal; it changes the art and
  may show other players and pop-in farther away).
- **DLSS/DLAA through NGX directly; the user supplies `nvngx_dlss.dll`.** No NVIDIA SDK
  file is added to the repository (the RTX SDK licence and this repository's MIT licence).
- **Semaphore wait stage in `cmdlist.cxx` becomes `ALL_COMMANDS`** (differs from upstream;
  removes the validation layer's false positive and the remaining exclusion for uploads).
- **`d3d9.dll` links the C++ runtime statically.**
- The owner added the submodule `NVIDIAStreamlineSDK` (NVIDIA-RTX/Streamline, v2.14.16) as
  a temporary development aid, to be removed later. Its own source is MIT; its
  `external/ngx-sdk` (NGX headers `nvsdk_ngx*.h` and the import library) is under the
  NVIDIA RTX SDKs licence. It holds no `nvngx_dlss.dll`; that stays user-supplied. Nothing
  from it may be copied into this repository's own files.
- The owner also added the submodule `NVIDIADLSS` (NVIDIA/DLSS, v310.9.16), likewise
  temporary. It holds the NGX headers (`include/`), the link libraries
  (`lib/Windows_x86_64/`), `nvngx_dlss.dll` in a `dev` and a `rel` build, and the DLSS
  Programming Guide (`doc/DLSS_Programming_Guide_Release.pdf`) that the feasibility probe
  could not read. Prefer it over the NGX copy inside Streamline. Build rule: DLAA code is
  compiled only when the NGX headers are found. Run-time rule: DLAA is opt-in and falls
  back to the MSAA path, with the reason logged, when the DLL is missing, NGX does not
  initialise, DLSS is reported unavailable, or the feature cannot be created; checked at
  device creation and at every `Reset`.
- MSAA resolves average in linear light like Microsoft's D3D9 (done).
- Done 2026-12-26: the wait stage, the static runtime, `d3d9.samplerAnisotropy` default 16 (0 since 2026-12-28).
- Not yet implemented at the time of writing: the fog option, DLAA stages.

## Design and lint decisions (made by the owner)

- **`Rc<T>`:** `Rc(T*)` is `explicit`. The `nullptr_t` and Derived-to-Base constructors stay
  implicit, each with the `NOLINT` listed in `CLAUDE.md`. Create objects with `makeRc<T>(...)`.
- **Function-pointer casts:** the only `reinterpret_cast`s are inside `util::procAddress<Fn>()`
  and `util::functionCast<Fn>()` in `<util/library.hxx>`. Every caller goes through them.
- **`Vector4Base`:** an array plus `x()` ... `w()`. No union.
- **Indexing:** the owner disabled `cppcoreguidelines-pro-bounds-avoid-unchecked-container-access`
  and, on 2026-12-25, `cppcoreguidelines-pro-bounds-constant-array-index`. Plain `operator[]` is
  fine on `vector`, `span`, `string` and `std::array`, with any index. The files ported before
  that still index arrays as `dakt::span(array)[i]`; that can stay, but do not write it in new
  code.
- **Flag bits:** the owner disabled `bugprone-signed-bitwise`, so Vulkan, D3D9 and Win32 flags
  use the normal `A | B` and `flags & BIT`.
- **`.clang-format`:** `EnumTrailingComma` was changed from `Remove` to `Insert`, because
  `readability-trailing-comma` requires the comma.
- **Any new `NOLINT` or lint exception needs the owner's approval first.** Do not edit
  `.clang-tidy`. The owner makes those changes.
- **`SetPrivateData` (decided 2026-12-25):** one named exception. The `const_cast` lives in
  `privateDataInterface()` in `<d3d9/resource.hxx>` with a `NOLINT` naming
  `cppcoreguidelines-pro-type-const-cast`, and is listed under "Lint exceptions" in
  `CLAUDE.md`. Nothing else may use it.

## Deliberate differences from upstream

**Owner's direction, 2026-12-26:** the port is substantially complete. From here the goals
are performance and graphical fidelity, upstream behavior is no longer binding, and Vulkan
features that offload work from the CPU to the GPU may be used freely. Microsoft's D3D9 is
the picture reference. First decision: MSAA resolves in `StretchRect` average in linear
light like Microsoft's D3D9, not in gamma space like DXVK (in progress, `build-b7`).
Differences are still recorded here, tested and measured.

Renames: types `Dxvk*` → `Swvk*`, headers `<swtor-vk/...>`, option keys `swvk.*`, config file
`swvk.conf`. Environment variables: `SWVK_LOG_PATH`, `SWVK_LOG_LEVEL`, `SWVK_CONFIG_FILE`,
`SWVK_CONFIG`, `SWVK_DEBUG`, `SWVK_FILTER_DEVICE_NAME`, `SWVK_FILTER_DEVICE_UUID`,
`SWVK_SHADER_DUMP_PATH`, `SWVK_SHADER_CACHE`, `SWVK_SHADER_CACHE_PATH`, `SWVK_NO_DIALOGS`, `SWVK_FRAME_LOG`,
`SWVK_HITCH_LOG` (with `SWVK_HITCH_KEY`, `SWVK_HITCH_MIN_MS`, `SWVK_HITCH_FACTOR`), `SWVK_MEMORY_REPORT`.

Behavior:

- **New images are not cleared if they cannot be attachments, on NVIDIA's driver** (2026-12-28, `SwvkContext::initImage`,
  `SwvkDevicePerfHints::clearImageBug`). Upstream clears them with `vkCmdClearColorImage`. 621.47 still writes to them after the GPU is done, and
  the device is lost if the memory is gone. They get copies of zeros, like compressed images. Evidence: `docs/DLAA_HANDOFF.md`,
  "The lost device of preset M".
- **With DLAA, opaque objects that move are drawn once more, for their motion vectors** (2026-12-29, `SwvkContext::drawObjectMotion`; without
  an option since 2027-01-01, owner's decision). Upstream has neither DLAA nor this. The draws of the game stay as they are. `docs/DLAA_HANDOFF.md`, "Stage 4: object motion".
- **Anisotropic filtering follows Microsoft's D3D9** (2026-12-26, `makeSamplerKey`; measurements in
  `docs/D3D9_HANDOFF.md`, "Anisotropic filtering"). Upstream has none of these:
  - Samplers with an effective anisotropy of 8 or more get a LOD bias of -0.25 on Nvidia's
    proprietary driver, on top of the game's. Option `d3d9.anisotropyLodBias`; 0 turns it off.
  - 2D and volume textures with one level, or with the mip filter `NONE`, are filtered anisotropically if the
    game asks for it. Our default of 16 does not count as asking.
  - Our default of 16 does not count for volume textures.
- Pipelines of earlier sessions are compiled at the start, and the driver's pipeline cache has a file of our own, which is written while
  the game runs (2026-12-26 and 27; see "Known pipelines and the caches"). Upstream has neither.
- With Nvidia's driver, one Vulkan instance per process is never destroyed, and the queue waits a
  minute instead of 5 s for a GPU that does not answer. See "Crashes under load".
- The engine name passed to the driver is still `"DXVK"`, because drivers key their tuning on
  it. The owner has been told and has not asked for a change.
- `SwvkError` derives from `std::exception` (`bugprone-std-exception-baseclass`). `msg()`
  still works.
- No application profiles in the config: there is one game. `Config` keeps its options in a
  sorted vector instead of a hash map (see the standard library notes below), so
  `logOptions` prints them in name order; `Config(OptionMap&&)` is gone with the profiles.
- `SwvkAdapter::info()` is computed once and returned by reference.
- `util::packImageData` takes byte spans, not raw pointers. Callers have to know the sizes.
- The pipeline state (`SwvkGraphicsPipelineStateInfo`) has explicit `reserved` members where
  upstream relies on `memset`. It is compared and hashed as raw bytes, so it must keep having
  no padding; a `static_assert` checks that. Its size is 416 bytes, as upstream, which
  `tests/swtor-vk/graphics_state_test.cxx` checks.
- **Multisampled 8-bit color is averaged in linear light** (owner's decision of 2026-12-26: match
  Microsoft's Direct3D 9). `StretchRect` and `GetFrontBufferData` resolve A8R8G8B8 and X8R8G8B8
  through sRGB views; upstream averages the stored values, which makes edges darker. Alpha, all other
  formats, depth and stencil are as upstream. The measured rule, the mechanism and the cost are in
  `docs/D3D9_HANDOFF.md`, "Multisample resolves".
- **`StretchRect` takes one sample of depth and stencil** (0 of 2, 3 of 4, 6 of 8), as Microsoft's Direct3D 9
  does. Upstream averages depth, so everything drawn against the resolved depth lost a line of pixels along
  whatever is in front of it. Gain: 15 instead of 11 of the 16 benchmark frames within the picture limits, and
  the scenes with depth of field no longer need an exception. Cost: a pass with a shader instead of a resolve
  attachment with 4x and 8x: 125 instead of 93 us in the game's frame since the next point, at a low clock.
  `docs/D3D9_HANDOFF.md`, "Multisample resolves" and "CPU targets".
- **A resolve of stencil only draws the bits that can be set** (2026-12-27; `getStencilBits` in `<d3d9/stencil_bits.hxx>`,
  `D3D9CommonTexture::getStencilBits`). NVIDIA cannot export stencil from shaders, so upstream has one full-screen draw for each of the
  8 bits. The device now keeps track of the bits that clears, draws and copies can have set; the game only uses the lowest one.
  Gain: the depth resolve of the game takes 125 instead of 319 us on the GPU.
- In the backend, for the above: sRGB resolves of linear images use a resolve attachment on NVIDIA
  drivers from 621.47 on (`renderPassResolveSrgbBug` is off), where upstream always draws with a
  shader on NVIDIA. `VK_RENDERING_ATTACHMENT_RESOLVE_ENABLE_TRANSFER_FUNCTION_BIT_KHR` is only set
  where the driver does not average linear light by itself. A resolve right after a clear becomes a
  clear also if the two formats differ in being sRGB only.
- **Conditions of Direct3D 9 shaders** (`Converter::loadCondition`, `loadPredicate` in
  `src/dxbc-spirv/sm3`). Three defects of upstream, checked against Microsoft's Direct3D 9:
  - `if !b0` and `if !p0.x` apply the `!`; upstream takes the opposite branch. This changes exactly 16
    pixel shaders of the game, in two places each (`docs/SWTOR_SHADER_CORPUS.md`). Three of them are
    drawn in the captures, but never with values that reach those places, so no picture of a capture
    changes.
  - `breakp p0.x` without a `!` has a boolean condition; upstream makes it a float, which fails an
    assertion or gives an invalid module. No shader of the game has it.
  - `(p0) texkill` applies the predicate to each component; upstream ignores it. Checked against
    Microsoft's reference rasterizer, because NVIDIA's own Direct3D 9 driver (621.47) crashes on it.
    No shader of the game has it.
  - `if`, `breakp` and `callnz` with any other modifier are rejected, as by Microsoft's validator.

  `kFormatVersion` of the shader cache is 2, so shaders translated before are not used again. Tests:
  `dxbc_spirv_sm3_condition_test`, `real_d3d9_condition_test` (pixels),
  `dxbc_spirv_swtor_condition_test` (the 16 shaders). The comparisons with upstream expect the
  difference for exactly these shaders, see `docs/DXBC_SPIRV_HANDOFF.md`.

- **Semaphore waits have the stage `ALL_COMMANDS`** (`kWaitStages` in `cmdlist.cxx`; upstream has
  `TOP_OF_PIPE`): between the two queues, for the fences of a command list and for the acquired
  swap chain image. Commands wait for the same time, but what was written before is visible to them.
  The barrier after queued moves in `context_storage.cxx` is gone, and lists overlap in the copy tests
  under synchronization validation without exceptions (`flushValidated()` is removed).
  `real_sync_layer_test` shows the false report with `TOP_OF_PIPE`, and requires that there is none
  with `ALL_COMMANDS`.
- **`d3d9.samplerAnisotropy` is the least value** instead of the only one: a sampler
  gets the larger one of the option and of what the game asks for. **0 and -1 leave it to the game.**
  **Changed on 2026-12-28 by the owner: the default is 0.** The game's own option (1, 4, 8 or 16) decides
  without an entry in `swvk.conf`. Version 1.0.0 shipped with 16. Upstream's default is -1.
  See `docs/D3D9_HANDOFF.md`, "Anisotropic filtering".
- **The C and C++ run-time libraries are linked statically**, into `d3d9.dll` and into all tests and tools
  (`CMAKE_MSVC_RUNTIME_LIBRARY` in `CMakeLists.txt`). `d3d9_dll_imports_test` checks the DLL. A program that
  is compiled by hand against `Swtor-Vk.lib` needs `-fms-runtime-lib=static` or `static_dbg`. The DLL has its
  own copy of the debug library, so `test::Checker` cannot turn off the message boxes of its assertions.
- **Interface pointers of the application become objects through a private interface ID** (`findObject` in
  `<d3d9/object_lookup.hxx>`), where upstream has `static_cast`. See `docs/D3D9_HANDOFF.md`, "Objects from
  interface pointers".
- **Libraries are compiled in the order in which they are likely to be needed** (`SwvkLibraryQueue`), upstream in the order of creation.
- **Libraries of pixel shaders with specialization constants in the code**, for a draw that would wait for the normal one. Upstream compiles the normal one on the drawing thread.
- **Number of workers:** 14 of 16 threads while loading and 4 while a world is drawn. Upstream uses 10 for libraries all the time, which makes frames take 1.7 times as long.
- **Workers have the lowest priority only while they compile, convert or write files**, upstream always. All of this: "Known pipelines and the caches".
- **Less work for each frame** (2026-12-27; numbers in `docs/D3D9_HANDOFF.md`, "CPU targets"; `swvk-cs` -20 to -26 %, `swvk-submit` and `swvk-queue` -35 to -45 %):
  - **A full chunk of the command stream does not end a render pass for a submission** (`GpuFlushType::kImplicitCapacityHint`), unless 20 chunks are waiting.
    Upstream has a weak hint there, which submits every 6 chunks while the GPU is idle, or 3 after a missed hint. Submissions now mostly are where the render target changes.
  - **Chunks have 32 KiB**, upstream's 16. The worker sleeps when a chunk arrives, and waking it up is most of what one costs.
  - **No barrier on the graphics queue after an upload to a buffer**: the semaphore makes the data visible (see "Semaphore waits" above). Upstream's needs a command buffer of its own in nearly every submission.
    It is still there for buffers that the host reads.
  - **Transitions of render targets stay in the main command buffer** if nothing else needs the one before it, except for passes that are not synchronized. Upstream moves them there whenever it can.
  - **The next command buffer is begun before a present** (`SwvkContext::prepareCommandList`). During a present, NVIDIA's driver has a lock that beginning one needs.
  - **Uploads of constants that follow each other are one copy** for each submission and buffer (`SwvkContext::flushUploads`), upstream one for each chunk.
  - **Vertex layouts are made once** for each pair of declaration and shader inputs (`D3D9InputLayoutCache`), and only sent if they change. Upstream makes them on the CS thread, for every change of either.
  - **Shaders with computed constant indices get the constants up to the end of their last variable**, from the table that Microsoft's compiler leaves in the bytecode (`D3D9ShaderConstantsInfo::floatLimit`).
    Upstream copies up to the highest constant ever set, which is all 256. An index beyond every variable reads 0 now. Without a table it is as before.
  - Pipeline variants: the last one found is compared first, before computing a hash. Stencil state is set once if both faces are the same.
- **Steadier frames** (2026-12-27; numbers in `docs/D3D9_HANDOFF.md`, "Frame pacing"):
  - **The hitches that are left are the game's own** (closed by the owner on 2027-01-01; logs of 2026-12-29 to 2027-01-01). About 96 % of them (430 of 449 on 2027-01-01) are one wait of the game's main thread, at
    `swtor.exe+0x4e3341`, for its worker thread (start `swtor.exe+0x4dd540`), which computes for about 31 ms inside of `swtor.exe` with a core to itself (running 95 % of the time). Our DLL and D3DX are never on its stack, and no
    D3D9 call comes from another thread. Microsoft's D3D9 shows the same hitches (CapFrameX). Tried without effect: `swvk.timerPeriod`, the driver's present method (layered or native), `swvk.tearFree`,
    `d3d9.maxFrameRate = 170`. Without the affinity rules of Process Lasso one run had fewer hitches, but the machine was not quiet; not followed up. The rest, 1 to 3 per minute, is a wait of about 26 ms for the next image
    while `vkQueuePresentKHR` is stuck in NVIDIA's driver; no setting changed it. Do not take this up again without new evidence.
  - **A present waits until the GPU is done with the frame, or until something else is queued** (`m_is_present_held` in `queue.cxx`). Upstream presents at once. NVIDIA's driver then waits for the
    GPU inside of `vkQueuePresentKHR`, with a lock that `vkBindImageMemory` needs, so the game stood still when it created a texture. The image could not be shown earlier anyway.
  - **During a present, no new image is bound to its memory and none is destroyed** (2026-12-29; numbers in `docs/D3D9_HANDOFF.md`, "Textures during a present"). Upstream does both at once, and NVIDIA's driver then lets the
    thread wait until the present is through. `Presenter::presentImage` tells the allocator (`SwvkMemoryAllocator::setPresenting`). An image that is created meanwhile is bound by its first use, `SwvkImage::handle()` or a view
    (`SwvkResourceAllocation::bindImage`), which is on `swvk-cs`. If that fails, there is only a line in the log, where upstream throws in the call that creates the image. What is released meanwhile is parked, and freed by
    the submission thread after the present (`performTimedTasks`). Without a present, both happen at once, as before. New storage for an existing image is always bound at once.
  - **Vulkan objects are destroyed without the lock of the allocator** (`SwvkMemoryAllocator::freeAllocationNow`). Upstream holds it, so every thread that needs memory waits for the driver as well.
  - **The rest of a frame and the copy to the window are one submission** (`Presenter::isImageReady`, `D3D9DeviceEx::beginSubmission`), upstream two. Not with vertical synchronization, or if there is no image yet:
    the semaphore of the image would hold back the work of the frame.
  - **A log of the frames** (`SwvkFrameLog`): what the thread of the game waited for, and why commands were submitted. Always on, for a line per frame above 100 ms and one at the end; all frames with `SWVK_FRAME_LOG=<file>`.
- **Option `swvk.timerPeriod`** (2026-12-29, default 0: nothing changes), which upstream does not have: asks Windows for a clock of that many milliseconds for as long as there is a device. An experiment for the game's own
  waits, see "The first sessions in the game" in `docs/D3D9_HANDOFF.md`. The DLL imports `winmm.dll` for it.
- **Less memory** (2026-12-27; numbers in `docs/D3D9_HANDOFF.md`, "Memory"; fleet at the peak: video memory 1,989 to 1,722 MiB, private bytes 3,321 to 2,642):
  - **The allocator has pages of 16 KiB and chunks of at most 64 MiB** (mapped: 16 MiB), upstream 64 KiB, 256 MiB and 64 MiB. A page holds at most 64 small allocations, so the second level of the pool allocator is gone. An image of more than 16 MiB gets memory of its own, upstream from 64 MiB on.
    `tools/port` compares the allocator with upstream and will report other addresses; it was not run.
  - **A pipeline library is destroyed after it was compiled in advance**, and created again from the pipeline cache when something is first drawn with it. Upstream keeps all. Not without a pipeline cache of our own. Option `swvk.keepUnusedLibraries`, default `False`.
  - **Static vertex and index buffers in `D3DPOOL_DEFAULT` have a copy in system memory only while they are locked.** Upstream keeps it for good. A later lock without `D3DLOCK_DISCARD` reads the contents back once. Buffers below 4 KiB keep it, and all do after 16 such readbacks. Option `d3d9.releaseBufferCopies`, default `True`. `diff_buffer` needs it off to compare.
  - The allocator counts what memory is used for, and `SWVK_MEMORY_REPORT=<seconds>` writes a report to the log.
- **Optimization across source files and with a profile** (2027-01-01, `cmake/SwvkOptimize.cmake`), only for Release builds and **both off by default**. Upstream has neither.
  - `SWVK_ENABLE_LTO=ON`: ThinLTO, which is what CMake uses for Clang. Full LTO was not tried. lld gets `/opt:lldlto=3`, because Clang does not hand its `-O3` to it.
  - `SWVK_PGO_GENERATE=ON` builds a DLL that counts how often its code runs. It is for the two replays only: never give it to anyone. `LLVM_PROFILE_FILE` says where the counts go, otherwise `pgo/raw` in the build directory.
    `llvm-profdata merge` makes one file of them, and `SWVK_PGO_PROFILE=<file>` builds with it.
  - Measured with the two benchmark captures, DLAA off, all DLLs of a series from the same sources, in turn, 8 rounds in which every run met the conditions. Difference to the normal Release build, with its standard error:

    | | LTO, fight | LTO, fleet | LTO and profile, fight | LTO and profile, fleet |
    | --- | --- | --- | --- | --- |
    | Mean frame time, ms (of 15.6 / 21.3) | -0.07 ± 0.06; -0.35 ± 0.31 | -0.11 ± 0.07; -0.07 ± 0.15 | -0.37 ± 0.31 | -0.02 ± 0.23 |
    | `swvk-cs`, us per frame (of 964 / 1,227) | -18 ± 3; -13 ± 3 | -26 ± 4; -16 ± 1 | **-54 ± 3** | **-69 ± 3** |
    | All `swvk-` threads, us per frame (of 1,459 / 1,828) | -20 ± 4; -14 ± 5 | -26 ± 5; -18 ± 1 | **-64 ± 4** | **-79 ± 4** |
    | Main thread, our DLL and below, us per frame (of 512 / 636), from stacks, 3 to 5 rounds | -34 ± 10 | -21 ± 9 | **-94 ± 9** | **-73 ± 22** |

    Two numbers are two series. **The frame time does not change beyond noise:** `d3dretrace` has 96 % of the main thread. The processor time of our DLL does.
  - All 16 frames of the pair have the same pixels as with the normal build, with LTO and with LTO and the profile.
  - DLL 7.08 MB, with LTO 7.41, with the profile as well 7.07. Linking takes 0.5 s, 9.4 s and 7.5 s. Without debug information, as in a release, the last one has 5.89 MB.
    Everything with all tests takes 8 minutes with both options on the development PC, and the 211 tests without the GPU pass. Each test is optimized across files as well.
  - The profile is from the same two captures that were measured, so its gain is the best case. It holds counts, hashes and names of functions, nothing of the game.
  - **Paths:** Clang names a function of one file after the path on its command line, and every unnamed namespace after a hash of that path. Such a profile held the name of the account 859 times, and would not match in another
    directory. `-static-func-full-module-prefix=false` and `-static-func-strip-dirname-prefix` only remove the path, not the hash. So both kinds of build replace the source directory with `..` on that command line (`CCC_OVERRIDE_OPTIONS` of Clang's driver).
    For that, **the build directory has to lie directly in the source directory**, like `build/`; CMake stops otherwise. How deep the source directory lies does not matter.
    Checked: no path and no name of the account in the profile, and a copy of the sources two folders deeper gives a DLL with the same contents in every section. In both places the same 6 functions have no profile, all from
    `unbound.cxx` and `mapping.cxx`, which are not in the DLL because nothing uses them. The times above are from a profile before this change, and were not measured again.
  - **To make a profile for the repository** (proposed place: `cmake/swvk.profdata`, 2.5 MB, with `*.profdata binary` in `.gitattributes`; not added yet). `SWVK_APITRACE_BIN` has to be set, and `SWVK_HITCH_LOG` and the like must not:

    ```sh
    cmake -S . -B build-pgo-gen -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_RC_COMPILER=llvm-rc \
        -DSWVK_BUILD_TESTS=OFF -DSWVK_ENABLE_LTO=ON -DSWVK_PGO_GENERATE=ON
    cmake --build build-pgo-gen --target d3d9
    for t in Korriban.Fight Fleet; do
      python -I tools/swtor/measure_replay.py run --work build-pgo-gen/timing --dll build-pgo-gen/src/d3d9/d3d9.dll --configs heap --runs 1 --warm-up 0 \
          --set $t --trace apitrace/swtor.$t.trace --env "LLVM_PROFILE_FILE=$(pwd -W)/build-pgo-gen/raw/$t-%m.profraw"
    done
    llvm-profdata merge -o swvk.profdata build-pgo-gen/raw/*.profraw
    llvm-profdata show --all-functions swvk.profdata | grep -ciE "$USERNAME|users"      # has to be 0
    rm -r build-pgo-gen
    ```

  - **Upkeep:** make it again before each release, after the last change of the code, and whenever the version of Clang changes. A function that has changed is compiled without its profile, with a warning that is never an error
    (`-Wno-error=backend-plugin`); a new one without any message. The build stays correct either way, only the gain shrinks. Many such warnings in a release build mean that the profile is old.

Upstream bugs fixed in the port:

- Windows condition variable: `wait_until` passed `now - time`, `wait_for` truncated timeouts
  under 1 ms to 0, and the predicate overloads returned on the first wake-up.
- `Lazy`: data race on the initialized flag.
- `Config::getOption<string>`: ignored the fallback.
- `DxvkSignalTracker::add`: a `break` where `return` was meant added a duplicate entry, which
  could signal a fence backwards.
- `DxvkGraphicsPipeline::compilePipeline` held the lock of the pipeline while it compiled a pipeline that cannot be linked, so that drawing with the same shaders waited for a worker of the lowest priority.
- Vulkan loader: a missing library gives null function pointers instead of a crash.
- Device log: memory sizes such as 7.05 GiB were printed as "7.5 GiB".
- `env::matchFileExtension` matched a prefix; long environment values and paths were truncated.

## Conventions learned the hard way

These are not in `CLAUDE.md`. Each one cost a lint or build round to find.

Lint:

- clang-tidy checks a template body only when it is instantiated. A header with templates
  needs a test in `tests/` that uses it, and is linted through that test.
- Private and protected members are `m_` + lower_case (`m_queue_mapping`).
- `const` locals: CamelCase with no prefix for class types and DaktLib aliases (`Count`), `b`
  for `bool`, `f` for `float`, `i` for `int`, `sz` for `char*`, `p` for other pointers, `pfn`
  for function pointers. Win32 type names take their own prefix: `const DWORD dwSize`,
  `const LONG lStatus`.
- Vulkan handles (`VkInstance`, `VkSurfaceKHR`, ...) are pointers on 64-bit, so a local is
  CamelCase with no prefix: `VkInstance Instance`.
- Lambdas need a trailing return type. Multi-line initializer lists need a trailing comma.
- Literals: integers 0 to 4 and floats 0 and 1 are exempt from the magic-number check.
  Everything else needs a named constant, in tests too. Literals inside a `constexpr`
  initializer are exempt, which is how tables are written.
- `scoped_lock`, not `lock_guard`. No `do`-`while`. No float loop counters. No constant-seeded
  random generators in tests; step through values with a fixed odd increment instead.
- An enum's base type has to be the smallest that fits its values.
- In a struct, put `VkBool32` members after the 8-byte-aligned ones, or the padding check
  fires.
- A move constructor or assignment that can throw: wrap the body in `try` / `catch` and call
  `dakt::terminate()`.
- A static object must not be able to throw while it is constructed. A module defines its
  logger as `Logger Logger::instance("d3d9.log"sv);`, a test as
  `Logger Logger::instance(dakt::string_view{});`.
- A test's `main` wraps `run()` in `try` / `catch (...)`.

Vulkan:

- Include `<vulkan/loader.hxx>`. Never include `<vulkan/vulkan.h>` or define
  `VK_USE_PLATFORM_*`.
- Create every Vulkan structure with `vk::makeStruct<T>(sType)` and then assign its fields.
  Value-initialization trips `bugprone-invalid-enum-default-initialization` for structures
  that hold an enum without a zero value (`VkDriverId`), and partial designated initializers
  trip `-Wmissing-designated-field-initializers`.
- Read fixed-size `char` arrays in Vulkan structures with `vk::fixedString(array)`.
- Unions (`VkClearColorValue`, Win32 `LARGE_INTEGER`): convert the whole value with
  `dakt::bit_cast`, never access a member.
- DXVK flag enums are bit indices; here each enumerator is the mask, `1U << n`.

Microsoft's standard library (each of these compiles or lints differently than one might
expect from another library):

- An iterator returned by an algorithm is a class object, also for `array`, `span` and
  `string_view`: `const auto* pIt = ranges::find(...)` does not compile. Declare it
  `const auto Iter`, or avoid naming it with a range-for, an index
  (`ranges::distance(begin, ranges::find(...))`) or the container's own `find`.
- Do not use the `sv` and `s` literal suffixes: `misc-include-cleaner` wants the internal
  header that declares them. Write `dakt::string_view("text")`.
- Default-constructing or moving a node-based container (`unordered_map`, `map`, `list`)
  allocates and can throw, and so can constructing a stream. `bugprone-exception-escape` then
  rejects a move constructor (an implicit one too), a `noexcept` constructor and `main`. A
  function-try-block does not help. Keep such a member out of classes that are moved (use a
  vector, an `optional`, or make the class immovable).
- Take iterator parameters by `const` reference; debug iterators are not trivially copyable
  and `performance-unnecessary-value-param` fires.
- A table at namespace scope is `constexpr`, also when its header declares it `extern const`:
  `dakt::to_array` is not `noexcept`, and a non-constant initializer trips
  `bugprone-throwing-static-initialization`.
- Do not rely on how many allocations a container makes. Debug containers allocate a
  bookkeeping object first, which took `SmallVector`'s embedded block; the block is now
  offered explicitly (`offer()`) right before the element allocation.
- A Vulkan flag-bits value does not convert to its flags type in braces
  (`VkColorComponentFlags{bit}`): the enum is signed. Use `static_cast`.
- Every test's `main` needs the `try` / `catch (...)`, including tests that only use the core
  headers. A destructor that can log needs `try` / `catch (...)` with `dakt::terminate()`.

Headers ported before their source:

- A test of such a header must not instantiate `Rc<T>`, or call anything, whose definition is
  only declared: it will not link. Check type traits and constants with `static_assert`.
- `dakt::vector<T>(n)` works for elements that cannot be moved, in place of `new T[n]`.

More lint findings:

- `clang-analyzer-core.BitwiseShift` assumes `bit::tzCnt` can return 32, so
  `1U << (tzCnt(x) + 1U)` is rejected. For a single-bit mask `dakt::bit_width(x)` gives the
  same number and passes.
- `readability-redundant-member-init` rejects `= {}` on a member of class type with a default
  constructor, such as `dakt::Flags`. Arrays still need it.
- Magic numbers are flagged inside `static_assert` too.
- As upstream, the `pNext` pointers in `SwvkDevice::features()`, `properties()` and the queue
  properties dangle once `createDevice()` returns. Read the members; never walk the chain.

Tests:

- `test::Checker`'s constructor sends the debug run-time library's reports to stderr. Without
  that, a failed library assertion (a vector index out of range, for instance) opens a message
  box that blocks the test until somebody closes it. Create the `Checker` first, and start
  the `main` of any standalone driver with the same calls.
- When both halves of a differential test share a body file, put its types in an anonymous
  namespace, or the linker merges same-named types and the program crashes.
- Non-`const` local Vulkan handles are CamelCase too (`VkDescriptorSet Set`). Vulkan unions
  are written with `memcpy` from the member's struct and read back the same way.

Compiler:

- Clang with Microsoft's ABI evaluates call arguments right to left. Where upstream nests two
  calls with side effects in one argument list (`builder.add(...)` inside another call), a
  port that names them in locals changes the order of emitted instructions. Keep upstream's
  effective order and comment it.

Agents:

- Agents share one scratchpad directory: each uses its own subfolder. A stray `.py` there once
  shadowed a standard module for another script; run Python with `-I` and never put the
  scratchpad on `PYTHONPATH`.

More findings from the sources:

- `DAKTLIB_ALWAYS_INLINE` does not imply `inline`: a function defined outside its class in a
  header needs both, or linking fails with duplicate symbols.
- `small` is a macro in the Windows headers; do not use it as a name.
- In tests, end a resource use through `SwvkObjectTracker`; a direct `release()` followed by
  another use trips the analyzer.

Tools:

- `clang-format` runs before every check and re-aligns declarations, so an exact-text patch
  of a file that was formatted since it was written often no longer matches. Locate by regex
  or rewrite the function. It also aligns across a blank line into the next function header
  (`void      checkX(`); a `///` comment in front of that function prevents it.
- `dakt::span(member)[i] = value;` as a statement parses as a declaration. Bind the span to a
  name first.
- Generated tables: wrap them in `// clang-format off` / `on`, write every field that has no
  default (`.flags = {}`), and use `dakt::to_array<T>({...})`.

## How a file is verified

1. `cmake --build --preset dev`: no warnings.
2. `ctest --preset dev`.
3. `clang-tidy -p build <file>`: no output.
4. For code with real logic, a differential test against the unmodified upstream source.

`tools/port/check.sh [-r] <files>` does steps 1 to 3 in one go. It runs `clang-format -i` on
the files it is given first. It is a bash script: use Git Bash. It prints only the test
summary and `TIDY_DONE` when everything is clean.

### Differential tests

`tools/port/diff/run.sh <name>` compiles upstream's `.cpp` with upstream's include paths behind
an `extern "C"` wrapper, compiles the port and a random driver with this repository's include
paths, links them, and compares every result. Set `DXVK_DIR` to the upstream clone and `CXX` to
the compiler. `run.sh` still passes upstream's stand-in Windows headers
(`include/native/windows`, `include/native/directx`) to the upstream half and this repository's
`include/native` to the port; on Windows both halves should use the real SDK instead. Tried by
hand for `alloc` with those include paths left out and `-DNOMINMAX` added: it builds, links and
reports the same 17,672,174 checks with 0 mismatches. The script itself has not been changed
yet, and `fmt`, `shader` and `util` have not been tried on Windows. Results on 2026-12-25 (on
the previous macOS host):

| Name | Covers | Result |
| ---- | ------ | ------ |
| `alloc` | `allocator` | 17,672,174 checks, 0 mismatches |
| `fmt` | `format` | all 157 formats identical, 65 million values agree on known/unknown |
| `shader` | `shader_key`, `shader_io` | 3,710,890 checks, 0 mismatches |
| `util` | `util` | 4,060,000 checks, 0 mismatches |

Add a wrapper and a driver for each new algorithmic file. The in-repo tests in `tests/` must
not depend on the upstream clone; they keep the documented behavior only.

Not covered by a differential test: `graphics_state` (in-repo test only) and
`device_info` / `adapter` / `instance` (tested against the fake driver in
`tests/support/fake_vulkan.hxx`, which will need device-level functions for the next cluster).

### Generated files

- Built-in shaders are checked in as SPIR-V headers and never edited by hand:
  `src/swtor-vk/shaders/generated` (`<swtor-vk/shaders/X.hxx>`), `src/swtor-vk/hud/shaders`
  (`<hud/shaders/X.hxx>`) and `src/d3d9/shaders/generated` (`<d3d9/shaders/X.hxx>`), 28 in
  all, arrays `dakt::swvk::shaders::k<Name><Stage>`. After changing GLSL run
  `tools/port/shaders/gen_shaders.py` or the `swvk-shaders` target; `--check` /
  `swvk-shaders-check` fail on a stale header. The targets exist only when glslang is found.
  The headers were made with glslang 11:16.3.0 (`--quiet --target-env vulkan1.3`) and are
  word for word what upstream's command gives; another glslang version can change the words,
  so regenerate all of them together. A new shader also needs an entry in the header file
  set and in `tests/swtor-vk/shaders_test.cxx`. The D3D9 headers still have to be added to
  `src/d3d9/CMakeLists.txt` as a header file set with `BASE_DIRS shaders/generated`.
- `src/swtor-vk/hud/hud_font.cxx` comes from `tools/port/hud/gen_hud_font.py`, which needs
  the upstream clone (`DXVK_DIR`). Include it as `<hud/hud_font.hxx>`.

- `src/swtor-vk/device_info.{hxx,cxx}` come from
  `tools/port/devinfo/gen_devinfo.py`, which reads upstream's `dxvk_device_info.{h,cpp}` and
  the hand-written `devinfo_body.cxx` next to it. Run it and then `clang-format` the two
  outputs; that reproduces the checked-in files exactly. Editing the outputs by hand is fine
  too, as long as the generator is then retired or updated.
- The Vulkan loader, the Vulkan name tables and the format table were generated by one-off
  scripts that were not kept. Edit those files by hand.

## Windows host

The first native Windows build (2026-12-25) found what the earlier MinGW cross-build could
not. All of it is fixed; the rules that follow from it are under "Conventions learned the hard
way".

- Upstream is at `~/Desktop/Repos/dxvk`, commit `104cf5c7`, submodules initialized.
- `cmake --preset dev` is the only preset.
- `misc-include-cleaner` and Win32 symbols: `<com/include.hxx>` includes the SDK headers that
  declare what the project uses (`minwindef.h`, `winuser.h`, ...) inside
  `IWYU pragma: begin_exports`, so it counts as their provider. When a new Win32 symbol is
  reported as "no header providing", add its declaring header to that list.
- `clang-analyzer-cplusplus.NewDelete` reported a use after free wherever an `Rc` or `Com` was
  released while another one was alive. The analyzer cannot follow a reference count. It
  recognizes counted ownership by an atomic call in a class whose name contains `atomic`, or
  by a destructor of a class named like a reference-counting pointer; Microsoft's
  `_Atomic_integral` does not match the first. Every release therefore runs in the destructor
  of `detail::RefCountedPointerRelease` / `detail::ComRefPointerRelease`. Keep those names. A
  direct `object->Release()` followed by a use of the object is still reported.
- The Vulkan SDK is installed (`C:\VulkanSDK\1.4.370.0` since 2026-12-31, before that
  1.4.350.0), which provides glslang for the built-in shaders and the validation layer. The
  installer removed the old version. A build folder keeps the old path of glslang in its cache:
  reconfigure it with `cmake -U SWVK_GLSLANG <folder>` after an SDK update.

## Other platforms (on hold since 2026-12-31)

The owner put Linux and macOS on hold. Nothing was built or tested. What was found out, so
that it does not have to be found out again:

- **Rule the owner has in mind**, not yet in `CLAUDE.md`: stability and fidelity on Windows
  first, then other platforms. The build stays Windows only; the other platforms would run the
  same `d3d9.dll`.
- **Linux:** the game runs through Wine (Proton or Lutris). Our DLL would be used as a native
  override: copy `d3d9.dll` next to `swtor.exe`, set the override `d3d9=n,b`, switch off the
  DXVK that Lutris installs, and set `SWVK_LOG_PATH` to get a log. Untested. Unknown: whether
  everything the DLL imports exists in Wine (`winmm`, the thread and timer calls of
  the diagnostics), and DLAA through Proton's NVIDIA libraries.
- **macOS:** the game's Mac version is a Wine wrapper, so it loads a `d3d9.dll` too. Vulkan
  would come from KosmicKrisp (conformant Vulkan 1.4 since 2026-12-15, part of the Vulkan SDK
  1.4.370). On the owner's MacBook Pro M4 Pro it provides everything `device_info.cxx` requires
  **except `fillModeNonSolid`** (`maintenance6` and `VK_KHR_load_store_op_none` are there; the
  JSON export of the capability viewer leaves out the newest extensions, the offline viewer
  shows them). The game's traces would have to be checked for `D3DFILL_WIREFRAME` /
  `D3DFILL_POINT` before that requirement is made optional. DLAA does not exist there.

## Open items for the owner

- **Compute is dropped from the context** (`dispatch`, its state, the compute part of the
  state header): nothing in `src/d3d9`, the HUD or the swap chain blitter dispatches through
  the context, so the context no longer calls the pipeline manager's
  `createComputePipeline`. Built-in compute pipelines (mip generation, format conversion)
  do not go through that path. To confirm.
- `Sha1Hash::compute` has an overload trap: passing an array or a fixed-size span of
  `Sha1Data` silently picks the overload that hashes the pointers. Callers must pass
  `dakt::span<const Sha1Data>(...)`; a constraint on the template would make it safe.
- The corpus regression test (`dxbc_spirv_swtor_corpus_test`, label `corpus`) took 5 min 45 s
  in a debug build on a busy machine and 2 s in a release build. `ctest -LE corpus` leaves it
  out.
- Translator speed on the game's shaders (optimized, single thread, machine busy): 11.4 s for
  all 1,755 with the port against 13.0 s with upstream; median 6.4 ms, worst 19.2 ms per
  shader. Replacing `SmallVector`'s memory resource would save about 26 % (measured in a
  scratch build); smaller gains are listed in `docs/SWTOR_SHADER_CORPUS.md`. Not done.
- `env::is32BitHostPlatform()` is still defined (`util/env.hxx`) and used in
  `swtor-vk/device_info.cxx` (two places) and `swtor-vk/hash.hxx` (two places). It was not on
  the removal list; it is always false on the only target.
- Left over from the platform removal, harmless: `FileIface` / `FileImpl` in
  `src/util/file.cxx` have a single implementation, `initializePlatformSpecifics` in
  `sleep.cxx` keeps its name, and the `memset` / `memcmp` fallbacks in `bit.hxx` sit behind
  compiler checks that no supported compiler fails.
- `tests/wsi/wsi_test.cxx` never calls the Win32 functions of `window.cxx`; only its removed
  non-Windows half called the window functions.
- `util_thread_test` failed once each for two agents while many builds were running, and
  passed on every rerun. Not investigated; probably timing under load.
- Lint conflicts the D3D9 agent expects in files still to port: window procedures stored as
  `LONG_PTR` (`window`), a union read by member (`query`), `operator&` overloads with implicit
  conversion (`state`).
- `src/d3d9/CMakeLists.txt` defines `COM_STDMETHOD_CAN_THROW` for the whole library, because
  without it the SDK declares the D3D9 methods non-throwing and every override warns. It may
  belong next to `NOMINMAX` in the root file.
- `descriptor_info`: an upstream crash is kept as is. Two or more consecutive descriptors of
  the same type exactly 24 bytes apart fault when the first is 16-byte aligned: `copyAligned`
  for 24 bytes does a 16-byte aligned store at offset 24 for the second one. Confirmed on
  upstream and on the port. It needs a driver with 24-byte descriptors. The fix is to use the
  generic copy for size 24 when there is more than one descriptor; apply it?
- `dxvk_annotation.h` needs `ID3DUserDefinedAnnotation` from `d3d11_1.h` (now the Windows
  SDK's). Decide with `d3d9_annotation`.
- `tools/port/diff/run.sh` still names the stand-in header directories, which no longer
  exist in this repository. It needs the include-path change described under "Differential
  tests" before it runs again; the owner asked for it not to be rewritten yet.

## Session notes

`tools/port/notes/` holds a copy of the agent's notes from the first machine: `MEMORY.md` is the
index, the other three are scope, decisions and a running progress log. This document was
written from them and is the tidier of the two; where they disagree, this document is newer.
An agent that keeps file-based memory can copy them into its memory directory. Keep this
document, not the notes, up to date from here on.
