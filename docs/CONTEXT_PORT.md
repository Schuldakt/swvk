# The context: inventory and plan

`DxvkContext` is the largest class of the port: 10,977 lines of source. It is ported in groups of
methods, one source file each, so that several agents can work at the same time. This file is the
brief for those agents, on top of `docs/AGENT_BRIEF.md` and `docs/PORT_HANDOFF.md`. All line
numbers refer to upstream's `src/dxvk/dxvk_context.cpp` at `104cf5c7`.

State: complete. `context_state.hxx`, `context.hxx`, the foundation `context.cxx` and all groups are
ported, and are plain entries of the source list in `src/swtor-vk/CMakeLists.txt`.

## The groups

| Group | File | Upstream lines | Its tests need |
| ----- | ---- | -------------- | -------------- |
| `context` (done) | `context.cxx` | 1766 | |
| `storage` (done) | `context_storage.cxx` | 793 | |
| `clear` (done) | `context_clear.cxx` | 683 | nothing for whole views; `renderpass` for partial clears |
| `copy_buffer` (done) | `context_copy_buffer.cxx` | 701 | |
| `copy_image` (done) | `context_copy_image.cxx` | 721 | |
| `blit` (done) | `context_blit.cxx` | 630 | |
| `resolve` (done) | `context_resolve.cxx` | 717 | nothing; `clear` for `resolveImageClear`, `draw` for the inline and implicit resolves |
| `renderpass` (done) | `context_renderpass.cxx` | 887 | `draw`, or `clear` for a pass with only clears |
| `pipeline` (done) | `context_pipeline.cxx` | 694 | `draw` |
| `resources` (done) | `context_resources.cxx` | 656 | `draw` |
| `draw` (done) | `context_draw.cxx` | 667 | `renderpass`, `pipeline`, `resources` |

Kept: 8,915 lines of method bodies. Dropped: 1,492. Dead: 60. The remaining 510
lines are includes and the space between methods.

### Waves

1. `storage`, `clear`, `copy_buffer`, `copy_image`, `blit`, `resolve` and `renderpass`, all at the
   same time. Each of them compiles and links without the others. The first six can run their main
   paths on the driver right away. If there are fewer agents than groups, start with
   `storage`, `clear` and `renderpass`: the others use them in their less common paths.
2. `pipeline`, `resources` and `draw`. They can be written during wave 1 as well, but nothing of
   them runs before all three and `renderpass` exist. Give them to one agent, or let the agent of
   `draw` own the test that draws, with the others linted and compiled until then.
3. The parts of the tests from wave 1 that need draws.

`cs`, `swapchain_blitter` and the HUD do not have to wait: see "What comes with the context".

## How to work on a group

- A group is one source file, `src/swtor-vk/context_<group>.cxx`, and its tests:
  `tests/real/context_<group>_real_test.cxx` on the real driver and, for most groups,
  `tests/swtor-vk/context_<group>_test.cxx` on the fake one.
- If lint's limit for the complexity of a function (25) makes you split a method, use a free function
  in an anonymous namespace, or the nested struct of your group (`SwvkContext::ClearHelpers`,
  `CopyBufferHelpers`, ...). It is declared in `context.hxx` and defined in the source file of the
  group, with static functions that take a `SwvkContext&`, and it can use everything private.
- What several groups need is in `<swtor-vk/context_helpers.hxx>`, a private header in
  `src/swtor-vk/internal` that only the library itself can include: `SwvkContext::SharedHelpers`
  (debug labels, `beginRendering` for passes of the meta operations), attachments, target accesses
  and barrier ranges. Look there before you write a helper.
- Tests of the context share `<support/context_recording.hxx>` (`Recording`, `Sequence`, buffers),
  `<support/context_samples.hxx>` (`SampleIo` fills and reads every sample of an image, `Contents`
  is the model on the host), `<support/real_images.hxx>` (copies compared byte by byte),
  `<support/context_access.hxx>` (private members), and `<support/context_shaders.hxx>` and
  `<support/context_draw.hxx>` for draws.
- Set `VK_LAYER_VALIDATE_SYNC=1` in tests on the real driver.

Test every group in these configurations, which take different paths through the code:

| Configuration | What it changes |
| ------------- | --------------- |
| `test::real::forEachModel()` | the three descriptor models |
| `swvk.enableUnifiedImageLayouts = False` | image layouts differ and have to be transitioned; without it they are all `GENERAL` here |
| `swvk.tilerMode = True` | render passes in secondary command buffers, with resolves, clears and discards folded in |
| `SWVK_DEBUG=capture` (`.debug = "capture"`) | all debug labels |

## Rules for all groups

- `endCurrentPass(x)` is `endRenderPass(x)`: without compute passes they are the same.
- `invalidateState()` is `unbindGraphicsPipeline()`.
- `adjustRenderArea(...)` is `m_state.om.adjustRenderArea(...)`.
- `m_flags.set(ForceWriteAfterWriteSync)` goes: the flag only mattered with barrier control.
- `m_common` gives access to the subsystems, with the accessors of `SwvkObjects`. The meta
  operations use
  `metaBlit()`, `metaClear()`, `metaCopy()`, `metaMipGen()` and `metaResolve()`, which still have to
  be added there. `context.hxx` does not include or name any type of the meta operations, so nothing
  about them can change it.
- Batches of accesses are spans. Use a `dakt::array` if the number is fixed (see `copyBuffer`),
  otherwise a `SmallVector`. The order in the batch is upstream's: `prepareOutOfOrderTransfer` may
  give a destination new storage, so ask for handles and slices only after it.
- `SwvkAccess` is a scoped enum, not a flag. `DxvkAccessOp::None` is `SwvkAccessOp()`.
- Command list methods take Vulkan structures by reference and arrays as spans.
  `cmdUpdateBuffer` and `bindResources` take the data as bytes (`dakt::as_bytes`).
- `viewFormatCount` and `viewFormats` of image infos are one span. It has to refer to a variable
  that
  lives until the call.
- Sparse resources cannot exist, so tests for sparse flags go.
- Debug labels: test `m_features.test(SwvkContextFeature::kDebugUtils)` first, since building the
  text is not free. `vk::makeLabel` keeps the pointer: hold the string in a variable.
- `Logger::err` is `Logger::error`.
- `beginQueries(m_cmd)` / `endQueries(m_cmd)` have no type. Leave out the calls for pipeline
  statistics and transform feedback.

## What the game needs

From `docs/SWTOR_API_TRACE.md`. All of these are KEEP, so that every feature in the trace has its
way
through the context:

| In the game | Context methods | Groups |
| ----------- | --------------- | ------ |
| Fixed function, transformed vertices | `bindShader`, `setInputLayout`, `bindUniformBuffer`, `pushData`, `setSpecConstants`, `draw`; spec data as a buffer through `allocateSpecDataBuffer` or `allocateSpecData` until the optimized pipeline is ready | `pipeline`, `resources`, `draw` |
| `StretchRect` of the 4x `D24S8` surface, whole, outside of a scene | `resolveImage` with `SAMPLE_ZERO` and sample 3 for both aspects, since 2026-12-26: `resolveImageFb`. (Upstream: `AVERAGE` for depth, `resolveImageRp` if the driver supports two modes) | `resolve`, and `flushResolves`, `flushRenderPassResolves` in `renderpass` |
| `StretchRect` of the 4x color, 3 per frame, 2 inside of a scene | `resolveImage` | `resolve` |
| `D24S8` 8192x4096 sampled with comparison | `bindResourceImageView`, `bindResourceSampler`, sampled images in both descriptor updates; the shadow map is an attachment before, so `prepareShaderReadableImages` and the barriers after the pass matter | `resources`, `renderpass`, `context` |
| A pass that samples its own render target (depth of field) | `bindRenderTargets(targets, feedbackLoop)`, `emitGraphicsBarrier`, `ensureImageCompatibility` with a layout and `ATTACHMENT_FEEDBACK_LOOP` usage, the feedback loop infos in `renderPassBindFramebuffer`, the exception for feedback loops in `flushClears` | `context`, `storage`, `renderpass`, `clear` |
| Samplers without a texture | null descriptors | `resources` |
| 37 depth clears per frame of the 4096x4096 half of the shadow map, most of them without a draw | `clearImageView` to `clearImageViewFb`, partial path, which calls `updateRenderTargets` and `beginRenderPass`. The most frequent clear of the game takes the most complicated way | `clear`, `renderpass` |
| 1,363 draws per frame, 13 changes of targets | `commitGraphicsState` | `draw` |
| Textures, 11 to 23 MiB per frame while loading | `copyBufferToImage`, `initImage`, `transformImage` | `copy_buffer`, `storage` |

Not used in the trace, and still ported because the frontend can reach them: occlusion and event
queries, read-back with `copyImageToBuffer`, `generateMipmaps`, depth bounds, implicit resolves,
alpha to coverage.

## Group `context` (done)

Methods: `SwvkContext` 13-84, `~SwvkContext` 87-89, `beginRecording` 92-109, `endRecording` 112-127,
`endFrame` 130-137, `flushCommandList` 140-164, `synchronizeWsi` (header), `beginExternalRendering`
167-173, `beginQuery` 176-178, `endQuery` 181-183, `bindRenderTargets` (header), `bindIndexBuffer`
(header), `bindUniformBuffer` (header), `bindUniformBufferRange` (header), `bindResourceImageView`
(header), `bindResourceBufferView` (header), `bindResourceSampler` (header), `bindShader` (header),
`bindVertexBuffer` (header), `bindVertexBufferRange` (header), `copyBuffer` 416-452,
`emitGraphicsBarrier` 1158-1177, `invalidateBuffer` 1307-1345, `pushData` (header), `transformImage`
1929-1943, `uploadBuffer` 2713-2739, `setSpecConstants` (header) (no bind point), `signalGpuEvent`
3110-3128, `writeTimestamp` 3170-3172, `signal` 3175-3177, `beginDebugLabel` 3289-3292,
`endDebugLabel` 3295-3298, `insertDebugLabel` 3301-3304, `addStatCtr` (header), `adjustRenderArea`
2677-2685 (`SwvkOutputMergerState::adjustRenderArea`), `unbindGraphicsPipeline` 6732-6754,
`invalidateState` 7012-7015 (is `unbindGraphicsPipeline`), `makeFramebufferInfo` 7609-7612,
`flushDeferredClear` 7665-7703, `findDeferredClear` 7706-7716, `findOverlappingDeferredClear`
7719-7730, `findOverlappingDeferredResolve` 7733-7743, `isBoundAsRenderTarget` 7746-7757,
`findColorAttachmentIndex` 7760-7777, `freeZeroBuffer` 9227-9238, `beginCurrentCommands` 9285-9333,
`endCurrentCommands` 9336-9350, `flushImageLayoutTransitions` 9394-9423, `addImageLayoutTransition`
9426-9455, `addImageInitTransition` 9487-9496, `trackNonDefaultImageLayout` 9499-9507,
`overlapsRenderTarget` 9510-9543, `restoreImageLayout` 9546-9597, `restoreImageLayouts` 9600-9632,
`prepareShaderReadableImages` 9635-9653, `prepareSharedImages` 9656-9674, `transitionImageLayout`
9677-9751, `acquireResources` 9754-9881, `releaseResources` 9884-9924, `syncResources` 9927-9934,
`accessMemory` 9937-9952, `accessImage` 9955-9969, `accessImage` 9972-9982, `accessImage`
9985-10054, `accessImageRegion` 10057-10071, `accessImageRegion` 10074-10139, `accessImageTransfer`
10142-10196, `accessBuffer` 10199-10212, `accessBuffer` 10215-10250, `accessBuffer` 10253-10265,
`accessBuffer` 10286-10297, `accessBufferTransfer` 10318-10351, `flushBarriers` 10377-10382,
`resourceHasAccess` 10385-10401, `resourceHasAccess` 10404-10411, `resourceHasAccess` 10414-10450,
`resourceHasAccess` 10453-10494, `resourceHasAccess` 10497-10502, `getBarrierBatch` 10505-10515,
`prepareOutOfOrderTransfer` 10518-10542, `prepareOutOfOrderTransfer` 10545-10610,
`prepareOutOfOrderTransfer` 10613-10683, `prepareOutOfOrderTransition` 10686-10691,
`pushDebugRegion` 10857-10860, `popDebugRegion` 10863-10885, `beginActiveDebugRegions` 10896-10899,
`endActiveDebugRegions` 10902-10905, `beginFrameCapture` 10712-10718, `endFrameCapture` 10721-10727,
`parseFrameCaptureEnv` 10948-10975 (file-local).

Others call: `storage`: `accessBufferTransfer`, `accessImage`, `accessImageTransfer`,
`accessMemory`, `acquireResources`, `addImageInitTransition`, `flushBarriers`, `flushDeferredClear`,
`flushImageLayoutTransitions`, `invalidateBuffer`, `resourceHasAccess`, `transitionImageLayout`;
`clear`: `findOverlappingDeferredClear`, `prepareOutOfOrderTransfer`, `syncResources`,
`unbindGraphicsPipeline`; `copy_buffer`: `prepareOutOfOrderTransfer`, `syncResources`,
`unbindGraphicsPipeline`; `copy_image`: `accessImageRegion`, `findColorAttachmentIndex`,
`findDeferredClear`, `findOverlappingDeferredClear`, `isBoundAsRenderTarget`,
`prepareOutOfOrderTransfer`, `resourceHasAccess`, `syncResources`, `unbindGraphicsPipeline`; `blit`:
`invalidateBuffer`, `syncResources`, `unbindGraphicsPipeline`; `resolve`: `findDeferredClear`,
`findOverlappingDeferredClear`, `syncResources`, `unbindGraphicsPipeline`; `renderpass`:
`accessImage`, `accessMemory`, `acquireResources`, `flushBarriers`, `flushImageLayoutTransitions`,
`makeFramebufferInfo`, `popDebugRegion`, `prepareOutOfOrderTransition`,
`prepareShaderReadableImages`, `pushDebugRegion`, `releaseResources`, `resourceHasAccess`,
`transitionImageLayout`; `draw`: `accessBuffer`, `flushBarriers`, `resourceHasAccess`. It calls:
`storage`: `relocateQueuedResources`; `clear`: `batchClear`, `flushClears`, `performClears`;
`renderpass`: `endRenderPass`.

What is worth knowing:

- `acquireResources(cmdBuffer, batch)` goes before a command and `releaseResources` after it, or
  `syncResources` for both at once, which works since barriers are only collected. All of them track
  the resources.
- `accessBuffer` has no parameters for the target of the barrier: it is always the regular use of
  the
  buffer. `accessImage` keeps an overload with one.
- `findOverlappingDeferredClear`: upstream means to test the aspects and wrote `|` for `&`, so the
  test is always true. The behavior is kept (a clear of the other aspect is found as well, which
  costs a flush) and there is a comment.
- Its test, `real_context_test`: 1,200 random copies, uploads, invalidations and submissions of 6
  buffers, compared with a model on the host; replacement of storage; layouts of single
  subresources, with the contents read back; swap chain images at the end of a list; events,
  timestamps, signals; nested debug regions over several lists. All with synchronization
  validation. Nine deliberate defects, one at a time, all make it fail.

## Group `storage` (done)

Methods: `initBuffer` 933-986, `initImage` 989-1105, `invalidateImageWithUsage` 1367-1437,
`ensureImageCompatibility` 1440-1569, `ensureImageViewCompatibility` 8740-8775, `relocateResources`
8778-9063, `relocateQueuedResources` 9066-9125, `createZeroBuffer` 9164-9202.

Others call: `context`: `relocateQueuedResources`; `copy_buffer`: `ensureImageCompatibility`;
`copy_image`: `ensureImageCompatibility`; `blit`: `ensureImageCompatibility`,
`ensureImageViewCompatibility`; `resolve`: `ensureImageCompatibility`; `draw`:
`ensureImageCompatibility`. It calls: `context`: `accessBufferTransfer`, `accessImage`,
`accessImageTransfer`, `accessMemory`, `acquireResources`, `addImageInitTransition`,
`flushBarriers`, `flushDeferredClear`, `flushImageLayoutTransitions`, `invalidateBuffer`,
`resourceHasAccess`, `transitionImageLayout`; `renderpass`: `endRenderPass`.

- **Uses:** `SwvkMemoryAllocator` (`pollRelocationList`, `lockResourceGpuAddress`), `SwvkImage`
  (`allocateStorageWithUsage`, `assignStorageWithUsage`, `trackLayout`, `isInitialized`),
  `SwvkBuffer`, `SwvkRelocateBufferInfo`, `SwvkRelocateImageInfo`, `getFormatFeatures` of the
  device.
- **Traps:** `relocateResources` is 286 lines with two loops over subresources that may be
  initialized only in part. 3D images take all layers in barriers and layer 0 in copies. The old
  storage has to be read before `invalidateImageWithUsage` replaces it, and that function tracks it.
  `ensureImageCompatibility` updates the usage in place if only stages, accesses or the layout are
  missing; it keeps a reference `supported` into `features`, which is extended afterwards.
  `initImage` has four ways: preinitialized, clear on the graphics queue, filling the memory of a
  compressed image through its buffer, and copies of a zero buffer on the transfer queue.
  `relocateQueuedResources` uses `dynamic_cast` on `SwvkPagedResource`; an entry whose storage
  cannot
  be created calls `revertResidency`.
- **Test:** needs only the foundation. Images of block-compressed, color and depth formats, with
  mips
  and layers, 3D included: `initImage`, read back with raw commands, all zero. Fill an image,
  request
  storage usage or another view format, contents unchanged and `info()` updated. Leave some
  subresources uninitialized. Relocation: `swvk.maxMemoryBudget` as in
  `tests/real/memory_real_test.cxx`, or a direct `requestMakeResident` on the allocator.
- **From the handoff:**
  > Later the queue worker calls the allocator's `performTimedTasks()` and the context its
  > `pollRelocationList()`.

  > Descriptor pointers belong to the storage: fetch them again after `assignStorage`.

What later groups need to know:

- After `ensureImageCompatibility` everything about the image may be different: `handle()`, `info()`,
  `pickLayout()` and the descriptors of its views. Call it before `prepareOutOfOrderTransfer`,
  before taking handles or layouts, and not with a reference into `m_deferred_clears` or
  `m_non_default_layout_images`. It ends the render pass unless nothing is missing.
- It returns `false` and keeps the storage and usage as they are for an image that cannot move, for
  a format without the features, and (unlike upstream, which crashes) if there is no memory.
- Pass the stages and accesses of what follows. The barrier covers them, also in new storage. An
  access that was not passed is still fine if it goes through `syncResources`, but not if commands
  are recorded without it.
- With unified layouts pass `image->pickLayout(layout)`, not the plain layout: `info().layout` stays
  `GENERAL`, so a request for anything else never counts as fulfilled and ends the render pass each
  time.
- `ensureImageViewCompatibility` returns a view in the default layout for the new usage.
- A copy may be recorded before earlier writes of its source if the accesses of the source include
  no write (`prepareOutOfOrderTransfer`). A buffer that is ever the destination of a copy needs
  `TRANSFER_WRITE` in its create info.
- `transformImage` first returns all other images to their default layouts. Only one image at a time
  can be brought into another layout with it.

Differences from upstream, each one shown by a test that fails without it:

- Moving an image with uninitialized subresources left them tracked as being in the default layout,
  although the new storage has no layout there. Moving one without any contents also recorded a copy
  without regions. Neither happens to images that went through `initImage`.
- `ensureImageCompatibility` left new stages and accesses out of its barriers, in place and after the
  copy into new storage.
- `ensureImageViewCompatibility` kept the layout of the old view, so a sampled view turned into a
  render target was in `SHADER_READ_ONLY_OPTIMAL`. Only without unified layouts.
- No memory for new storage was a null dereference.
- After moving queued resources, uploads on the transfer queue waited for the semaphore, but nothing
  made the copies visible to them. There is one more barrier at the start of the next command list.
- In `image.cxx`: the format list of new storage could lack the format of the image itself.

Its tests, `real_context_storage_test` and `core_context_storage_test`, do not draw. What an active
render pass or a deferred clear changes for a moved image is not tested.

## Group `clear` (done)

Methods: `clearRenderTarget` 323-386, `clearImageView` 389-413, `clearImageViewFb` 4110-4299,
`clearImageViewCs` 4302-4364, `determineClearStoreOp` 1988-1997 (file-local), `batchClear`
2000-2083, `performClears` 2086-2190, `deferClear` 2193-2218, `deferDiscard` 2221-2237,
`hoistInlineClear` 2240-2254 (file-local), `flushClearsInline` 2257-2317, `flushClears` 2320-2342.

Others call: `context`: `batchClear`, `flushClears`, `performClears`; `copy_image`:
`clearRenderTarget`, `flushClearsInline`; `resolve`: `deferClear`, `flushClearsInline`; `draw`:
`flushClearsInline`. It calls: `context`: `findOverlappingDeferredClear`,
`prepareOutOfOrderTransfer`, `syncResources`, `unbindGraphicsPipeline`; `renderpass`:
`beginRenderPass`, `endRenderPass`, `updateRenderTargets`.

- **Uses:** `SwvkMetaClear` (only for storage images), `SwvkClearBatch`, `SwvkFramebufferInfo`,
  `SwvkAttachmentMask`, `util::swizzleClearColor`.
- **Traps:** clears are deferred. They run at the next render pass, at the next draw inside of the
  current one (`flushClearsInline`), or before anything else touches the image
  (`flushDeferredClear` in the foundation). `flushClears(true)` puts what fits into
  `m_state.om.renderPassOps` and does the rest on its own. An image cleared with a format other than
  its own takes a separate command on old NVIDIA drivers (`renderPassClearFormatBug`).
  `performClears` must not flush clears again: it passes `false` to `syncResources`. The clear on a
  shadow buffer in `clearRenderTarget` goes. `m_implicit_resolves.invalidate` stays, for
  multisampled views only. `VkClearValue` is a union: see the handoff on unions.
- **Test:** `clearRenderTarget` followed by `transformImage`, whose `endRenderPass(false)` executes
  deferred clears, works without `renderpass`. Color, depth and stencil alone and together, layers
  and mips, two overlapping views, a discard after a clear, several clears of one view (the last one
  wins). `clearImageViewCs` on images with storage usage only. Partial clears need `renderpass`;
  they are the frequent case in the game (see above), so do not leave them out: test them bound and
  not bound, and with `tilerMode`.
- **From the handoff:**
  > `invalidate` only on writes

Done. What is worth knowing:

- Deferred clears are for whole views. While a render pass is active, `m_deferred_clears` only has
  clears of its own attachments with the size of the framebuffer, unless `kGpRenderPassNeedsFlush`
  is set. `flushClearsInline` relies on that.
- `draw`: `updateRenderTargets()`, `beginRenderPass()`, then `flushClearsInline()` if there are
  deferred clears, as `clearImageView` does. Every draw has to report its accesses in
  `m_state.om.attachmentMask`: with `tilerMode`, a clear in a pass that has not used the
  attachment becomes its load operation, and so goes before every draw that was not reported.
- `endRenderPass(true)` leaves deferred clears waiting. To read an image with commands of your own,
  go through `transformImage` or `syncResources` first.
- Differences from upstream. (1) `clearImageView` orders the color components once; upstream does it
  twice for a whole view, which undoes a swap. (2) A part of a view with more layers than the
  framebuffer is cleared in a pass of its own; upstream's clear is invalid and misses layers.
- Kept: a negative offset in `clearImageView` is raised to 0 without making the area smaller. Clears
  of parts have no workaround for `renderPassClearFormatBug`. If one of depth and stencil becomes a
  load operation and the other one does not, `clearImageView` clears both again.
- Tests: `real_context_clear_test` (every sample compared with a model, also after 900 random steps
  per device; 15 devices) and `core_context_clear_test` (fake driver: load operations and discarded
  contents, which this driver does not show in pixels). `<support/context_samples.hxx>` writes and
  reads every sample of an image through a context and has the model.
- Not verified: `renderPassClearFormatBug` is off on this driver. It was tried by forcing it for all
  views with another format, in a scratch copy, and passed. Clears together with real draws.

## Group `copy_buffer` (done)

Methods: `copyBufferToImage` 486-507, `copyImageToBuffer` 615-635, `copyImageBufferData` 3507-3609,
`copyBufferToImageHw` 3612-3660, `copyBufferToImageFb` 3663-3918, `copyImageToBufferHw` 3921-3962,
`copyImageToBufferCs` 3965-4107, `formatsAreBufferCopyCompatible` 10730-10742 (file-local),
`sanitizeTexelBufferFormat` 10803-10854 (file-local).

Others call: nothing. It calls: `context`: `prepareOutOfOrderTransfer`, `syncResources`,
`unbindGraphicsPipeline`; `storage`: `ensureImageCompatibility`; `renderpass`: `endRenderPass`.

- **Uses:** `SwvkMetaBufferToImageCopy`, `SwvkMetaImageToBufferCopy`,
  `SwvkMetaResolveViews::viewType()`, `SwvkBufferView`, `SwvkFormatInfo`.
- **Traps:** depth and stencil never take the direct way, since D3D packs them differently.
  `copyImageBufferData` splits copies by plane and, if the slice alignment does not fit, by layer.
  Row and slice pitch follow different rules depending on whether the alignment is larger than the
  row. Without `extShaderStencilExport` stencil is written one bit at a time. The compute way sets
  `ForceWriteAfterWriteSync`, which goes. Compressed images are rendered to through a view with an
  integer format, which takes `BLOCK_TEXEL_VIEW_COMPATIBLE`.
- **Test:** needs only the foundation. Round trips of all formats of
  `tests/real/image_real_test.cxx`
  with offsets, mips, layers and alignments that are not the natural ones. `D24S8`, `D16` and
  `D32F` through both shader ways, compared with a model of the packing.
- **From the handoff:** nothing for this group alone. For meta operations in general:
  > `bindResources` expects one write per descriptor in binding order with the set at index 0; not
  > in a secondary command buffer unless `canAllocateDescriptors()`.
Done, 1,551 checks in `real_context_copy_buffer_test`. What differs from upstream:

- The access to the buffer includes the padding of `rowAlignment` and `sliceAlignment`. Upstream
  leaves it out, so a command that uses the last rows does not wait for the copy.
- `copyImageToBufferCs` puts all aspects into its barrier, as the other copies do. With one aspect
  of `D24S8` and layout transitions, upstream's barrier is invalid.
- Errors are found before the debug label begins, which upstream never ends then.

Two problems of the validation layer (1.4.350) that tests of copies can run into. Both are shown with
plain Vulkan commands; the tests avoid them and filter nothing:

- Synchronization validation rounds levels of block-compressed images down that are not a multiple
  of 4 texels, and mistakes their last blocks for another level or another image. It has a similar
  problem with the levels of 3D images that have `2D_ARRAY_COMPATIBLE`. Use sizes and flags without
  that, and run the others without synchronization validation.
- With several command lists in flight, it sometimes reports a `WRITE_AFTER_WRITE` hazard after an
  upload on the transfer queue. That is a **false report**, and not a missing barrier:
  - What it takes: the transfer queue writes some memory, the graphics queue acquires and overwrites
    it, the host waits for a semaphore of the graphics queue or queries its counter, there is a
    second upload, and the graphics queue writes the same memory again.
  - Why it is false: `real_sync_layer_test` submits exactly this with plain commands. Without the
    host command the layer accepts it, with it the layer reports it, each time, also after a query
    that returned 0. A host command cannot make device commands less ordered. By the specification
    they are ordered: release barrier, semaphore (`BOTTOM_OF_PIPE` and `TOP_OF_PIPE` stand for all
    commands there, without accesses), acquire barrier, and then submission order.
  - Why the layer does it: `SyncValidator::WaitForSemaphore()` forgets the accesses of the queue
    that has signaled, but not of those that it had waited for (a `TODO` in its source). The next
    wait for the transfer queue brings the old write back without its barriers.
  - Where the context does it: `SwvkCommandList::waitFence()` queries the tracking fence, as
    upstream, if an upload uses a resource of an earlier list.
  - The evidence that nothing else is behind the reports: 500 runs of the random buffer copies with
    lists in flight had 19 of them, each one after such a query. With a query that the layer does not
    see, and otherwise the same, there were none in 500 runs.
  - **Solved on 2026-12-26:** the waits in `SwvkCommandList::submit()` have the stage `ALL_COMMANDS`, which
    makes each semaphore a full memory dependency. Tests overlap lists freely under synchronization
    validation. `real_sync_layer_test` has both forms.
  - The real hazard next to it is a different one: queued moves of resources were not visible to the
    next upload (see `storage`). The stage solves this as well. Copies do not depend on the stage of the semaphore wait, since
    `acquireResources` puts a barrier before each one on the transfer queue, and
    `accessBufferTransfer` and `accessImageTransfer` put one on each side of the way back.
    `initBuffer` and `uploadBuffer` have no barrier of their own before the write. They are only
    correct for storage that nothing in flight uses, which their callers have to make sure of.

`tests/support/real_images.hxx` has images with a model on the host. Single samples are written and
read with `SampleIo` of `context_samples.hxx`.

## Group `copy_image` (done)

Methods: `copyImage` 510-545, `copyImageHw` 4367-4463, `copyImageFb` 4466-4704, `copyImageClear`
4707-4762, `copyImageInline` 4765-5023, `formatsAreImageCopyCompatible` 10745-10778 (file-local or
in `CopyImageHelpers` (needs the device features)).

Others call: nothing. It calls: `context`: `accessImageRegion`, `findColorAttachmentIndex`,
`findDeferredClear`, `findOverlappingDeferredClear`, `isBoundAsRenderTarget`,
`prepareOutOfOrderTransfer`, `resourceHasAccess`, `syncResources`, `unbindGraphicsPipeline`;
`storage`: `ensureImageCompatibility`; `clear`: `clearRenderTarget`, `flushClearsInline`;
`renderpass`: `endRenderPass`.

- **Uses:** `SwvkMetaImageCopy`, `SwvkMetaInputAttachmentImageCopy`,
  `SwvkMetaCopyObjects::getCopyImageFormats()` (a static function in the port).
- **Traps:** a copy inside of one image makes a single access over both ranges in `GENERAL`.
  `copyImageInline` copies without ending the render pass, with input attachments; it needs
  dynamic rendering local read, maintenance10 and unified layouts, and gives up in many cases, one
  of them after it has changed the images. It calls `accessImageRegion` without a target upstream:
  pass layout, stages and access of `dstImage->info()`. Its parameters are `Rc` here, since it hands
  the images to `ensureImageCompatibility`. `unbindGraphicsPipeline` comes before the draw, since
  the pass goes on.
- **Test:** needs only the foundation for `copyImageHw` and `copyImageFb`: same formats, depth to
  color (`R32_SFLOAT`, `R16_UNORM`), compressed to integer, multisampled, overlapping ranges of one
  image. `copyImageClear` needs `clear`. `copyImageInline` needs a render pass with draws.
Done, 1,056 checks in `real_context_copy_image_test`, including pending clears and copies from a
bound render target (partial clears stand in for draws). What differs from upstream:

- Barriers have all aspects of an image, also if only depth or stencil is copied.
- `copyImageInline` passes the layer relative to the storage view. Upstream adds the first layer
  twice, so copies of several layers to anything but layer 0 are lost. D3D9 copies one layer.
- `copyImageFb` gives up if there are no view formats for the copy. Upstream goes on with
  `VK_FORMAT_UNDEFINED`.

On this driver, `copyImageFb` is only taken for a color format that `maintenance8` does not cover
(the test uses `R16_SINT` and `R32_SINT`). The way for depth-stencil images on AMD drivers was run
once by forcing `preferFbDepthStencilCopy`. Left for wave 2: a copy between real draws of a pass
that only reads its target (`trackColorRead`).

## Group `blit` (done)

Methods: `blitImageView` 186-225, `generateMipmaps` 1248-1304, `blitImageFb` 3313-3464,
`blitImageHw` 3467-3504, `generateMipmapsHw` 5162-5213, `generateMipmapsFb` 5216-5330,
`generateMipmapsCs` 5333-5458, `createBlitSampler` 9128-9139, `allocateScratchMemory` 10908-10945.

Others call: nothing. It calls: `context`: `invalidateBuffer`, `syncResources`,
`unbindGraphicsPipeline`; `storage`: `ensureImageCompatibility`, `ensureImageViewCompatibility`;
`renderpass`: `endRenderPass`.

- **Uses:** `SwvkMetaBlit`, `SwvkMetaMipGenViews`, `SwvkMetaMipGenPipeline`,
  `SwvkMetaMipGenPushConstants`, `SwvkSampler`.
- **Traps:** `blitImageFb` swaps offsets so that the destination is not mirrored, and swaps the
  source
  with it. Its views are parameters by value because they are replaced. `generateMipmapsCs` zeroes
  its counters in `kInitBuffer` and adds the barrier for them to `m_init_barriers` directly. It
  needs
  a second pass for images over 8,191 pixels. Its unused descriptors are null, and all of them
  have to be written. `allocateScratchMemory` compares with `SwvkPageAllocator::kPageSize`.
- **Test:** needs only the foundation. Blits mirrored on each axis, scaled, of layers and 3D slices,
  with sRGB views and multisampled sources; nearest filtering compared exactly, linear within 1. Mip
  maps in all three ways against an average on the host; views that start at a level other than 0.
- **From the handoff:** nothing for this group alone.
Done, 640 checks in `real_context_blit_test`. What differs from upstream:

- `blitImageFb` binds depth images as depth attachment and samples the depth aspect only. Upstream
  binds them as color attachment, which is invalid. D3D9 gets there with `StretchRect` of a depth
  surface to one with more samples. Stencil of the target becomes 0, which the pipeline of
  `meta_blit` does by default.
- The second pass of `generateMipmapsCs` has as many workgroups as the shader expects. Upstream
  uses the number for the first pass again; for 16384x8192 the last levels are wrong then.
- `generateMipmapsFb` and `blitImageFb` ask for `2D_ARRAY_COMPATIBLE` for 3D images. Upstream does
  not, and draws nothing if the image was created without it.
- `allocateScratchMemory` can be called without memory for new storage. It submits the command list
  then, waits for the scratch buffer, and starts over in its current storage; upstream dereferences
  null. So `generateMipmapsCs` calls it before anything is recorded, and begins its debug label
  after it: a label must not begin in one list and end in the next. `core_context_blit_test` checks
  that, with and without memory.

## Group `resolve` (done)

Methods: `resolveImage` 1823-1926, `resolveImageHw` 5461-5506, `resolveImageRp` 5509-5606,
`resolveImageFb` 5609-5829, `resolveImageClear` 5832-5888, `resolveImageInline` 5891-6038,
`flushImplicitResolves` 9260-9282, `formatsAreResolveCompatible` 10781-10800 (file-local).

Others call: `renderpass`: `resolveImageRp`; `draw`: `flushImplicitResolves`. It calls: `context`:
`findDeferredClear`, `findOverlappingDeferredClear`, `syncResources`, `unbindGraphicsPipeline`;
`storage`: `ensureImageCompatibility`; `clear`: `deferClear`, `flushClearsInline`; `renderpass`:
`endRenderPass`.

- **Uses:** `SwvkMetaResolve`, `SwvkMetaResolveViews`, `SwvkImplicitResolveTracker`,
  `getDefaultResolveMode`, the resolve properties in `vk12`.
- **Traps:** `resolveImageClear` keeps a pointer into `m_deferred_clears` while
  `ensureImageCompatibility` may execute clears and change that list. Copy the clear value and the
  format out of it first, and report it as an upstream bug if you can show it. NVIDIA drivers
  resolve
  with the format of the image (`renderPassResolveFormatBug`), so an sRGB resolve takes the shader.
  A resolve that `resolveImageInline` accepts is only noted; `renderpass` executes it, or hands it
  back to `resolveImageRp` with `flushClears` off. It only accepts resolves with `tilerMode`, but
  tries `resolveImageClear` always.
- **Test:** needs only the foundation for `resolveImage` outside of a pass. Fill multisampled images
  sample by sample or with clears. All color formats of the game, 2x to 8x, whole and partial.
  `D24S8` 4x with `AVERAGE` and `SAMPLE_ZERO`, which is what the game does in every frame, for depth
  and stencil. Deferred clear then resolve needs `clear`.
- **From the handoff:**
  > For `context`: track the image returned by `getResolveView` with the tracking ID, extract
  > pending resolves before the draw, `invalidate` only on writes, `cleanup` once per command list

Done. What is worth knowing:

- `draw`: `flushImplicitResolves()` ends the render pass. It tracks the images of the resolves, but
  not an image of `getResolveView` that was up to date already.
- `copy_image` and others that use one aspect of a depth-stencil image: without unified layouts, a
  barrier has to name both aspects. Pass the range with all aspects of the image to `syncResources`,
  as `getBarrierRange` in `context_resolve.cxx` does.
- NVIDIA drivers have no `VK_EXT_shader_stencil_export`, so a resolve of stencil with a shader takes
  8 draws per layer. The game's depth resolve (`AVERAGE` and `SAMPLE_ZERO`, whole) does not need it
  here: it is a resolve attachment.
- Differences from upstream. (1) Loading the source of a depth-stencil resolve waits for its layout
  transition. (2) Barriers of `resolveImageFb` have both aspects. (3) `vkCmdResolveImage2` gets a
  resolve mode with the flags for sRGB. (4) `resolveImageRp` averages in linear space if the format
  of the resolve is sRGB, not that of the image. (5) A resolve of several layers that is left to the
  render pass resolves all of them. (6) So does one of stencil after one of depth, instead of
  replacing it. (7) `resolveImageClear` copies the clear value before the list can change.
- In `context.cxx`: a layout transition also waits for pending reads. The source of a depth-stencil
  resolve is read in a stage that is none of the regular stages of the image.
- (7) cannot go wrong through `resolveImage`, which has made the destination compatible before.
- Tests: `real_context_resolve_test` (every sample, all modes, 2 to 8 samples, a frame like the
  game's, 480 random steps per device; 15 devices) and `core_context_resolve_test` (fake driver).
- Not verified: `resolveImageHw` for depth-stencil images, which upstream does not handle either;
  stencil export from shaders; implicit resolves that a draw asks for.

## Group `renderpass` (done)

Methods: `flushRenderPassDiscards` 2345-2381, `flushRenderPassResolves` 2384-2525, `flushResolves`
2528-2567, `finalizeLoadStoreOps` 2570-2654, `adjustAttachmentLoadStoreOps` 2657-2674 (file-local),
`beginRenderPass` 6119-6171, `endRenderPass` 6174-6233, `endCurrentPass` 6236-6239 (is
`endRenderPass`, since there are no compute passes), `acquireRenderTargets` 6242-6329,
`releaseRenderTargets` 6332-6336, `renderPassBindFramebuffer` 6359-6564,
`renderPassUnbindFramebuffer` 6567-6591, `resetRenderPassOps` 6594-6602 (file-local),
`updateRenderTargets` 7615-7662, `beginRenderPassDebugRegion` 3196-3262.

Others call: `context`: `endRenderPass`; `storage`: `endRenderPass`; `clear`: `beginRenderPass`,
`endRenderPass`, `updateRenderTargets`; `copy_buffer`: `endRenderPass`; `copy_image`:
`endRenderPass`; `blit`: `endRenderPass`; `resolve`: `endRenderPass`; `draw`: `beginRenderPass`,
`endRenderPass`, `updateRenderTargets`. It calls: `context`: `accessImage`, `accessMemory`,
`acquireResources`, `flushBarriers`, `flushImageLayoutTransitions`, `makeFramebufferInfo`,
`popDebugRegion`, `prepareOutOfOrderTransition`, `prepareShaderReadableImages`, `pushDebugRegion`,
`releaseResources`, `resourceHasAccess`, `transitionImageLayout`; `resolve`: `resolveImageRp`.

- **Uses:** `SwvkFramebufferInfo`, `SwvkRenderingInfo`, `SwvkAttachmentMask`, `SwvkRenderPassOps`,
  `SwvkGpuQueryManager`, `beginSecondaryCommandBuffer` and `endSecondaryCommandBuffer` of the list.
- **Traps:** `m_state.om.renderingInfo` points into itself through `pNext` and the attachment
  pointers. Everything is filled in place. `stencil` is a copy of `depth` including its `pNext`.
  The order in `endRenderPass` matters: queries, unbinding, the barrier for untracked accesses,
  `flushBarriers`, resolves, layouts. An unsynchronized pass skips the barrier because all its
  accesses were tracked. With `tilerMode` rendering only begins when the pass ends, so load, store
  and resolve operations can still change. Leave out: shadow attachments, `pauseTransformFeedback`,
  barrier control labels, `GpDirtyXfbBuffers`. `beginRenderPass` can set `kGpDirtyCommandState` in
  one go, plus active and spec data block. `flushRenderPassResolves` tests for shader stages that
  include tessellation and geometry; vertex and fragment are enough.
- **Test:** without draws, `clearImageView` on a part of a bound target begins a pass (needs
  `clear`).
  With draws: load and store operations with `tilerMode`, resolves folded into the pass, a target
  that is sampled in the next pass, occlusion queries across passes, a feedback loop.
- **From the handoff:**
  > do not copy a filled `SwvkRenderingInfo`

  > `DxvkAttachment::shadow` is removed (only D3D11 sets it), so the context drops its shadow
  > attachment code.

  > `context` has to leave out the statistics and transform feedback query calls

Done. What is worth knowing:

- Differences from upstream. (1) A depth-stencil resolve inside of a render pass is synchronized
  with the color attachment output stage and color attachment access, as the specification
  requires; upstream uses the depth stages, which is a hazard. (2) The inherited rendering info of
  the secondary command buffer has the flags of the render pass; upstream leaves them 0, which is
  invalid with input attachments. (3) If there is no memory for the new storage of a resolve
  destination, the resolve happens after the pass; upstream dereferences null.
- `resolve`: `resolveImageRp` is called after the pass has ended and its barriers were flushed. Its
  own barriers stay batched until the next command of the context needs them.
- `clear`: pending clears are put into `m_state.om.renderPassOps` before the pass, which resets
  them once it has begun. After that, with `kGpRenderPassSecondaryCmd`, change
  `m_state.om.renderingInfo` instead.
- `draw`: call `updateRenderTargets()` before `beginRenderPass()`, always. Set
  `kGpRenderPassUnsynchronized` before `beginRenderPass()`, since it decides about the barrier at
  the beginning. What the draws do goes into `m_render_pass_barrier_src`.
- `pipeline`: with `tilerMode`, `updateDynamicState` has to report every draw with
  `m_state.om.adjustRenderArea` and in `m_state.om.attachmentMask`. A draw that is missing there is
  lost without a validation message: the attachment gets `NONE` for both operations and the area
  shrinks to 1x1.
- `resources`: beginning a pass marks all descriptors dirty and clears `kGpIndependentSets`. A
  folded resolve may replace the storage of its destination and marks views dirty then.
- Tests: `core_context_renderpass_test` (fake driver, every field of the rendering infos) and
  `real_context_renderpass_test` (pixels, synchronization validation, 16 devices).
  `<support/context_access.hxx>` gives tests the private methods and state they need, without a
  change of `context.hxx`.
- Verified with draws in wave 2, by the tests of `draw`: a shader that reads its own render target,
  load and store operations that follow from real draws, unsynchronized passes, and rasterizer
  discard with optimized pipelines.

## Group `pipeline` (done)

Methods: `setViewports` 2761-2782, `setBlendConstants` 2785-2791, `setDepthBias` 2794-2800,
`setDepthBiasRepresentation` 2803-2809, `setDepthBounds` 2812-2818, `setStencilReference` 2821-2827,
`setInputAssemblyState` 2830-2837, `setInputLayout` 2840-2904, `setRasterizerState` 2907-2939,
`setMultisampleState` 2942-2951, `setDepthStencilState` 2954-2966, `setLogicOpState` 2969-2976,
`setBlendMode` 2979-2993, `updateGraphicsPipeline` 6757-6793, `updateGraphicsPipelineState`
6796-6954, `getGraphicsPipelineDebugColor` 6957-6965 (file-local, takes the flags),
`resetSpecConstants` 6968-6990, `updateSpecConstants` 6993-7009, `updateDynamicState` 7931-8145,
`lookupGraphicsPipeline` 9142-9150, `convertStencilOp` 10694-10709 (file-local).

Others call: `draw`: `updateDynamicState`, `updateGraphicsPipeline`, `updateGraphicsPipelineState`,
`updateSpecConstants`. It calls: `resources`: `getActivePipelineLayoutType`, `updateSamplerSet`.

- **Uses:** `SwvkGraphicsPipeline`, `SwvkPipelineManager::createGraphicsPipeline`,
  `SwvkGraphicsPipelineStateInfo`, the classes of `constant_state.hxx`, the dynamic state methods of
  the list.
- **Traps:** which state is dynamic has to match `SwvkGraphicsPipelineDynamicState` in
  `graphics.cxx`
  exactly, for linked pipelines and for optimized ones. A state that is not dynamic is marked dirty
  instead, because binding the pipeline overwrites it. The pipeline key is compared as bytes: assign
  whole objects, and keep its two `reserved` members 0. A viewport without an area becomes a dummy
  with an empty scissor. `updateDynamicState` also records which attachments a draw reads and
  writes, which decides about load and store operations later. The flag for transform feedback in
  the debug color goes.
- **Test:** the setters alone run without draws but have no visible result. With draws: each state
  in
  a scene of its own, drawn twice, before and after the optimized pipeline replaces the linked one,
  with the same pixels.
- **From the handoff:**
  > For `context`: `getPipelineHandle()` can throw; a null handle means skip the draw; ask again on
  > later draws because the optimized pipeline replaces the linked one; the shader set has only `vs`
  > and `fs`.

  > None of the `constant_state` types is part of a pipeline key and their bit order differs from
  > `graphics_state.hxx`: convert field by field. [...] call `normalize()` on blend and
    depth-stencil
  > state before handing it to the context; `SwvkVertexInput(attribute)` / `(binding)` are explicit
  > and truncate silently (offset 11 bits, extent 12, format 7).

Done. What is worth knowing:

- Differences from upstream. (1) `clampScissor`: a scissor rectangle that begins before the viewport
  keeps its size upstream, so it ends too late and draws outside of the rectangle of the client.
  (2) An empty clamped rectangle does not extend the render area. Upstream lets one outside of the
  targets do that, which makes the area larger than the attachments with `tilerMode`. (3) The flags
  for the bound pipeline are only reset once there is a new pipeline handle. Upstream forgets that a
  linked pipeline was bound if the next one cannot be created.
- `kGpDirty...` flags of state that the bound pipeline does not take from the command buffer stay
  set, on purpose: binding a pipeline invalidates that state.

## Group `resources` (done)

Methods: `updateSamplerSet` 7017-7043, `updateResourceBindings` 7046-7060,
`updateDescriptorSetsBindings` 7063-7308, `updateDescriptorHeapBindings` 7311-7516,
`updatePushDataBindings` 7519-7577, `updateGraphicsShaderResources` 7588-7606, `updatePushData`
8148-8194, `allocateSpecDataBuffer` 9205-9224, `resizeDescriptorArrays` 9241-9257,
`getActivePipelineLayoutType` (header) (in the header, no bind point), `trackUniformBufferBinding`
(header), `trackBufferViewBinding` (header), `trackImageViewBinding` (header).

Others call: `pipeline`: `getActivePipelineLayoutType`, `updateSamplerSet`; `draw`:
`updateGraphicsShaderResources`, `updatePushData`. It calls the methods of the group `context` that
add barriers,
`accessBuffer` and `accessImage`, through the three `track...` templates.

- **Uses:** `SwvkPipelineBindings`, `SwvkPipelineLayout`, `SwvkDescriptorState`,
  `SwvkDescriptorPool`, `SwvkDescriptorCopyWorker`, the descriptor ranges of the list,
  `SwvkImplicitResolveTracker::getResolveView`, `getNullDescriptor`.
- **Traps:** three descriptor models in two functions. A binding range is a span. Legacy sets start
  at
  index 1 if the layout uses the sampler heap. `resizeDescriptorArrays` points all three pointers of
  a write at the same info, which `SwvkLegacyDescriptor` allows as upstream's union did.
  `canAllocateDescriptors` failing means that all sets have to be written again.
  `updateGraphicsShaderResources` returns `false` if that is impossible inside of a secondary
  command
  buffer. Each slot is null for shaders that read something that is not bound: 232,781 draws in the
  trace. The bind point parameter is gone everywhere: it is always graphics. The binding loops
  exceed the complexity limit many times over: split them by descriptor type.
- **Test:** needs draws. All three models, templates on (`swvk.enableDescriptorUpdateTemplates =
  True`), linked and optimized pipelines (spec data), more sets than fit into a descriptor range,
  also with `tilerMode`; null textures and samplers; a multisampled texture where the shader expects
  another one (implicit resolve).
- **From the handoff:**
  > `gatherPushData` takes three byte spans of `kMaxTotalPushDataSize`, so the context's push data
  > buffers should be byte arrays of that size.

  > if `createDescriptorRange()` returns false, end the secondary command buffer and call it again

  > The worker thread is `swvk-descriptor`; do not call `allocEntry()` in the legacy model.

  > track the image returned by `getResolveView` with the tracking ID

Done. What is worth knowing:

- Differences from upstream. (1) After a new descriptor range the specialization data of a linked
  pipeline is written again before the draw. Upstream decides about that before it gets the range,
  and draws once with an offset into the old heap. (2) `allocateStorage()` for the specialization
  data can return null. If earlier draws still use the buffer, `updateGraphicsShaderResources()`
  returns `false`, and `commitGraphicsState()` submits, waits for the buffer and starts over; then
  the current storage is used again. Upstream dereferences null. (3) A resolve view without a
  descriptor is a null descriptor in the legacy model too.
- Creating a buffer, an image, a descriptor pool or a descriptor heap throws `SwvkError` without
  memory, like everywhere in the port. Here that is the first specialization data buffer, the image
  of an implicit resolve, and new pools and heaps.
- Implicit resolves take the first sample, not the average.

## Group `draw` (done)

Methods: `draw` 863-867, `drawIndexed` 888-892, `drawGeneric` 1572-1686,
`renderPassStartUnsynchronized` 6339-6356, `updateIndexBufferBinding` 7780-7807,
`updateVertexBufferBindings` 7810-7881, `commitGraphicsState` 8255-8424, `checkResourceHazards`
8427-8554, `checkGraphicsHazards` 8575-8668, `checkBufferBarrier` 8671-8680,
`checkBufferViewBarrier` 8683-8691, `checkImageViewBarrier` 8694-8702, `checkResourceBarrier`
(header) (file-local, see the group), `needsDrawBarriers` 3190-3193 (in the header).

Others call: nothing. It calls: `context`: `accessBuffer`, `flushBarriers`, `resourceHasAccess`;
`storage`: `ensureImageCompatibility`; `clear`: `flushClearsInline`; `resolve`:
`flushImplicitResolves`; `renderpass`: `beginRenderPass`, `endRenderPass`, `updateRenderTargets`;
`pipeline`: `updateDynamicState`, `updateGraphicsPipeline`, `updateGraphicsPipelineState`,
`updateSpecConstants`; `resources`: `updateGraphicsShaderResources`, `updatePushData`.

- **Uses:** `SwvkBarrierBatch` (`hasPendingAccess`, `hasTargetAccess`), `SwvkPipelineBindings`, the
  draw methods of the list, `VK_EXT_multi_draw`.
- **Traps:** the order in `commitGraphicsState` is all there is to it: pipeline, targets, sample
  locations, hazards, render pass, deferred clears, index and vertex buffers, spec constants,
  pipeline state, resources, dynamic state, push data. It starts over in two cases; the one for
  implicit resolves passes `Resolve = false`. `checkResourceBarrier` is simple without barrier
  control: a pending write is a hazard, and a pending read is one if the new access writes. Write
  it as a free function template that takes the predicate, or fold it into the three `check...`
  methods. `updateVertexBufferBindings` decides whether strides can be dynamic and changes the
  pipeline key otherwise. Leave out everything for indirect draws and transform feedback. The
  batch for merged draws is left uninitialized upstream on purpose, for speed; lint will object, so
  measure before deciding.
- **Test:** the scenes that the other three need as well. For shaders, `makeFixedFunctionVs` and
  `makeFixedFunctionFs` in `tests/real/pipeline_real_test.cxx` build the D3D9 fixed-function
  shaders,
  and `present.vert` draws without any input. Small off-screen targets, exact pixels, all four
  configurations. Merged draws with and without `VK_EXT_multi_draw`; more than 64 draws in an
  unsynchronized pass; a vertex buffer that is updated between two draws.
- **From the handoff:** see `pipeline` and `resources`.
  > Plan for later layers: command lists and context draw small scenes off screen and compare exact
  > pixels on all three descriptor models, with synchronization validation

Done. What is worth knowing:

- Differences from upstream: if a pipeline whose merged draws are unrolled cannot be committed in
  between, the draw is left out. Upstream draws without checking. The other ones are above.
- The batch of merged draws is set to zero, which takes about 10 ns. A `SmallVector` takes 30.
- Tests: `core_context_draw_test` (fake driver: order of commands, redundant state, no memory),
  `real_context_draw_test` (one change of state between two draws for each dirty flag),
  `real_context_draw_random_test` (random state against a model on the host),
  `real_context_draw_scenes_test` (all kinds of textures, feedback loop, queries, more descriptors
  than a heap has) and `real_context_draw_game_test` (shaders of the game, each pass alone and after
  others). `<support/context_shaders.hxx>` builds shaders from features, and
  `<support/context_draw.hxx>` has the host model. To add a dirty flag, add a line to `getChanges()`.
- A test of a barrier for one buffer needs another render target for the second pass. Otherwise the
  barrier of the target flushes the one of the buffer too, and a missing one is not noticed.
- A new descriptor heap is only bound after eight parts of 1 MiB are used up. Tests call
  `createDescriptorRange()` to get there. With descriptor heaps, uniform buffers are push data, so
  only textures fill the heap.
- Not tested: storage descriptors in graphics shaders, with the hazards and unrolled draws that
  follow from them. Nothing in Direct3D 9 has them.

## What comes with the context

**On the device** (orchestrator): in `device.hxx`, forward-declare `class SwvkContext;` and add
`[[nodiscard]] auto createContext() -> Rc<SwvkContext>;`; in `device.cxx`, include
`<swtor-vk/context.hxx>` and return `makeRc<SwvkContext>(Rc<SwvkDevice>(this))`. `device.hxx` must
not include `context.hxx`. In `objects.hxx`, the accessors of the meta operations.

**The command stream thread** (`dxvk_cs.h`, 610 lines, and `dxvk_cs.cpp`, 280): `SwvkCsThread`,
`SwvkCsChunk`, `SwvkCsChunkRef`, `SwvkCsChunkPool`, `SwvkCsCmd` and the data blocks for merged
draws. An item of its own, possible now: it includes the headers of the device and the context, but
only calls `addStatCtr` of both and passes a `SwvkContext*` to its commands. From the utilities it
takes `Thread`, `Mutex` and condition variables, and the counters `kCsSyncCount`, `kCsSyncTicks`,
`kCsIdleTicks` and `kCsChunkCount`. Its test needs a context that links, which it does. The commands
are objects of any type in raw memory, a linked list built with placement new and pointer
arithmetic: expect that part to be hard to get through lint.

**The stand-in classes** named `SwvkContext` in `tests/swtor-vk/gpu_event_test.cxx` and
`tests/real/sync_real_test.cxx` break the one-definition rule now that the library has the real
class. They link and pass today, because their only method has a signature of its own. Replace them
with the real context and its `signalGpuEvent`.

**Scope, for the owner to confirm:** the compute path of the context is not ported: `dispatch`,
`dispatchIndirect` and all state for compute pipelines, including the compute part of upstream's
`DxvkContextState`. Nothing in `src/d3d9`, the HUD or the swap chain blitter dispatches through the
context. Format conversion and the meta operations bind their compute pipelines through the command
list. With this, nothing calls `createComputePipeline` of the pipeline manager any more.

## Where it will be hardest

1. **`commitGraphicsState` and the dirty flags** (`draw`, `pipeline`, `resources`). Forty lines of
   conditions decide what is set up again, and every method of three groups sets or clears one of
   the flags. A missing one shows as a wrong image in one frame, with no validation message. Only
   drawing many combinations in random order and comparing with drawing each of them in a new
   context finds that.
2. **Render passes that change after they began** (`renderpass`, with `clear` and `resolve`).
   Deferred clears, folded resolves and store operations have three places where they can happen,
   and
   which one is taken depends on the driver. On this machine the way for tilers only runs with
   `swvk.tilerMode = True`.
3. **`relocateResources` and `ensureImageCompatibility`** (`storage`). They replace the memory of an
   image that may be bound, in different layouts and initialized in part, in the middle of a
   list. Everybody calls the second one, and pointers and references into the image or the list of
   clears are stale afterwards.

## Inventory

Every method that `dxvk_context.h` declares, one row for each overload in the source. KEEP: the D3D9
frontend or something that is kept reaches it. DROP: only something that is not ported does. DEAD:
no
caller in upstream. "Callers" are lines in `src/d3d9` (without the `d3d9_` of the file name), then
methods of the context. These are found by name, so all overloads of a method list the same ones.
Methods with a line in the header are defined there and have no lines
counted. 205 rows are KEEP, 64 DROP, 3 DEAD. Besides these, `checkResourceHazards`
and others lose the parameters that only had one value left.

| Method | Lines | Size | Callers | Verdict | Group | Note |
| ------ | ----- | ---- | ------- | ------- | ----- | ---- |
| `SwvkContext` | 13-84 | 72 | none | KEEP | `context` |  |
| `~SwvkContext` | 87-89 | 3 | none | KEEP | `context` |  |
| `beginRecording` | 92-109 | 18 | device:89 ; internal: flushCommandList | KEEP | `context` |  |
| `endRecording` | 112-127 | 16 | flushCommandList | KEEP | `context` |  |
| `endFrame` | 130-137 | 8 | swapchain:209, 942 | KEEP | `context` |  |
| `flushCommandList` | 140-164 | 25 | device:6172; initializer:165; swapchain:944 | KEEP | `context` |  |
| `synchronizeWsi` | header 87 |  | swapchain:943 | KEEP | `context` |  |
| `beginExternalRendering` | 167-173 | 7 | device:5446; swapchain:936 | KEEP | `context` |  |
| `beginQuery` | 176-178 | 3 | query:264 | KEEP | `context` |  |
| `endQuery` | 181-183 | 3 | query:284 | KEEP | `context` |  |
| `bindRenderTargets` | header 121 |  | device:6819 | KEEP | `context` |  |
| `bindDrawBuffers` | header 145 |  | (D3D11) | DROP |  | indirect draws |
| `bindIndexBuffer` | header 162 |  | device:474, 1923, 3283, 3286, ... | KEEP | `context` |  |
| `bindIndexBufferRange` | header 179 |  | (D3D11) | DROP |  | D3D11 only |
| `bindUniformBuffer` | header 199 |  | constant_buffer:116 | KEEP | `context` |  |
| `bindUniformBufferRange` | header 214 |  | constant_buffer:48, 62 | KEEP | `context` |  |
| `bindResourceImageView` | header 231 |  | device:7278, 7287, 8827 | KEEP | `context` |  |
| `bindResourceBufferView` | header 250 |  | device:3415 (software vertex processing), 3418 (software vertex processing) | KEEP | `context` | its only caller is dropped; kept, since the descriptor updates handle buffer views |
| `bindResourceSampler` | header 271 |  | device:7260 | KEEP | `context` |  |
| `bindShader` | header 289 |  | device:3401, 3414, 3419, 7616, ... | KEEP | `context` |  |
| `bindVertexBuffer` | header 338 |  | device:477, 1930, 3216, 3218, ... | KEEP | `context` |  |
| `bindVertexBufferRange` | header 356 |  | device:7798 | KEEP | `context` |  |
| `bindXfbBuffer` | header 373 |  | (D3D11) | DROP |  | transform feedback |
| `blitImageView` | 186-225 | 40 | bridge:254 (dropped); device:1510; swapchain:440 | KEEP | `blit` |  |
| `clearBuffer` | 228-259 | 32 | (D3D11) | DROP |  | D3D11 only |
| `clearBufferView` | 262-320 | 59 | clearRenderTarget | DROP |  | D3D11 only; `clearRenderTarget` calls it for shadow attachments |
| `clearRenderTarget` | 323-386 | 64 | device:1650, 2033 ; internal: clearImageViewFb, copyImageClear | KEEP | `clear` |  |
| `clearImageView` | 389-413 | 25 | device:1616, 1652, 2045 | KEEP | `clear` |  |
| `copyBuffer` | 416-452 | 37 | device:3439, 5638 ; internal: copyBufferRegion | KEEP | `context` |  |
| `copyBufferRegion` | 455-483 | 29 | (D3D11) | DROP |  | D3D11 only |
| `copyBufferToImage` | 486-507 | 22 | device:5395 ; internal: acquireShadowAttachment | KEEP | `copy_buffer` |  |
| `copyImage` | 510-545 | 36 | bridge:205 (dropped); device:1462, 8579 ; internal: copyImageRegion | KEEP | `copy_image` |  |
| `copyImageRegion` | 548-612 | 65 | (D3D11) | DROP |  | D3D11 only |
| `copyImageToBuffer` | 615-635 | 21 | bridge:280 (dropped); device:1217, 5139; swapchain:463 ; internal: releaseShadowAttachment | KEEP | `copy_buffer` |  |
| `copyPackedBufferImage` | 638-774 | 137 | (D3D11) | DROP |  | D3D11 only |
| `copySparsePagesToBuffer` | 777-786 | 10 | (D3D11) | DROP |  | sparse |
| `copySparsePagesFromBuffer` | 789-798 | 10 | (D3D11) | DROP |  | sparse |
| `discardImage` | 801-818 | 18 | (D3D11) | DROP |  | D3D11 only |
| `dispatch` | 821-835 | 15 | (D3D11) | DROP |  | compute: no dispatch in `src/d3d9` |
| `dispatchIndirect` | 838-860 | 23 | (D3D11) | DROP |  | compute |
| `draw` | 863-867 | 5 | device:3108, 3217, 3417 | KEEP | `draw` |  |
| `drawIndirect` | 870-876 | 7 | (D3D11) | DROP |  | indirect draws |
| `drawIndirectCount` | 879-885 | 7 | (D3D11) | DROP |  | indirect draws |
| `drawIndexed` | 888-892 | 5 | device:3171, 3284 | KEEP | `draw` |  |
| `drawIndexedIndirect` | 895-901 | 7 | (D3D11) | DROP |  | indirect draws |
| `drawIndexedIndirectCount` | 904-910 | 7 | (D3D11) | DROP |  | indirect draws |
| `drawIndirectXfb` | 913-930 | 18 | (D3D11) | DROP |  | transform feedback |
| `emitGraphicsBarrier` | 1158-1177 | 20 | device:6428 | KEEP | `context` |  |
| `acquireExternalResource` | 1180-1220 | 41 | (D3D11) | DROP |  | keyed mutexes |
| `releaseExternalResource` | 1223-1244 | 22 | (D3D11) | DROP |  | keyed mutexes |
| `generateMipmaps` | 1248-1304 | 57 | device:5466 | KEEP | `blit` |  |
| `initBuffer` | 933-986 | 54 | initializer:78 | KEEP | `storage` |  |
| `initImage` | 989-1105 | 117 | initializer:106; swapchain:1085 | KEEP | `storage` |  |
| `initSparseImage` | 1108-1155 | 48 | (D3D11) | DROP |  | sparse |
| `invalidateBuffer` | 1307-1345 | 39 | constant_buffer:47, 142; device:4861, 5565 ; internal: allocateScratchMemory, prepareOutOfOrderTransfer, relocateResources | KEEP | `context` |  |
| `ensureBufferAddress` | 1348-1356 | 9 | (D3D11) | DROP |  | D3D11 interop |
| `invalidateImage` | 1359-1364 | 6 | (D3D11) | DROP |  | D3D11 only; `invalidateImageWithUsage` stays |
| `invalidateImageWithUsage` | 1367-1437 | 71 | invalidateImage, relocateResources | KEEP | `storage` |  |
| `ensureImageCompatibility` | 1440-1569 | 130 | device:1596, 1632, 6450; swapchain:932 ; internal: commitGraphicsState, copyBufferToImageFb, copyImageFb, copyImageInline, copyImageToBufferCs, ... | KEEP | `storage` |  |
| `pushData` | header 934 |  | device:3416, 6661 | KEEP | `context` |  |
| `resolveImage` | 1823-1926 | 104 | bridge:215 (dropped); device:1475, 8601; swapchain:334 | KEEP | `resolve` |  |
| `transformImage` | 1929-1943 | 15 | device:8621; interop:229 (dropped) | KEEP | `context` |  |
| `updateBuffer` | 2688-2710 | 23 | (D3D11) | DROP |  | D3D11 only |
| `uploadBuffer` | 2713-2739 | 27 | constant_buffer:144 | KEEP | `context` |  |
| `uploadImage` | 2742-2758 | 17 | (D3D11) | DROP |  | D3D11 only: D3D9 uploads with `copyBufferToImage` |
| `setViewports` | 2761-2782 | 22 | device:6888 | KEEP | `pipeline` |  |
| `setBlendConstants` | 2785-2791 | 7 | device:7028 | KEEP | `pipeline` |  |
| `setDepthBias` | 2794-2800 | 7 | device:7121 | KEEP | `pipeline` |  |
| `setDepthBiasRepresentation` | 2803-2809 | 7 | device:118 | KEEP | `pipeline` |  |
| `setDepthBounds` | 2812-2818 | 7 | device:7510 | KEEP | `pipeline` |  |
| `setStencilReference` | 2821-2827 | 7 | device:7183 | KEEP | `pipeline` |  |
| `setInputAssemblyState` | 2830-2837 | 8 | device:8509 | KEEP | `pipeline` |  |
| `setInputLayout` | 2840-2904 | 65 | device:7736, 7750 | KEEP | `pipeline` |  |
| `setRasterizerState` | 2907-2939 | 33 | device:7100 | KEEP | `pipeline` |  |
| `setMultisampleState` | 2942-2951 | 10 | device:6942 | KEEP | `pipeline` |  |
| `setDepthStencilState` | 2954-2966 | 13 | device:7077 | KEEP | `pipeline` |  |
| `setLogicOpState` | 2969-2976 | 8 | device:93 | KEEP | `pipeline` |  |
| `setBlendMode` | 2979-2993 | 15 | device:7013 | KEEP | `pipeline` |  |
| `setSpecConstants` | header 1161 |  | device:9174 | KEEP | `context` | no bind point |
| `setBarrierControl` | 2996-3016 | 21 | (D3D11) | DROP |  | D3D11 only, so the flags are always clear |
| `updatePageTable` | 3019-3107 | 89 | (D3D11) | DROP |  | sparse |
| `launchCuKernelNVX` | 3131-3167 | 37 | (D3D11) | DROP |  | D3D11 interop |
| `signalGpuEvent` | 3110-3128 | 19 | query:288 | KEEP | `context` |  |
| `writeTimestamp` | 3170-3172 | 3 | query:268, 280 | KEEP | `context` |  |
| `signal` | 3175-3177 | 3 | device:6170, 6171 | KEEP | `context` |  |
| `waitFence` | 3180-3182 | 3 | (D3D11) | DROP |  | D3D11 fences; the list has it |
| `signalFence` | 3185-3187 | 3 | (D3D11) | DROP |  | D3D11 fences; the list has it |
| `beginDebugLabel` | 3289-3292 | 4 | annotation:138 | KEEP | `context` |  |
| `endDebugLabel` | 3295-3298 | 4 | annotation:149 | KEEP | `context` |  |
| `insertDebugLabel` | 3301-3304 | 4 | annotation:168 | KEEP | `context` |  |
| `addStatCtr` | header 1297 |  | `dxvk_cs.cpp`:251 | KEEP | `context` |  |
| `setDebugName` | 3307-3310 | 4 | (D3D11) | DROP |  | D3D11 only |
| `blitImageFb` | 3313-3464 | 152 | blitImageView | KEEP | `blit` |  |
| `blitImageHw` | 3467-3504 | 38 | blitImageView | KEEP | `blit` |  |
| `copyImageBufferData` | 3507-3609 | 103 | copyBufferToImageHw, copyImageToBufferHw, uploadImageHw | KEEP | `copy_buffer` |  |
| `copyBufferToImageHw` | 3612-3660 | 49 | copyBufferToImage | KEEP | `copy_buffer` |  |
| `copyBufferToImageFb` | 3663-3918 | 256 | copyBufferToImage, uploadImageFb | KEEP | `copy_buffer` |  |
| `copyImageToBufferHw` | 3921-3962 | 42 | copyImageToBuffer | KEEP | `copy_buffer` |  |
| `copyImageToBufferCs` | 3965-4107 | 143 | copyImageToBuffer | KEEP | `copy_buffer` |  |
| `clearImageViewFb` | 4110-4299 | 190 | clearImageView | KEEP | `clear` |  |
| `clearImageViewCs` | 4302-4364 | 63 | clearImageView | KEEP | `clear` |  |
| `copyImageHw` | 4367-4463 | 97 | copyImage | KEEP | `copy_image` |  |
| `copyImageFb` | 4466-4704 | 239 | copyImage | KEEP | `copy_image` |  |
| `copyImageClear` | 4707-4762 | 56 | copyImage | KEEP | `copy_image` |  |
| `copyImageInline` | 4765-5023 | 259 | copyImage | KEEP | `copy_image` |  |
| `copySparsePages` | 5026-5044 | 19 | copySparsePagesFromBuffer, copySparsePagesToBuffer | DROP |  | sparse |
| `copySparseBufferPages` | 5047-5093 | 47 | copySparsePages | DROP |  | sparse |
| `copySparseImagePages` | 5096-5159 | 64 | copySparsePages | DROP |  | sparse |
| `drawGeneric` | 1572-1686 | 115 | draw, drawIndexed | KEEP | `draw` |  |
| `drawIndirectGeneric` | 1689-1753 | 65 | drawIndexedIndirect, drawIndirect | DROP |  | indirect draws |
| `drawIndirectCountGeneric` | 1756-1799 | 44 | drawIndexedIndirectCount, drawIndirectCount | DROP |  | indirect draws |
| `computeDrawCount` | 1802-1820 | 19 | drawIndirectCountGeneric, drawIndirectGeneric | DROP |  | indirect draws |
| `generateMipmapsHw` | 5162-5213 | 52 | generateMipmaps | KEEP | `blit` |  |
| `generateMipmapsFb` | 5216-5330 | 115 | generateMipmaps | KEEP | `blit` |  |
| `generateMipmapsCs` | 5333-5458 | 126 | generateMipmaps | KEEP | `blit` |  |
| `resolveImageHw` | 5461-5506 | 46 | resolveImage | KEEP | `resolve` |  |
| `resolveImageRp` | 5509-5606 | 98 | flushImplicitResolves, flushResolves, resolveImage | KEEP | `resolve` |  |
| `resolveImageFb` | 5609-5829 | 221 | flushImplicitResolves, resolveImage | KEEP | `resolve` |  |
| `resolveImageClear` | 5832-5888 | 57 | resolveImageInline | KEEP | `resolve` |  |
| `resolveImageInline` | 5891-6038 | 148 | resolveImage | KEEP | `resolve` |  |
| `uploadImageFb` | 6041-6070 | 30 | uploadImage | DROP |  | only `uploadImage` |
| `uploadImageHw` | 6073-6116 | 44 | uploadImage | DROP |  | only `uploadImage` |
| `acquireShadowAttachment` | 1946-1954 | 9 | acquireShadowAttachments | DROP |  | `SwvkAttachment` has no shadow buffer: only D3D11 sets it |
| `releaseShadowAttachment` | 1957-1965 | 9 | clearRenderTarget, releaseShadowAttachments | DROP |  | `SwvkAttachment` has no shadow buffer: only D3D11 sets it |
| `acquireShadowAttachments` | 1968-1975 | 8 | beginRenderPass | DROP |  | `SwvkAttachment` has no shadow buffer: only D3D11 sets it |
| `releaseShadowAttachments` | 1978-1985 | 8 | endRenderPass | DROP |  | `SwvkAttachment` has no shadow buffer: only D3D11 sets it |
| `determineClearStoreOp` | 1988-1997 | 10 | performClears | KEEP | `clear` | file-local |
| `batchClear` | 2000-2083 | 84 | flushClears, flushDeferredClear | KEEP | `clear` |  |
| `performClears` | 2086-2190 | 105 | flushClears, flushDeferredClear | KEEP | `clear` |  |
| `deferClear` | 2193-2218 | 26 | clearRenderTarget, resolveImageClear | KEEP | `clear` |  |
| `deferDiscard` | 2221-2237 | 17 | clearRenderTarget, discardRenderTarget | KEEP | `clear` |  |
| `hoistInlineClear` | 2240-2254 | 15 | clearImageViewFb, flushClearsInline | KEEP | `clear` | file-local |
| `flushClearsInline` | 2257-2317 | 61 | clearImageViewFb, commitGraphicsState, copyImageInline, resolveImageInline | KEEP | `clear` |  |
| `flushClears` | 2320-2342 | 23 | prepareShaderReadableImages | KEEP | `clear` |  |
| `flushRenderPassDiscards` | 2345-2381 | 37 | renderPassUnbindFramebuffer | KEEP | `renderpass` |  |
| `flushRenderPassResolves` | 2384-2525 | 142 | renderPassUnbindFramebuffer | KEEP | `renderpass` |  |
| `flushResolves` | 2528-2567 | 40 | endRenderPass | KEEP | `renderpass` |  |
| `finalizeLoadStoreOps` | 2570-2654 | 85 | renderPassUnbindFramebuffer | KEEP | `renderpass` |  |
| `adjustAttachmentLoadStoreOps` | 2657-2674 | 18 | finalizeLoadStoreOps | KEEP | `renderpass` | file-local |
| `adjustRenderArea` | 2677-2685 | 9 | clearImageViewFb, copyImageInline, flushClearsInline, updateDynamicState | KEEP | `context` | `SwvkOutputMergerState::adjustRenderArea` |
| `beginRenderPass` | 6119-6171 | 53 | clearImageViewFb, commitGraphicsState | KEEP | `renderpass` |  |
| `endRenderPass` | 6174-6233 | 60 | commitComputeState, endCurrentPass, endFrame | KEEP | `renderpass` |  |
| `endCurrentPass` | 6236-6239 | 4 | acquireExternalResource, blitImageView, clearBuffer, clearBufferView, clearImageViewCs, ... | KEEP | `renderpass` | is `endRenderPass`, since there are no compute passes |
| `acquireRenderTargets` | 6242-6329 | 88 | renderPassBindFramebuffer | KEEP | `renderpass` |  |
| `releaseRenderTargets` | 6332-6336 | 5 | renderPassUnbindFramebuffer | KEEP | `renderpass` |  |
| `renderPassStartUnsynchronized` | 6339-6356 | 18 | commitGraphicsState | KEEP | `draw` |  |
| `renderPassBindFramebuffer` | 6359-6564 | 206 | beginRenderPass | KEEP | `renderpass` |  |
| `renderPassUnbindFramebuffer` | 6567-6591 | 25 | endRenderPass | KEEP | `renderpass` |  |
| `resetRenderPassOps` | 6594-6602 | 9 | beginRenderPass, updateRenderTargets | KEEP | `renderpass` | file-local |
| `startTransformFeedback` | 6605-6640 | 36 | updateTransformFeedbackState | DROP |  | transform feedback |
| `pauseTransformFeedback` | 6643-6665 | 23 | commitGraphicsState, endRenderPass, updateTransformFeedbackState | DROP |  | transform feedback |
| `unbindComputePipeline` | 6668-6673 | 6 | invalidateState, updateGraphicsPipeline | DROP |  | compute: only `dispatch` and `dispatchIndirect` get there |
| `updateComputePipelineState` | 6676-6729 | 54 | commitComputeState | DROP |  | compute: only `dispatch` and `dispatchIndirect` get there |
| `unbindGraphicsPipeline` | 6732-6754 | 23 | copyImageInline, invalidateState, updateComputePipelineState | KEEP | `context` |  |
| `updateGraphicsPipeline` | 6757-6793 | 37 | commitGraphicsState | KEEP | `pipeline` |  |
| `updateGraphicsPipelineState` | 6796-6954 | 159 | commitGraphicsState | KEEP | `pipeline` |  |
| `getGraphicsPipelineDebugColor` | 6957-6965 | 9 | updateGraphicsPipelineState | KEEP | `pipeline` | file-local, takes the flags |
| `resetSpecConstants` | 6968-6990 | 23 | updateComputePipelineState, updateGraphicsPipeline | KEEP | `pipeline` |  |
| `updateSpecConstants` | 6993-7009 | 17 | commitGraphicsState, updateComputePipelineState | KEEP | `pipeline` |  |
| `invalidateState` | 7012-7015 | 4 | blitImageFb, clearBufferView, clearImageViewCs, copyBufferToImageFb, copyImageFb, ... | KEEP | `context` | is `unbindGraphicsPipeline` |
| `updateSamplerSet` | 7017-7043 | 27 | updateComputePipelineState, updateDescriptorHeapBindings, updateGraphicsPipelineState | KEEP | `resources` |  |
| `updateResourceBindings` | 7046-7060 | 15 | updateComputeShaderResources, updateGraphicsShaderResources | KEEP | `resources` |  |
| `updateDescriptorSetsBindings` | 7063-7308 | 246 | updateResourceBindings | KEEP | `resources` |  |
| `updateDescriptorHeapBindings` | 7311-7516 | 206 | updateResourceBindings | KEEP | `resources` |  |
| `updatePushDataBindings` | 7519-7577 | 59 | updateResourceBindings | KEEP | `resources` |  |
| `updateComputeShaderResources` | 7580-7585 | 6 | commitComputeState | DROP |  | compute: only `dispatch` and `dispatchIndirect` get there |
| `updateGraphicsShaderResources` | 7588-7606 | 19 | commitGraphicsState | KEEP | `resources` |  |
| `makeFramebufferInfo` | 7609-7612 | 4 | SwvkContext, updateRenderTargets | KEEP | `context` |  |
| `updateRenderTargets` | 7615-7662 | 48 | clearImageViewFb, commitGraphicsState | KEEP | `renderpass` |  |
| `flushDeferredClear` | 7665-7703 | 39 | acquireResources, invalidateImageWithUsage, prepareSharedImages | KEEP | `context` |  |
| `findDeferredClear` | 7706-7716 | 11 | copyImageClear, resolveImageClear | KEEP | `context` |  |
| `findOverlappingDeferredClear` | 7719-7730 | 12 | clearImageViewFb, copyImageInline, prepareOutOfOrderTransfer, resolveImageInline | KEEP | `context` |  |
| `findOverlappingDeferredResolve` | 7733-7743 | 11 | prepareOutOfOrderTransfer | KEEP | `context` |  |
| `isBoundAsRenderTarget` | 7746-7757 | 12 | copyImageInline, prepareOutOfOrderTransfer | KEEP | `context` |  |
| `findColorAttachmentIndex` | 7760-7777 | 18 | copyImageInline | KEEP | `context` |  |
| `updateIndexBufferBinding` | 7780-7807 | 28 | commitGraphicsState | KEEP | `draw` |  |
| `updateVertexBufferBindings` | 7810-7881 | 72 | commitGraphicsState | KEEP | `draw` |  |
| `updateTransformFeedbackBuffers` | 7884-7916 | 33 | updateTransformFeedbackState | DROP |  | transform feedback |
| `updateTransformFeedbackState` | 7919-7928 | 10 | commitGraphicsState | DROP |  | transform feedback |
| `updateDynamicState` | 7931-8145 | 215 | commitGraphicsState | KEEP | `pipeline` |  |
| `updatePushData` | 8148-8194 | 47 | commitComputeState, commitGraphicsState | KEEP | `resources` |  |
| `beginComputePass` | 8197-8206 | 10 | commitComputeState | DROP |  | compute: only `dispatch` and `dispatchIndirect` get there |
| `endComputePass` | 8209-8211 | 3 | endCurrentPass | DROP |  | compute: only `dispatch` and `dispatchIndirect` get there |
| `commitComputeState` | 8214-8252 | 39 | dispatch, dispatchIndirect | DROP |  | compute: only `dispatch` and `dispatchIndirect` get there |
| `commitGraphicsState` | 8255-8424 | 170 | drawGeneric, drawIndirectCountGeneric, drawIndirectGeneric, drawIndirectXfb | KEEP | `draw` |  |
| `checkResourceHazards` | 8427-8554 | 128 | checkComputeHazards, checkGraphicsHazards | KEEP | `draw` |  |
| `checkComputeHazards` | 8557-8572 | 16 | commitComputeState | DROP |  | compute: only `dispatch` and `dispatchIndirect` get there |
| `checkGraphicsHazards` | 8575-8668 | 94 | commitGraphicsState | KEEP | `draw` |  |
| `checkBufferBarrier` | 8671-8680 | 10 | checkComputeHazards, checkGraphicsHazards, checkResourceHazards | KEEP | `draw` |  |
| `checkBufferViewBarrier` | 8683-8691 | 9 | checkResourceHazards | KEEP | `draw` |  |
| `checkImageViewBarrier` | 8694-8702 | 9 | checkResourceHazards | KEEP | `draw` |  |
| `getAllowedStorageHazards` | header 1803 |  | checkResourceBarrier | DROP |  | always empty without barrier control |
| `emitMemoryBarrier` | 8705-8721 | 17 | none | DEAD |  | no caller |
| `trackDrawBuffer` | 8724-8737 | 14 | commitGraphicsState, dispatchIndirect | DROP |  | only for indirect draws |
| `ensureImageViewCompatibility` | 8740-8775 | 36 | blitImageFb | KEEP | `storage` |  |
| `relocateResources` | 8778-9063 | 286 | ensureImageCompatibility, relocateQueuedResources | KEEP | `storage` |  |
| `relocateQueuedResources` | 9066-9125 | 60 | endRecording | KEEP | `storage` |  |
| `createBlitSampler` | 9128-9139 | 12 | blitImageFb, generateMipmapsCs, generateMipmapsFb | KEEP | `blit` |  |
| `lookupGraphicsPipeline` | 9142-9150 | 9 | updateGraphicsPipeline | KEEP | `pipeline` |  |
| `lookupComputePipeline` | 9153-9161 | 9 | updateComputePipelineState | DROP |  | compute: only `dispatch` and `dispatchIndirect` get there |
| `createZeroBuffer` | 9164-9202 | 39 | initBuffer, initImage | KEEP | `storage` |  |
| `allocateSpecDataBuffer` | 9205-9224 | 20 | updateDescriptorSetsBindings | KEEP | `resources` |  |
| `freeZeroBuffer` | 9227-9238 | 12 | flushCommandList | KEEP | `context` |  |
| `resizeDescriptorArrays` | 9241-9257 | 17 | updateDescriptorSetsBindings | KEEP | `resources` |  |
| `flushImplicitResolves` | 9260-9282 | 23 | commitComputeState, commitGraphicsState | KEEP | `resolve` |  |
| `beginCurrentCommands` | 9285-9333 | 49 | beginExternalRendering, beginRecording, splitCommands | KEEP | `context` |  |
| `endCurrentCommands` | 9336-9350 | 15 | beginExternalRendering, endRecording, splitCommands | KEEP | `context` |  |
| `splitCommands` | 9353-9363 | 11 | updatePageTable | DROP |  | only `updatePageTable` |
| `discardRenderTarget` | 9366-9391 | 26 | discardImage | DROP |  | only `discardImage` |
| `flushImageLayoutTransitions` | 9394-9423 | 30 | acquireExternalResource, acquireResources, flushRenderPassResolves, initImage, invalidateImageWithUsage, ... | KEEP | `context` |  |
| `addImageLayoutTransition` | 9426-9455 | 30 | addImageInitTransition, transitionImageLayout | KEEP | `context` |  |
| `addImageLayoutTransition` | 9458-9484 | 27 | addImageInitTransition, transitionImageLayout | DEAD |  | the overload with `discard`: no caller |
| `addImageInitTransition` | 9487-9496 | 10 | initImage, uploadImageHw | KEEP | `context` |  |
| `trackNonDefaultImageLayout` | 9499-9507 | 9 | transitionImageLayout | KEEP | `context` |  |
| `overlapsRenderTarget` | 9510-9543 | 34 | restoreImageLayout | KEEP | `context` |  |
| `restoreImageLayout` | 9546-9597 | 52 | restoreImageLayouts | KEEP | `context` |  |
| `restoreImageLayouts` | 9600-9632 | 33 | prepareShaderReadableImages, prepareSharedImages | KEEP | `context` |  |
| `prepareShaderReadableImages` | 9635-9653 | 19 | beginRenderPass, endRenderPass | KEEP | `context` |  |
| `prepareSharedImages` | 9656-9674 | 19 | endCurrentCommands | KEEP | `context` |  |
| `transitionImageLayout` | 9677-9751 | 75 | acquireExternalResource, acquireResources, flushRenderPassResolves, invalidateImageWithUsage, restoreImageLayout | KEEP | `context` |  |
| `acquireResources` | 9754-9881 | 128 | acquireRenderTargets, ensureImageCompatibility, releaseExternalResource, relocateResources, syncResources, ... | KEEP | `context` |  |
| `releaseResources` | 9884-9924 | 41 | acquireExternalResource, releaseRenderTargets, syncResources | KEEP | `context` |  |
| `syncResources` | 9927-9934 | 8 | blitImageFb, blitImageHw, clearBuffer, clearBufferView, clearImageViewCs, ... | KEEP | `context` |  |
| `accessMemory` | 9937-9952 | 16 | acquireResources, createZeroBuffer, emitGraphicsBarrier, endRenderPass, initImage | KEEP | `context` |  |
| `accessImage` | 9955-9969 | 15 | accessImageRegion, flushRenderPassResolves, initImage, initSparseImage, releaseResources | KEEP | `context` |  |
| `accessImage` | 9972-9982 | 11 | accessImageRegion, flushRenderPassResolves, initImage, initSparseImage, releaseResources | KEEP | `context` |  |
| `accessImage` | 9985-10054 | 70 | accessImageRegion, flushRenderPassResolves, initImage, initSparseImage, releaseResources | KEEP | `context` |  |
| `accessImageRegion` | 10057-10071 | 15 | copyImageInline, releaseResources | KEEP | `context` | merged: `copyImageInline` passes the target itself |
| `accessImageRegion` | 10074-10139 | 66 | copyImageInline, releaseResources | KEEP | `context` |  |
| `accessImageTransfer` | 10142-10196 | 55 | initImage, releaseResources, uploadImageHw | KEEP | `context` |  |
| `accessBuffer` | 10199-10212 | 14 | accessDrawBuffer, accessDrawCountBuffer, releaseResources, startTransformFeedback, updateIndexBufferBinding, ... | KEEP | `context` | merged into one overload |
| `accessBuffer` | 10215-10250 | 36 | accessDrawBuffer, accessDrawCountBuffer, releaseResources, startTransformFeedback, updateIndexBufferBinding, ... | KEEP | `context` | the target is always the regular use of the buffer, so it is no parameter |
| `accessBuffer` | 10253-10265 | 13 | accessDrawBuffer, accessDrawCountBuffer, releaseResources, startTransformFeedback, updateIndexBufferBinding, ... | KEEP | `context` |  |
| `accessBuffer` | 10268-10283 | 16 | accessDrawBuffer, accessDrawCountBuffer, releaseResources, startTransformFeedback, updateIndexBufferBinding, ... | DROP |  | slice with target: only for transform feedback |
| `accessBuffer` | 10286-10297 | 12 | accessDrawBuffer, accessDrawCountBuffer, releaseResources, startTransformFeedback, updateIndexBufferBinding, ... | KEEP | `context` |  |
| `accessBuffer` | 10300-10315 | 16 | accessDrawBuffer, accessDrawCountBuffer, releaseResources, startTransformFeedback, updateIndexBufferBinding, ... | DEAD |  | view with target: no caller |
| `accessBufferTransfer` | 10318-10351 | 34 | initBuffer, releaseResources, uploadBuffer | KEEP | `context` |  |
| `accessDrawBuffer` | 10354-10363 | 10 | dispatchIndirect, drawIndirectCountGeneric, drawIndirectGeneric | DROP |  | indirect draws |
| `accessDrawCountBuffer` | 10366-10374 | 9 | drawIndirectCountGeneric, drawIndirectXfb | DROP |  | indirect draws |
| `flushBarriers` | 10377-10382 | 6 | acquireRenderTargets, acquireResources, commitComputeState, commitGraphicsState, emitGraphicsBarrier, ... | KEEP | `context` |  |
| `resourceHasAccess` | 10385-10401 | 17 | acquireResources, checkBufferBarrier, checkBufferViewBarrier, checkImageViewBarrier, copyImageInline, ... | KEEP | `context` |  |
| `resourceHasAccess` | 10404-10411 | 8 | acquireResources, checkBufferBarrier, checkBufferViewBarrier, checkImageViewBarrier, copyImageInline, ... | KEEP | `context` |  |
| `resourceHasAccess` | 10414-10450 | 37 | acquireResources, checkBufferBarrier, checkBufferViewBarrier, checkImageViewBarrier, copyImageInline, ... | KEEP | `context` |  |
| `resourceHasAccess` | 10453-10494 | 42 | acquireResources, checkBufferBarrier, checkBufferViewBarrier, checkImageViewBarrier, copyImageInline, ... | KEEP | `context` |  |
| `resourceHasAccess` | 10497-10502 | 6 | acquireResources, checkBufferBarrier, checkBufferViewBarrier, checkImageViewBarrier, copyImageInline, ... | KEEP | `context` |  |
| `getBarrierBatch` | 10505-10515 | 11 | accessBuffer, accessBufferTransfer, accessImage, accessImageRegion, accessImageTransfer, ... | KEEP | `context` |  |
| `prepareOutOfOrderTransfer` | 10518-10542 | 25 | acquireExternalResource, clearBuffer, clearBufferView, clearImageViewCs, copyBuffer, ... | KEEP | `context` |  |
| `prepareOutOfOrderTransfer` | 10545-10610 | 66 | acquireExternalResource, clearBuffer, clearBufferView, clearImageViewCs, copyBuffer, ... | KEEP | `context` |  |
| `prepareOutOfOrderTransfer` | 10613-10683 | 71 | acquireExternalResource, clearBuffer, clearBufferView, clearImageViewCs, copyBuffer, ... | KEEP | `context` |  |
| `prepareOutOfOrderTransition` | 10686-10691 | 6 | acquireRenderTargets | KEEP | `context` |  |
| `checkResourceBarrier` | header 2160 |  | checkBufferBarrier, checkBufferViewBarrier, checkImageViewBarrier | KEEP | `draw` | file-local, see the group |
| `getActivePipelineLayoutType` | header 2192 |  | updateDescriptorHeapBindings, updateDescriptorSetsBindings, updateGraphicsPipelineState, updatePushData, updatePushDataBindings | KEEP | `resources` | in the header, no bind point |
| `needsDrawBarriers` | 3190-3193 | 4 | drawGeneric, drawIndirectGeneric | KEEP | `draw` | in the header |
| `beginRenderPassDebugRegion` | 3196-3262 | 67 | beginRenderPass | KEEP | `renderpass` |  |
| `beginBarrierControlDebugRegion` | 3265-3286 | 22 | commitComputeState, commitGraphicsState | DROP |  | no label without barrier control |
| `pushDebugRegion` | 10857-10860 | 4 | beginBarrierControlDebugRegion, beginDebugLabel, beginRenderPassDebugRegion | KEEP | `context` |  |
| `popDebugRegion` | 10863-10885 | 23 | beginRenderPass, endDebugLabel, endRenderPass, setBarrierControl | KEEP | `context` |  |
| `hasDebugRegion` | 10888-10893 | 6 | beginBarrierControlDebugRegion | DROP |  | only the above |
| `beginActiveDebugRegions` | 10896-10899 | 4 | beginCurrentCommands | KEEP | `context` |  |
| `endActiveDebugRegions` | 10902-10905 | 4 | endCurrentCommands | KEEP | `context` |  |
| `allocateScratchMemory` | 10908-10945 | 38 | generateMipmapsCs | KEEP | `blit` |  |
| `trackUniformBufferBinding` | header 2224 |  | updateDescriptorHeapBindings, updateDescriptorSetsBindings, updatePushDataBindings | KEEP | `resources` |  |
| `trackBufferViewBinding` | header 2234 |  | updateDescriptorHeapBindings, updateDescriptorSetsBindings, updatePushDataBindings | KEEP | `resources` |  |
| `trackImageViewBinding` | header 2248 |  | updateDescriptorHeapBindings, updateDescriptorSetsBindings | KEEP | `resources` |  |
| `beginFrameCapture` | 10712-10718 | 7 | beginRecording | KEEP | `context` |  |
| `endFrameCapture` | 10721-10727 | 7 | endFrame | KEEP | `context` |  |
| `formatsAreImageCopyCompatible` | 10745-10778 | 34 | copyImage | KEEP | `copy_image` | file-local or in `CopyImageHelpers` (needs the device features) |
| `convertStencilOp` | 10694-10709 | 16 | updateDynamicState | KEEP | `pipeline` | file-local |
| `formatsAreBufferCopyCompatible` | 10730-10742 | 13 | copyBufferToImage, copyImageToBuffer, uploadImage | KEEP | `copy_buffer` | file-local |
| `formatsAreResolveCompatible` | 10781-10800 | 20 | resolveImageInline | KEEP | `resolve` | file-local |
| `sanitizeTexelBufferFormat` | 10803-10854 | 52 | copyBufferToImageFb, copyImageToBufferCs | KEEP | `copy_buffer` | file-local |
| `parseFrameCaptureEnv` | 10948-10975 | 28 | SwvkContext | KEEP | `context` | file-local |
