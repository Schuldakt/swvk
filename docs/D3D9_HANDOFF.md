# Direct3D 9 frontend: handoff

Status of `src/d3d9` as of 2026-12-25. `CLAUDE.md` and `docs/PORT_HANDOFF.md` hold the rules and
decisions for the whole port; this file only adds what is specific to the frontend. Upstream is
`src/d3d9` of the DXVK clone at `104cf5c7`.

## Build and check

The frontend is built when `SWVK_BUILD_D3D9` is on. It has its own build folder:

```sh
cmake --preset dev -B build-d3d9 -DSWVK_BUILD_D3D9=ON
cmake --build build-d3d9
ctest --test-dir build-d3d9 -R d3d9
clang-tidy -p build-d3d9 <file>
tools/port/d3d9/diff/run.sh           # differential tests against upstream, Git Bash
tools/port/d3d9/diff/run_shader.sh    # the same for shaders, fixed function and the adapter
tools/port/d3d9/diff/run_lowering.sh  # the same for the conversion to SPIR-V, see "Shader conversion"
tools/port/d3d9/diff_buffer/run.sh    # the same for buffers and their locks
tools/port/d3d9/diff_texture/run.sh   # the same for textures, surfaces and their copies
tools/port/d3d9/diff_state/run.sh     # the same for states, state blocks, constant buffers and queries
tools/port/d3d9/diff_interface/run.sh # the same for the interface object with its adapters
tools/port/d3d9/diff_swapchain/run.sh # two complete devices on the graphics card: resets and presenting
tools/port/d3d9/diff_draw/run.sh      # the same for draws and clears, see "Draw path"
```

- `src/d3d9/CMakeLists.txt` lists the ported files, `tests/d3d9/CMakeLists.txt` the tests. Every
  other file in `src/d3d9` is an empty placeholder. `src/d3d9/shaders` is not part of this work.
- `src/d3d9/CMakeLists.txt` defines `COM_STDMETHOD_CAN_THROW` for the whole library. Without it the
  Windows SDK declares the methods in `d3d9.h` as never throwing, and every override, including
  `ComObject::AddRef`, warns (`-Wmicrosoft-exception-spec`). Nothing outside of `src/d3d9` overrides
  a method from `d3d9.h` so far. The backend's `annotation` will, if it uses `d3d11_1.h`.
- `src/d3d9/CMakeLists.txt` also lists the generated shader headers, `<d3d9/shaders/X.hxx>`.

## Done

Every file here builds without warnings, is clean in clang-tidy and has a test. "Diff" means that
`tools/port/d3d9/diff` also compares it with the unmodified upstream source.

| Port (`<d3d9/...>`) | Upstream | Diff | Notes |
| ------------------- | -------- | ---- | ----- |
| `include` | `d3d9_include.h` | | Exports the SDK headers. No D3D9On12 part. |
| `adapter` | `d3d9_adapter.*` | yes | Without the interface, see "Interface changes". |
| `annotation` | `d3d9_annotation.*`, `dxvk_annotation.h` | | See "Interface, window, DLL". |
| `buffer` | `d3d9_buffer.*` | yes | The COM classes. Also on the real driver, with `common_buffer` and the locks in `device`. |
| `caps` | `d3d9_caps.h` | | |
| `common_buffer` | `d3d9_common_buffer.*` | yes | Without what only software vertex processing needs. |
| `common_texture` | `d3d9_common_texture.*` | yes | Without interop, shared handles and the 32-bit map mode. See "Textures". |
| `constant_layout` | `d3d9_constant_layout.h` | | |
| `constant_set` | `d3d9_constant_set.h`, part of `d3d9_state.h` | updates | |
| `constant_copy` | `d3d9_constant_copy.*` | yes | |
| `constant_buffer` | `d3d9_constant_buffer.*` | yes | Also on the real driver. |
| `cursor` | `d3d9_cursor.*` | | The system calls that move the mouse are not tested. |
| `device` (growing) | part of `d3d9_device.*` | locks | The command stream, flushes, staging memory, buffer locks. See "The device". |
| `device_draw.cxx`, `device_bind.cxx`, `device_fixed_function.cxx` | part of `d3d9_device.cpp` | yes | See "Draw path". |
| `device_misc.cxx` | part of `d3d9_device.cpp` | | Scenes, device loss, parent, caps, cursor position, stubs. |
| `device_state.cxx` | part of `d3d9_device.cpp` | yes | All setters and getters. See "State, state blocks, queries". |
| `device_swapchain.cxx` | part of `d3d9_device.cpp` | yes | Reset, presenting, swap chains, cursor images. See "Swap chain and reset". |
| `device_texture.cxx` | part of `d3d9_device.cpp` | yes | Creation, locks, uploads and copies of textures and surfaces, creation of buffers. |
| `device_child` | `d3d9_device_child.h` | | Tested through `vertex_declaration`. |
| `fixed_function` | `d3d9_fixed_function.*` | yes | The two shaders and their input signature. |
| `fixed_function_state` | part of `d3d9_state.h` | light, clip plane | Structure offsets are asserted. |
| `format` | `d3d9_format.*` | mapping, predicates | The table class is tested in the repo only. |
| `format_helpers` | `d3d9_format_helpers.*` | | Only on the real driver. |
| `initializer` | `d3d9_initializer.*` | yes | |
| `interface` | `d3d9_interface.*` | yes | Also on the real driver, with the queries of the game. |
| `main`, `d3d9.def`, `version.rc` | the same | exports | Only in the DLL, not in the library. |
| `monitor` | `d3d9_monitor.*` | formats | |
| `names` | `d3d9_names.*` | yes | |
| `options` | `d3d9_options.*` | | |
| `query` | `d3d9_query.*` | yes | Also on the real driver. |
| `resource` | `d3d9_resource.h` | yes | The diff is `tools/port/d3d9/diff_resource`, which also covers the inline methods of `common_texture`; `BUILD=<debug build folder> run.sh`: 417,733,882 checks, 0 mismatches. Has the one allowed `const_cast`. Volumes have no priority: their interface does not derive from `IDirect3DResource9`. |
| `shader` | part of `d3d9_shader.*` | | `D3D9CommonShader`, the COM objects, the module set. |
| `shader_analysis` | `d3d9_shader_analysis.*` | yes | |
| `shader_converter` | part of `d3d9_shader.*` | yes | The converter of the backend's shader object, conversion options, and the shader key. |
| `shader_lowering` | part of `d3d9_shader.cpp` | yes | The pass that maps constants and render states to buffers, push data and specialization constants. |
| `shader_resource_mapping` | part of `d3d9_shader.h` | | Binding slots. |
| `shader_validator` | `d3d9_shader_validator.*` | yes | |
| `spec_data` | part of `d3d9_state.h` | setters | |
| `subresource` (header) | `d3d9_subresource.h` | yes | With surfaces and volumes. |
| `surface`, `volume` | `d3d9_surface.*`, `d3d9_volume.*` | yes | |
| `swapchain` | `d3d9_swapchain.*` | yes | Without HDR. See "Swap chain and reset". |
| `texture` | `d3d9_texture.*` | yes | |
| `state` | `d3d9_state.*` | yes | With `fixed_function_state`, `constant_set` and `spec_data`. |
| `stateblock` | `d3d9_stateblock.*` | yes | |
| `util` | `d3d9_util.*` | most | Without `CastRefPrivate`, see below. |
| `vertex_declaration` | `d3d9_vertex_declaration.*` | yes | |
| `window` | `d3d9_window.*` | with `swapchain` | Tested with hidden windows. |

Last run of `run.sh`: 10,506,608 checks, 0 mismatches, now with `decodeInputAssemblyState`. Last run of `run_shader.sh`: see "Shader comparison".

`CastRefPrivate` of `d3d9_util.h` is not ported. `addTextureRefPrivate()` and `releaseTextureRefPrivate()` in
`<d3d9/texture.hxx>` replace it.

## Dependencies of the rest

"Backend" lists what is missing in `src/swtor-vk`. "Frontend" lists files of this directory, in lower
case, that have to come first. Almost every source calls methods of `D3D9DeviceEx`. "Device header"
below means that: the class exists and grows with every file, see "The device". The columns were written
before the backend had `cs`, `context` and `queue`; `docs/CONTEXT_PORT.md` says which context methods
work.

| Upstream file | Backend | Frontend |
| ------------- | ------- | -------- |
| `d3d9_state` (rest) | nothing | surface, texture; buffer and shader are done |
| `d3d9_query` | `gpu_query` source and `createGpuQuery` on the device, `context` (`beginQuery`, `endQuery`, `writeTimestamp`, `signalGpuEvent`) | device header |
| `d3d9_constant_buffer` | `context` (`bindUniformBuffer`, `bindUniformBufferRange`, `invalidateBuffer`, `uploadBuffer`), `cs` | device header |
| `d3d9_stateblock` | nothing | state, device header |
| `d3d9_device` (rest) | the unported groups of `context` | each part with the file that needs it; draws and state need everything above |
| `d3d9_swapchain` | `swapchain_blitter`, `hud`, `queue` (`presentImage`); `presenter` exists | surface, device header, window |
| `d3d9_hud` | `hud` items | device header |

Dropped: `d3d9_interfaces` (used by `d3d9_interop` only), and by the owner's decision `d3d9_bridge`,
`d3d9_interop`, `d3d9_on_12`, `d3d9_swvp_emu`.

Upstream has no `d3d9_mem`, `d3d9_multithread`, `d3d9_config` or `d3d9_spec_constants` at this
commit. Their contents are in `util_unmap.h`, `d3d9_device.h`, the configuration and
`D3D9SpecData`.

## Next steps

In the order in which they become portable:

1. Done: the draws, see "Draw path".
2. Done: swap chain and reset. Nothing of `d3d9_hud` is left to port.

## The device

The rule for every file from here on: **`D3D9DeviceEx` in `<d3d9/device.hxx>` is the real class, and it
grows.** It has the members and methods that finished files need, in upstream's order. A file that needs
more ports that part of `d3d9_device.cpp` with it, completely, or leaves it out and says so.

- The device includes the headers of what it creates. Those only forward-declare `D3D9DeviceEx` and
  must not include `<d3d9/device.hxx>`; their sources do. A template in a header that calls the device
  (`texture`) needs its bodies where the device is complete.
- The whole COM interface is ported; `device_unported.cxx` is gone. A device from a test's `DeviceSetup` has no swap
  chain, because nobody called `initialReset()`. `Present`, `Reset` and what else needs one must not be called on it;
  use `test::present9::World` of `tests/d3d9/swapchain_setup.hxx` for them.
- **Order of members:** `m_cs_chunk_pool`, `m_cs_thread`, `m_cs_chunk`, in this order. Chunks return to
  the pool when the thread and the current chunk go away. The bound objects stay last, because their
  destructors call the device.
- The constructor for the interface is in `device_misc.cxx`; the one without a parent is for tests.
- That other constructor takes the adapter, device type, focus window, behavior flags and the backend's device.
  Both read the options from the instance of the backend's device, which is the one of the interface.
- `emitCs()` records a command and is private, as upstream. `allocCsChunk()` and `injectCsChunk()` are
  public for the initializer. `emitCsCmd()` records a command whose data can grow until the next one.
- Never record a command that calls a context method that is not ported: the next synchronization hangs.
- Whoever creates an object in `D3DPOOL_DEFAULT` calls `incrementLosableCounter()` after the
  constructor; the destructor of the object decrements it. Upstream runs the initializer in between, so an
  exception there leaves the counter one too low.
- Tests: `tests/d3d9/device_setup.hxx` creates the real device on a fake or real backend device
  (`test::DeviceSetup`), and `countReferences()` tells its public references.
  `tools/port/d3d9/diff/d3d9/fake_device.hxx` defines another class with the same name for two of the
  comparisons. It must not be linked with `device.cxx`, so no test uses it.

### Locking buffers

`lockBuffer`, `unlockBuffer`, `flushBuffer`, `waitForResource` and `throttleAllocation` are complete. The
rules for flags and ranges are in `D3D9CommonBuffer::resolveLock`, a function without side effects. Draws call
`flushBuffer` for bound buffers with `needsUpload()`.

What the game does (`docs/SWTOR_API_TRACE.md`): static buffers are locked once with flags 0, dynamic ones
only with `DISCARD`. `NOOVERWRITE` and `READONLY` are never used on buffers.

`tools/port/d3d9/diff_buffer/run.sh [sessions [seed]]` runs random buffers, locks and options through the
unmodified `d3d9_device.cpp`, `d3d9_common_buffer.cpp` and `d3d9_buffer.cpp` and through the port, both on
a stand-in backend, and compares a log of everything. Runs of 2026-12-25
with 20,000 sessions each, seeds 1 to 3: 48,207,335 checks, 0 mismatches. Of 15 errors that were put into
the port on purpose, 14 were found; the other one lowered the limit for a submission from 30 to 29 MiB.

`real_d3d9_buffer_test` locks buffers of the game's sizes on the driver, with every flag, and compares
what the GPU copies out of them: 906 checks on three descriptor models, 0 validation messages. One part
writes 120 frames without waiting for the GPU in between; without the wait in `lockBuffer` it fails.

### Textures

`device_texture.cxx` has everything about textures but `GetFrontBufferData`, which is in `swapchain.cxx`.
`m_initializer` and `m_converter` are members with initializers of their own, so every constructor has them.
`emitCsChunk()` hands over the initializer's chunk first, and `executeFlush()` ends with
`notifyContextFlush()`.

- **Decision that the owner may still reverse:** `ComObject::addRefPrivate` and `releasePrivate` are virtual.
  `D3D9Surface` and `D3D9Volume` override them, so that a private reference to a part of a texture is one
  to the texture. Upstream hides the two, which lint rejects.
- Interface pointers become objects through `getSurface()` and `getCommonTexture()` in `<d3d9/texture.hxx>`,
  with a `dynamic_cast`: lint rejects a `static_cast` to a derived class. Upstream casts every texture to the
  2D class. A `dynamic_cast` costs more, which was not measured. A draw that needs the common part of all
  bound textures should keep the pointers next to `m_texture_slot_tracking`.
- **Upstream's commit for this game** (`c43618d1`) is in `unlockImage`: an upload clears the dirty boxes
  unless another level is still locked. `d3d9_device_texture_test` checks both halves.
- `initTexture()` and `createBuffer()` count the resource before the initializer runs. Upstream does it
  after, so an exception left the counter one too low.
- The conversion pipelines (YUV, L6V5U5, ...) are created when a texture first needs one, on the thread
  that records the upload. Upstream creates all eight with the device; this game uses none.
- Sharing is not supported: a new resource gets `INVALID_HANDLE_VALUE`, as upstream without
  `VK_KHR_external_memory_win32`. Opening a handle fails with `E_INVALIDARG`; upstream may create an
  ordinary texture without contents instead.
- `StretchRect` of depth to a surface with more samples keeps depth and sets stencil to 0. Upstream means to
  copy both, but binds the target as a color attachment, which is invalid. The game only goes from 4 samples
  to 1, which resolves both.

`tools/port/d3d9/diff_texture/run.sh [sessions [seed]]` compares with the unmodified upstream files: first
every kind of texture and surface with 77 formats, 5 pools and 64 combinations of usage flags, then random
sequences of all methods. Runs of 2026-12-26 with 10,000 sessions each, seeds 1 to 3: 36,851,308 checks, 0
mismatches. Of 27 errors planted in the port, 25 are found; the other two change nothing that can be seen.
Three of the 25 were only found after the driver was extended for them. The head of `run.sh` says what is
left out because upstream is wrong there.

`real_d3d9_texture_test` reads every level back on the driver: 5,361 checks on three descriptor models, 0
validation messages. It includes 600 streamed textures for each model that are released while the GPU still
copies them. Of 12 planted errors it finds 8. Views are not covered there, because nothing draws yet.

For the interface: upstream creates its adapters before it knows that it is a D3D9Ex one. Their format
tables therefore never have info about the lockable formats D32 and S8, although the code is there.
`D3D9Adapter` takes `isExtended` in the constructor and does not have that problem. Its options have to
outlive it.

### Multisample resolves

Decision of the owner (2026-12-26): resolves look like Microsoft's, not like upstream's. Measured with a test program on the system's
`d3d9.dll` (RTX 4080, driver 621.47): every pair of the 256 stored values, 1 to n - 1 of n samples (8x: 1, 3, 4 and 7), compared with
both averages of what the samples store. "Stored" is the plain average of the stored values, upstream's way for everything.

| `StretchRect` from a multisampled surface | Microsoft averages |
| ----------------------------------------- | ------------------ |
| A8R8G8B8 or X8R8G8B8 to one of these two, same size | **linear light**; alpha as stored. Up to 1.84 of 255 off the exact value, alpha exact |
| R5G6B5, A2R10G10B10, A2B10G10R10, G16R16, A16B16G16R16, R16F, G16R16F, A16B16G16R16F, R32F, G32R32F, A32B32G32R32F | stored |
| conversions, such as A8R8G8B8 to A2R10G10B10 or A16B16G16R16F, and back | stored |
| another size | no average: one sample (`NONE`, `POINT`) or a filter over stored values (`LINEAR`) |
| `Present` | like A8R8G8B8 |

- `D3DRS_SRGBWRITEENABLE` changes what draws store, not how it is averaged, neither for the draws nor at the time of the resolve. The
  filter does not matter for the same size, and neither does a rectangle or its position.
- A8B8G8R8, X8B8G8R8, A1R5G5B5, X1R5G5B5, A4R4G4B4, L8 and A8 have no multisampled targets there. `GetRenderTargetData` rejects them all.
- The game only uses A8R8G8B8 with 4 samples (`docs/SWTOR_API_TRACE.md`).

**Port:** `D3D9CommonTexture::getResolveFormat()` is the sRGB format where there is one. `StretchRect` and `GetFrontBufferData` pass it to
`resolveImage`; images have had both formats in their list already, so nothing is copied or created again. X8R8G8B8 to A8R8G8B8 is a blit,
because alpha becomes 1, and takes sRGB views (`isLinearLightBlit`). The game's resolves stay what they were, one render pass without a draw
and with a resolve attachment: every byte is Microsoft's. Parts of a surface take the shader, as before: exact, so up to 2 of 255 off
Microsoft's. The same goes for `Present`, which is unchanged. Sampling a multisampled target cannot happen in Direct3D 9.

Time on the GPU at 3440x1440, median of 60, middle of three runs (plain Vulkan with the same commands, 6,000 triangles in the source).
The two kinds of attachments differ by less than runs do:

| Samples | attachment, linear views (before) | attachment, sRGB views (now) | shader, sRGB views |
| ------- | --------------------------------- | ---------------------------- | ------------------ |
| 2x | 22.4 us | 22.5 us | 21.5 us |
| 4x | 23.1 us | 23.5 us | 29.2 us |
| 8x | 66.5 us | 66.7 us | 94.2 us |

- **Bug of NVIDIA's driver 621.47:** after one resolve attachment with `RESOLVE_ENABLE_TRANSFER_FUNCTION`, every later resolve attachment for a
  linear view of an image that also has sRGB views gives wrong colors, on the whole device. The driver averages linear light without the flag, as
  it reports in `resolveSrgbFormatAppliesTransferFunction`, so the flag is left out there.
- Older NVIDIA drivers were not tested and take the shader, as upstream does on all of them (`renderPassResolveFormatBug`).
- If an image cannot get a usage it needs, `resolveImageHw` is left, which averages in the format of the image.

**Microsoft's picture still differs where something was blended over an edge**, which has nothing to do with resolves: NVIDIA's Direct3D 9
driver gives all samples of a pixel the average of the stored values when a blended triangle covers it. Read back one by one, samples of
240, 240, 0, 0 are 123, 123, 123, 123 after a blend, where Vulkan has 184, 184, 64, 64. It does so with 4x from 384x384 on (not at 256x256), with 8x already
at 256x256, and not with 2x. So edges behind glass or particles look a little darker with Microsoft's DLL. Not imitated: it throws the samples away.

**Depth and stencil** (measured 2026-12-26, late evening; same driver; D24S8, D24X8 and D16, 64x64 to 3440x1440, every filter): Microsoft's DLL does not average them. It takes
**one sample of both: 0 of 2, 3 of 4, 6 of 8.** The numbers are those of `D3DRS_MULTISAMPLEMASK` and of Vulkan, and the positions are Vulkan's standard ones: the edge of a triangle in the resolved depth is the
edge at that position, but for 0 to 6 pixels of a whole target. Upstream, and the port until then, averaged depth and took stencil from sample 0. `getStretchResolve` in `device_texture.cxx` has the rule.
`SwvkContext::resolveImage` got the parameter `sample`; any sample but the first needs the shader, so 4x and 8x are a pass of their own with one draw instead of a resolve attachment of the pass before. Its cost was
measured and cut on 2026-12-27, see "CPU targets". `RESZ` still takes sample 0, as AMD documents it. What it fixed is in "Picture differences traced".

Checks: `real_d3d9_resolve_test` (15,324 checks with those of depth, 54 of which fail with the average; three descriptor models, with and without `swvk.tilerMode`) has 5 formats, 2x to 8x, whole, in part and
converted, and edges of triangles, against the average computed in the test. `d3d9_device_resolve_test` has the commands on the fake driver.
`real_d3d9_swapchain_test` compares the edges in the front buffer. Six errors planted in the change are all found.
`diff_texture` logs upstream's commands as the port has to record them, and counts the intended differences: seeds 1 to 4 with 10,000 sessions
each, 49,196,485 checks, 539 resolves and 720 blits as intended, 0 mismatches. `diff_swapchain` has no edges and needs no change (100 sessions,
12,156,611 checks, 0 mismatches).

## Interface, window, DLL

Done on 2026-12-26. `d3d9.dll` is a target of its own (`cmake --build <dir> --target d3d9`), built from
`main.cxx`, `d3d9.def` and `version.rc` on top of the library, in `<dir>/src/d3d9/`. It has the names and ordinals
of upstream's `.def`. It uses the dynamic run-time library, as every target of the project.

- **Instance:** all interfaces of the process share one, `D3D9SharedInstance`. The first `Direct3DCreate9` takes
  about 100 ms, one while no other interface exists 9 ms, and with another one 0.4 ms (optimized build). Tests
  hand in an instance of their own.
- **Without a Vulkan driver** `Direct3DCreate9` returns null and `Direct3DCreate9Ex` `D3DERR_NOTAVAILABLE`. Upstream lets
  the exception out of the DLL. `Singleton` counted a user whose constructor had thrown, so the next call got null
  and crashed; fixed in `<util/singleton.hxx>`.
- **`CheckDeviceFormat` has no cache.** A call takes about 50 ns on the owner's machine, so the 3,920 of the worst frame of
  the trace take 0.2 ms, and all 164,429 of the session 8 ms.
- **Annotation:** `ID3D9Annotator` has the table of methods of `IDXVKUserDefinedAnnotation` without `d3d11_1.h`. A device
  only has one with `SWVK_DEBUG=markers`.
- `QueryInterface` answers the interfaces of the parts that were dropped (interop, D3D8 bridge) with `E_NOINTERFACE`.
- `Direct3DCreate9On12` and `Ex` ignore the overrides, which are for Direct3D 12 devices, and create an ordinary interface.

### Differences from Microsoft's answers

`tests/d3d9/interface_queries.hxx` has every question of the game about the graphics card with both answers. Upstream
gives the same answers as the port to all of them.

- `CheckDeviceFormat`: 21 of 91. These are supported here: `A8B8G8R8`, `X8B8G8R8`, `X4R4G4B4`, `A4L4`, `L6V5U5`,
  `A2W10V10U10`, `Q16W16V16U16`, `UYVY`, `YUY2` as 2D and cube textures, `V8U8` and `X8L8V8U8` as cube textures, and
  `AUTOGENMIPMAP` for `A8`.
- `GetDeviceCaps`: 26 numbers, among them the guard band, `MaxPointSize`, `MaxStreamStride` (508, not 255), `MaxUserClipPlanes` (6, not
  8), `MaxVolumeExtent` (8192, not 2048) and instruction limits. What the game depends on is the same.
- The device's caps report 10 active lights with Microsoft's implementation, 8 here.
- `GetAdapterIdentifier`: driver file name, version, revision and subsystem. `EnumAdapterModes` lists the same 215 modes in
  another order.

- `GetAdapterDisplayMode` and the number of adapters without a working display: see "Displays that sleep, change or do not exist".

### Checks of the interface

`diff_interface/run.sh [worlds [seed]]` creates the unmodified `d3d9_interface.cpp` with its adapters and the port on the
same made-up graphics cards, displays and options, and calls every method with random arguments, `CreateDevice` up to the
backend's device. Runs of 2026-12-26 with 700
worlds each, seeds 1 to 3: 11,738,578 checks, 0 mismatches. Of 16 errors planted with `MUTATE`, 15 were found; the
other one is in the behavior flags of a reference device, which nobody can see until a device can be created.
`BeginScene`, `EndScene` and the rest of `device_misc.cxx` are not part of it, only tested in the repository.

## Objects from interface pointers

`findObject<T>(pointer)` in `<d3d9/object_lookup.hxx>` returns the object behind an interface pointer of the application. It asks for the
private interface ID `T::kObjectId` with `QueryInterface`, which every interface has: one virtual call, no reference. The answer is
`nullptr` for `nullptr` and for an object of somebody else. Buffers, shaders, vertex declarations and surfaces have an ID each.

- The three texture classes share `D3D9TextureObject`, which holds the interface and the common part and counts private references.
  `D3D9TextureBinding` and the surfaces of a texture keep a pointer to it, so only `SetTexture` looks a texture up, once.
- A class with an ID has to answer with exactly a `T*`, before anything else in its `QueryInterface`.
- It replaces `dynamic_cast`. Upstream's `static_cast` is an error of `cppcoreguidelines-pro-type-static-cast-downcast`.
  No `dynamic_cast` is left in `src/d3d9`.

`swvk_bench_d3d9_setters` (`tools/bench/d3d9_setters`, built by hand) measures the calls on the fake driver. Fastest of five runs each,
in turn, RelWithDebInfo, on a busy machine, in ns per call:

| Call | Same object, before | after | Two in turn, before | after |
| --- | --- | --- | --- | --- |
| `SetTexture` | 1.9 | 1.8 | 46.0 | 13.0 |
| `SetIndices` | 7.5 | 2.6 | 18.8 | 18.1 |
| `SetStreamSource` | 8.2 | 3.2 | 19.8 | 17.4 |
| `SetVertexDeclaration` | 6.2 | 2.6 | 10.2 | 9.2 |
| `SetVertexShader` | 6.6 | 2.2 | 18.4 | 16.6 |
| `SetPixelShader` | 6.8 | 2.8 | 18.2 | 16.6 |
| `SetRenderTarget` | 11.3 | 5.9 | 18.6 | 15.3 |

The effect in a replay of the game has not been measured.

## State, state blocks, queries

Done on 2026-12-26: `state`, `stateblock`, `constant_buffer`, `query`, and in `device_state.cxx` every method
of the interface that sets or gets state, `Create...Shader`, `CreateVertexDeclaration`, `CreateQuery` and
the state block methods. `SetIndices(null)` and `SetStreamSource(null)` leave the buffer bound in the context, and
`EndScene` (`device_misc.cxx`) unbinds those.

- **Storage:** `m_state` (`Direct3DState9`). Large parts are items: `*m_state.renderStates` is the array, and
  `[]` and `->` work on it. `textures[i].get()` is the interface; use `getCommonTexture()` on it.
- **State blocks** use the setters of the device. Those of the interface have a counterpart with internal
  indices, `setStateSamplerState`, `setStateTexture`, `setStateTransform`, `setStateTextureStageState`.
- **Constant buffers:** `getConstantBuffer(index).alloc(size)` or `allocTyped<T>(count)` binds the memory and
  returns a span. Write all of it before the next command is recorded. `updateShaderConstants(type)` is
  upstream's `UpdateShaderConstants`; it needs a shader and does nothing if `m_consts[type].dirty` is not set.
- **Queries:** the game only creates `TIMESTAMPFREQ`, a new one in each frame, and calls `GetData` once with
  `FLUSH`. The answer is there at once, nothing is recorded or submitted, and no object of the backend is
  created. `d3d9_query_test` does this 100 times on two vendors.
- **Defaults:** `setDefaultRenderStates`, `setDefaultTextureStages` and `setDefaultSamplerStates` are the values
  of upstream's `ResetState`. The rest of that method is owed: it unbinds targets, textures, buffers and clip
  planes with the setters, sets the push data for alpha reference, texture factor and point sizes, resets
  the stream frequencies, `projected`, `depth` and the three `m_..._enabled`, and calls `Bind...` functions
  of the draw path. The scale factors of the device start as in the constructor, `initState()`.
- **Casts:** lint only allows `dynamic_cast` from an interface to its class. In the median frame of
  the trace, textures, shaders and render targets are set about 2,400 times; the cost has not been measured.

### Dirty flags: what a draw has to do

Ported, see "Draw path". In the order of upstream's `PrepareDraw` (7354). "Port" functions exist. Each one clears its flag, unless
noted. The draw path owns `m_iaState`, `m_viewportInfo`, `m_ffZTest`, `m_hazardLayout`, the UP buffer and the
sampler statistics, which are not in the device yet.

| When | What to do |
| ---- | ---------- |
| no pixel shader and `kFfPixelShader` | `UpdateFixedFunctionPS`. First, because it changes `ffpsTextures` and with it the hazards. |
| `unresolvableHazardRt` or `Ds` not 0 | `EmitFeedbackLoopBarriers`, before every draw. No flag. |
| `m_vb_slot_tracking.needsUpload`, streams of the declaration | port `flushBuffer`, then clear the bits. `lockBuffer` and `SetStreamSource` set them. |
| `needsUpload`, bound textures that a shader uses | port `uploadManagedTextures(mask)`, which clears the bits |
| `needsMipGen`, the same textures | port `generateTextureMips(mask)`, which clears the bits |
| index buffer with `needsUpload()` | port `flushBuffer`. No flag. |
| `kFog` | port `updateFog()`. Can set `kSpecializationEntries` and `kPushDataShared`. |
| `kFramebuffer` | `BindFramebuffer`: targets, `D3DRS_SRGBWRITEENABLE`, and hazards (skip a target that is read and not written; read-only depth) |
| `kViewportScissor` | `BindViewportAndScissor` |
| `samplerStateDirty`, bound and used | `BindSampler` for each, clear the bits. After `EnsureSamplerLimit`. Bits of unused samplers stay set. |
| `textureDirty`, used by a shader | `BindTexture`, or unbind if nothing is bound; clear the bits |
| `kBlendState` | `BindBlendState`, with `m_rt_slot_tracking.hasAlphaSwizzle` |
| `kDepthStencilState` | `BindDepthStencilState`. The reference is not part of it, `SetRenderState` sends it. |
| `kRasterizerState` | `BindRasterizerState` |
| `kDepthBias` | `BindDepthBias`, multiplied with `m_depth_bias_scale` |
| `kMultiSampleState` | `BindMultiSampleState`: the mask only with `m_valid_sample_mask`, and `m_atoc_enabled` |
| `kAlphaTestState` | `BindAlphaTestState`: the function if `m_alpha_test_enabled`, otherwise always, into `m_spec_data` |
| `kClipPlanes` | port `updateClipPlanes()`. Can set `kSpecializationEntries`. |
| every draw | port `updatePointMode(isPointList)`. Clears `kPointScale` only for scaled points, and then sets `kPushDataFfvs`. |
| `useProgrammableVs()` | port `updateShaderConstants(kVertexShader)`, then `setVsBoolConstants(bConsts[0] & boolMask)` in `m_spec_data` |
| otherwise | `UpdateFixedFunctionVS`: `kFfViewport` (only for transformed vertices, or if the depth test was toggled; sets `kFfVertexData`), `kFfVertexData`, and `kFfVertexBlend` (only if vertices are blended, else it stays set) |
| `kInputLayout` | `BindInputLayout`, from the declaration, the shader's inputs and `streamFreq` |
| `useProgrammablePs()` | port `updateShaderConstants(kPixelShader)`, then `setPsBoolConstants` in the same way |
| every draw | `setSamplerProjectionMask`, `setPsSamplers`, `setVsSamplers` from `m_texture_slot_tracking` |
| `kSharedPixelShaderData` | fill a `D3D9SharedPs` in `kPsShared` from the texture stages |
| `kDepthBounds` | `setDepthBounds`: 0 to 1, or `D3DRS_ADAPTIVETESS_Z` and `_W` if `m_nvdb_enabled` |
| `kSpecializationEntries` | `BindSpecConstants`, after everything above that changes `m_spec_data` |
| `kVertexBuffers`, `kIndexBuffer` | port `bindVertexBuffer(slot)` for all, port `bindIndices()`. The setters bind at once; only draws with data of the application (`DrawPrimitiveUP`) set these. |
| `kPushDataShared`, `Vs`, `Ffvs`, `Ffps` | `pushData` with the block of `m_push_data`; last, because the steps above set them |

`kFfVertexShader` and `kFfPixelData` are never set, as upstream. Every setter marks a change even if a later one
takes it back. All commands go through `emitCs()`; a command whose data grows uses `emitCsCmd()`.

These reach the context without a flag, because upstream records them in the setter: shaders (with
`requestCompileShader`), vertex and index buffers, blend factor, stencil reference, `RESZ`.

### Driver hacks

The game uses none, but all are kept: without them the values would be taken for point sizes and tessellation
levels, and a value that is a feature for another vendor is an ordinary one. They depend on the vendor that is
reported to the application.

| State | Value | Vendor | Effect |
| ----- | ----- | ------ | ------ |
| `D3DRS_POINTSIZE` | `A2M1` / `A2M0` | AMD | alpha to coverage on / off |
| | `RESZ` (0x7FA05000) | AMD | resolves the depth buffer to texture 0 |
| | `INST` | AMD | nothing |
| | `CENT` | all but Intel | nothing |
| `D3DRS_ADAPTIVETESS_Y` | `ATOC` / 0 | all but AMD | alpha to coverage on (with alpha test) / off |
| | `COPM`, `SSAA` | Nvidia | a message in the log |
| `D3DRS_ADAPTIVETESS_X`, `_Z`, `_W` | `NVDB`, minimum, maximum | Nvidia | depth bounds test |
| `D3DSAMP_MIPMAPLODBIAS` | `GET4` / `GET1` | all | Fetch4 on / off |

### Differences from upstream

- A texture for the displacement map sampler does not change the type of sampler 0. Upstream shifts by 32.
- These are errors or have no effect, where upstream leaves an array: `GetRenderTarget(4)`, transforms that do
  not exist (`D3DERR_INVALIDCALL`), sampler states above 13 (read as 0), `Get...ShaderConstant` with a range that
  overflows, a light with index 0xFFFFFFFF, more query data than the type has.
- `RESZ` to a texture without an image does nothing. Upstream crashes.
- A state block that is still being recorded is released before the members that it needs.
- A constant buffer without memory for its next round waits for the GPU and uses the old memory. If only the
  copy in the GPU's memory cannot get any, it is updated in order. Not tested: the second case.
- `updatePointMode` works without a vertex declaration.
- `SetSoftwareVertexProcessing(TRUE)` always fails and `Get` returns `FALSE`, as on a device for hardware
  vertex processing. Constants above the limits of hardware are accepted and dropped, as upstream does there.

### Checks

`tools/port/d3d9/diff_state/run.sh [sessions [seed [folder with shaders]]]` calls the interface of both devices
with random values: the unmodified `d3d9_device.cpp`, `d3d9_state`, `d3d9_stateblock`, `d3d9_constant_buffer` and
`d3d9_query` against the port. It compares the results, outputs and backend commands of every call, and after
most steps, of one to a few calls each, the complete state with dirty flags, tracking masks, push data, specialization constants, reference counts, the
bindings of the context and the contents of the constant buffers. The stand-ins are the textures' common
part, the shader module set, and the backend. Runs of 2026-12-26 with
4,000 sessions each, seeds 1 to 5, the last one with the 1,927 shaders of the game: 36,793,621 calls on each side,
386,317,079 checks, 0 mismatches. A check is one line of the log or one part of the state.

`mutate.py` in the same folder plants 139 errors, one at a time, in every family of setters, each type of state
block, the constant buffer and the queries. 137 are found (one of them needs 6,000 sessions). The other two
change nothing: `NVDB` is always up to date when the other two states change, and the parser rejects shader
model 3.1 already.

In the repository: `d3d9_state_test`, `d3d9_stateblock_test`, `d3d9_device_state_test`,
`d3d9_constant_buffer_test`, `d3d9_query_test`; `<d3d9/device_access.hxx>` opens the private members for them.
`real_d3d9_state_test` draws 9,216 pixels with constants of their own through both kinds of vertex constants, so
that the buffers start again twice, and compares the exact number of samples of occlusion queries, with and
without `FLUSH`, with 1 and 4 samples, over several submissions.

## Draw path

Done on 2026-12-26: `DrawPrimitive`, `DrawIndexedPrimitive`, their `UP` forms, `Clear`, and everything that a draw does for the
dirty flags above.

| File | What |
| ---- | ---- |
| `device_draw.cxx` | Clears, draws, the buffer for data of the application, `prepareDraw` with its steps |
| `device_bind.cxx` | One function for each part of the state (`bindFramebuffer`, `bindBlendState`, ...), samplers, textures, the input layout, feedback loops |
| `device_fixed_function.cxx` | `updateFixedFunctionVs`, `updateFixedFunctionPs` and their constant buffer |

- **Order:** `prepareDraw` keeps upstream's order. The flag table above says why it matters: fixed-function textures come before
  the hazards, and specialization constants and push data come last.
- **Bound textures:** `m_bound_textures` has the common part of the texture of each slot. `updateTextureBitmasks()` sets it, which
  runs for every change of a texture. Draws use it and never call `getCommonTexture()`, except for uploads and mip maps.
- **Threads:** in `m_ia_state`, the type of the primitives belongs to the application's thread, the other two members to the
  CS thread.
- **For the swap chain:** all `bind...` functions can be called at any time, also without a flag. `Clear` binds the targets itself. Nothing
  here has to be reset with the device: the buffer for data of the application and the sampler statistics stay valid.

### Differences of the draws from upstream

Fixed, each with a test on the driver unless noted:

- A scissor rectangle to the right of or below the viewport gave a negative size, which became a huge unsigned one. It is empty now.
- `Clear` left the viewport if the scissor rectangle began inside of it and ended outside, cleared next to it if the two did not
  touch, and could go past the edge of a target that is smaller than the viewport.
- The size of a render target or depth buffer that is a lower level of a texture was taken from the first level, so a
  depth buffer of the same size as the level was not bound.
- The last texture stage always writes to the current color, but if it was set to the temporary register, its textures were not
  bound.
- Copies of dynamic buffers in system memory: a draw from a later vertex on that ends behind the buffer read out of bounds; data
  for instances started at the first vertex instead of the first instance; indices behind vertices of an odd size were not aligned
  (only the instances have a test that would notice).
- Without memory for another round of the buffer for data of the application, a draw waits for the GPU. Upstream dereferences null.
  Tested on the fake driver.

Removed, because the game's device is for hardware vertex processing only (`docs/SWTOR_API_TRACE.md`): the 256 blend matrices and the
copies of every buffer for software vertex processing. `ProcessVertices` checks its arguments and then does nothing, which is what
upstream does on a graphics card that cannot do it.

### Anisotropic filtering

`d3d9.samplerAnisotropy` is the least anisotropy of a sampler, 0 by default since 2026-12-28 (16 in version 1.0.0). `makeSamplerKey` takes the larger one of the
option and of what the game asks for. **0 and -1 leave it to the game.** Upstream's default is -1, its value replaces that of the
game, and 0 turns the filtering off there. The option does nothing for:

- textures with one level, the mip filter `NONE` and the min filter `POINT`;
- **a negative bias of the level of detail.** Only the interface has one, -0.75 on sampler 0. Nearly all of its textures have one
  level, and they face the screen, so there is nothing to gain;
- **draws with an `R32F` target.** The game has one, which it binds with the shadow map. It does not ask for anisotropy of the cut-outs
  there even with its own option on, so our shadows are the same with and without that option. The depth prepass is not left
  out: it has to cut out the same pixels as the pass after it.

What the game asks for itself is always used. A change between an `R32F` and another target marks all samplers. Tests:
`d3d9_device_draw_test` (16 combinations, and the change of the target), `real_d3d9_anisotropy_test` (a floor of squares at a flat
angle, validated: the contrast of rows 16 to 31 of 64 is 0.184 at 1x and 0.340 at 16x, 0.262 without the bias below, and the picture is the same as if the application had
asked for 16). `diff_draw` changes upstream's samplers to the expected ones and counts them.

**As Microsoft's Direct3D 9, and not as upstream** (2026-12-26, RTX 4080, driver 621.47). `makeSamplerKey`, two rules:

1. **A bias of -0.25 from an anisotropy of 8 on.** NVIDIA's Vulkan driver takes coarser mips than its Direct3D 9 driver as soon as a sampler is anisotropic.
   Largest difference of the level, as a 2D float texture with one value for each mip shows it, over 1,024 derivatives, two directions and a bias of the application of 0, -0.75 and 0.5:

   | `MAXANISOTROPY` | linear, 1 | 2 | 3 | 4 | 6 | 8 | 10, 12, 16 |
   | --- | --- | --- | --- | --- | --- | --- | --- |
   | No bias | 0.004 | 0.254 | 0.320 | 0.379 | 0.379 | 0.508 | 0.500 |
   | -0.25 | 0.254 | 0.137 | 0.199 | 0.070 | 0.070 | **0.008** | **0.008** |
   | Best bias, and what it leaves | 0: 0.004 | -0.156: 0.020 | -0.172: 0.082 | -0.219: 0.016 | -0.219: 0.016 | -0.25: 0.008 | -0.25: 0.008 |

   Below 8 there is a difference as well, but another bias would be needed. That is left alone: the game asks for 16, and our default is 16.
   `d3d9.anisotropyLodBias` has another value, or 0 for none. The default is -0.25 for the proprietary driver of NVIDIA, any version (only 621.47 was measured), and 0 for all others.
   It is added after `d3d9.clampNegativeLodBias`. It depends on the effective anisotropy, so it follows the exceptions above: nothing changes for the
   interface's bias of -0.75 without `ANISOTROPIC`, nor for the cut-outs in the shadow map. Depth prepass and main pass have the same sampler, so they cut out the same pixels.
2. **Textures with one level, or without a mip filter, if the application asks for `ANISOTROPIC`,** but not cube maps, which Microsoft's leaves alone. Every byte is Microsoft's
   in 224 and 112 combinations of minification, stretching and bias of 2D textures. **The option does not force it:** the driver's profile for `swtor.exe`, which forces 16x in Microsoft's
   Direct3D 9, leaves a linear filter on a texture with one level alone (28 of 28 pictures equal). With mips and the mip filter `NONE` the profile does change something, which was not looked into.

**Cube and volume textures** are treated like 2D ones, as upstream does, but the option does not count for volume textures, which the profile leaves alone too. That is what the game needs:

- Microsoft's driver never filters them along a direction without the profile, but decides more than one sampler at a time: as soon as another sampler of the draw has an anisotropic 2D texture,
  which is always so with the game's option on, it blends their mips as in rule 1. A sampler of Vulkan cannot express that alone. With anisotropy and the bias, volume textures are within 0.008 of a level then.
- For cube maps the same holds with an explicit level (`texldl`: 0.008, and 0.25 without anisotropy). 583 of the 597 cube lookups in the game's shaders are like that. The other 14 (`texld`)
  are sharper than Microsoft's where the cube map is stretched (0.5 of a level at 1.4 times, 2 at 4 times).
- Leaving the application's request out for both was tried, because a lone cube map in a test program suggests it. In frame 6500 of the second capture, without multisampling, 1.1 % of the
  pixels differ from Microsoft's then, 2.7 % with it but without the bias, and 0.024 % as it is now.

A sampler is made again when a volume texture replaces another one or the other way around, because the option does not count for it.

Checks: `d3d9_device_draw_test` has the sampler for 34 combinations, both passes, and the change of the type. `real_d3d9_anisotropy_test` compares seven levels with the
formula of Microsoft's blending (only on NVIDIA's driver), the option, and a texture with one level. `diff_draw` counts the samplers that differ on purpose; its seeds 1 to 4 with 2,500 sessions each:
230,450,927 checks, 0 mismatches. `diff_state`, seeds 1 and 2 with 2,000 sessions: 77,134,191 checks, 0 mismatches. `mutate.py` plants 21 errors in the samplers, and all are found.

### Checks of the draws

- `tools/port/d3d9/diff_draw/run.sh [sessions [seed [folder with shaders]]]` builds the programs of `diff_state` with `DIFF_DRAW` and draws
  between the random state changes. At every draw it compares all that the backend would use: targets, buffers and constant
  buffers with their contents, views, samplers, shaders, push data and specialization constants, besides each command. Runs with 2,500
  sessions each, seeds 1 to 5, the last one with the shaders of the game: 3.7 million draws and clears on each side,
  288,149,352 checks, 0 mismatches. The cases where upstream is wrong are left out and counted; the head of `run.sh` lists them.
- `diff_draw/mutate.py` plants 148 errors. 143 are found. Four change nothing that can be seen, and the last one is in a
  case that is left out (`stages: result of the last`), which the test on the driver finds.
- `d3d9_device_draw_test` (fake driver) has one case for each flag that a setter can set, the sampler limit, missing memory, and
  feedback loops.
- `real_d3d9_draw_test` compares every pixel of 19 scenes, among them what is special about the passes of the game:
  transformed vertices with a vertex shader set, emissive vertex colors, `D24S8` with comparison, a texture that is the
  target, 4x targets, samplers without a texture, and 4,096 draws with a `DISCARD` lock each. Of 31 errors planted for these two tests, all are found
  by at least one, 5 of them only after the fake one was extended.
- `real_d3d9_draw_game_test` draws with 184 pairs of the game's shaders, with and without textures. The pixels are not known, but are
  the same on all three descriptor models. 151 of 368 draws show something with the constants of the test.

**Not validated: textured draws with descriptor sets.** Every 2D sampler of a Direct3D 9 shader can compare depth, and the fixed-function
shader has a 2D, a cube and a volume texture in each slot; specialization constants choose. With the legacy model the validation
layer checks the bound view against all of them and reports `VUID-vkCmdDraw-None-06479` and `-viewType-07752` for the ones that are never
used. No message is filtered. Those scenes run a second time on a legacy device without the layer
(`DeviceOptions::validate`), so there only the pixels count; on the other two models they are validated.

The layer also warns (`Undefined-Value-ShaderOutputNotConsumed-DynamicRendering`) about shaders that write to a target that is not
there. The game does that with 355 shaders. Vulkan allows it; the test binds a second target.

Not measured: the time a draw takes.

## Swap chain and reset

Done on 2026-12-26: `swapchain.cxx` (the class `D3D9SwapChainEx`) and `device_swapchain.cxx` (`initialReset`, `Reset`, `ResetEx`,
`Present`, `PresentEx`, the rest of `ResetState`, additional swap chains, `SetCursorProperties`, frame latency, and the calls that
only go on to a swap chain). `CreateDevice` with the parameters of the game works through the built `d3d9.dll`.

- **The game's path:** windowed, `DISCARD`, one back buffer with 4 samples. There is no front buffer then and nothing rotates:
  `Present` resolves the back buffer into the image of the Vulkan swap chain, and the application finds its contents unchanged.
  `GetFrontBufferData` reads the back buffer, unless `d3d9.extraFrontbuffer` is set, which copies it with every frame.
- **`Present`:** a flush, `acquireNextImage`, one command that draws (`beginExternalRendering`, `SwvkSwapchainBlitter::present`), ends the
  frame, submits and presents, the wait for the frame latency, then the rotation. It needs nothing from the draws and sets
  `kFramebuffer`. The latency is the lowest of `SetMaximumFrameLatency` (3), `d3d9.maxFrameLatency` and back buffers + 1, so 2 for the game.
- **Reset:** `releaseForReset()` unbinds everything first, whatever happens then. An error leaves a device without back buffers whose
  `TestCooperativeLevel` is `D3DERR_DEVICENOTRESET`; the next `Reset` can work. Resources in `D3DPOOL_DEFAULT`, state blocks and
  additional swap chains that are left make it fail (`d3d9.countLosableResources`). A D3D9Ex device only loses its targets.
- `resetState()` sets dirty flags where upstream binds at once. The next draw does the rest.
- **Full screen:** `m_fullscreen_window` is the window that covers the monitor, `m_window` the one that the last frame went to.
- **Order of members:** the swap chains come after everything they use when they are destroyed, and before the state. Their
  destructor waits for the GPU, because the blitter and the HUD must not go away while it uses them.
- **HUD:** the item `api` is there. `swvp` belongs to software vertex processing and `memory` of `d3d9_hud` to 32-bit builds. `hud.cxx` and
  `hud.hxx` stay empty placeholders.

### Differences of the swap chain from upstream

Fixed. The first three are about switching between full screen and windowed, which the game can do:

- **Nvidia's driver replaces the window procedure** of a window that it presents to and calls ours, which it finds there. Upstream then
  forgets the procedure of the application when full screen mode is left: the window gets no messages any more. The second time in full screen
  mode, upstream installs its procedure on top, and the two call each other until the stack overflows. Now ours passes messages on, and is
  used again instead of installed twice. The library then stays in memory until the process ends. In `window.cxx`.
- `Reset` forgets that streams were instanced, although their frequency is 1 again. `SetStreamSourceFreq(1, 1)` then changes nothing, so
  the stream stays instanced. The game's interface uses instancing. The same for `D3DRS_SPECULARENABLE` and Fetch4.
- Going from full screen to another window left full screen mode twice, the second time with the state of the first window. After a
  display mode that failed, the next window was never brought to full screen. `Present` for another window made upstream restore the wrong one.
- `Reset` without parameters crashed. Errors of the backend in `Reset` and `ResetEx` left the DLL as an exception.
- A multisampled back buffer could be locked, which copies a multisampled image to a buffer, and Vulkan does not allow that. It cannot be
  locked now. The fallback to GDI, for parts of a window and after errors, resolves it first.
- `GetFrontBufferData` read past the end of the vector without back buffers, copied the size of the first level for lower ones, blitted out
  of the bounds of a smaller target or for a window at negative coordinates, and left everything around the window undefined (now black).
- `GetRasterStatus` divided by zero if a line takes less than a microsecond (4K from 459 Hz on), or without a refresh rate.
- `SetMaximumFrameLatency` crashed after `CreateAdditionalSwapChain` for the window of the device.
- After a `Reset` that failed, the memory of the attempt is released at once, not with the next submission.
- `SetCursorProperties` with a lower level of a texture took the first one.
- A sample count that does not exist is an error. Upstream asks the driver for such an image.

Removed: `ID3D9VkExtSwapchain` with HDR metadata, color spaces and unlocked formats (part of `d3d9_interfaces`; the color space is always sRGB),
`CreateAdditionalSwapChainEx`, which no SDK declares, and `m_targetFrameRate`, which nothing reads. `DXVK_FORCE_WINDOWED` is `SWVK_FORCE_WINDOWED`.

Kept although it looks wrong: a gamma ramp is only rejected if all three colors are invalid. `GetLastPresentCount`, `GetPresentStats`,
`WaitForVBlank` and `CheckDeviceState` are stubs, as upstream.

### Checks of the swap chain

- `tools/port/d3d9/diff_swapchain/run.sh [sessions [seed [steps]]]` builds **all** of upstream's `d3d9` and `dxvk` without a change, and the whole port,
  into one program with two devices on the machine's graphics card, and sends random calls through the interfaces to both. The window system is a stand-in
  on both sides, so windows stay hidden and no display mode, mouse or gamma ramp is changed. Runs of 2026-12-26 with
  300 sessions of 200 steps each, seeds 1 to 5: 48,600 resets (2,505 to full screen), 57,932 frames, 29,715 surfaces read back,
  183,213,666 checks, 0 mismatches.
  The head of `run.sh` lists what is left out. The same program can compare anything else that the interface shows.
- `mutate.py` in the same folder plants 56 errors. 52 are found. Of the others, `d3d9_swapchain_test` and `d3d9_device_swapchain_test`
  find two (the extra front buffer in the rotation, the surface of an additional swap chain's window), and nothing notices that
  the device still thinks that a window is in full screen mode, or `clearCursor`, which have no visible effect.
  Of 30 errors planted in what differs from upstream, the repository's tests find 28. The other two: `updateAnyColorWrites` in
  `resetState()` has no effect without targets, and the wait for the GPU in the destructor, which `destroyResources()` does as well with this driver.
- `d3d9_swapchain_test` and `d3d9_device_swapchain_test` (fake driver). `tests/d3d9/swapchain_setup.hxx` defines every function of `<wsi/window.hxx>` and
  `<wsi/monitor.hxx>`, so the real ones are not even linked, and full screen mode can be tested.
- `real_d3d9_swapchain_test`: on all descriptor models, with and without the HUD, 300 frames of the game's size and 60 after each of four
  resets, half of them drawn with a depth test and half filled, compared pixel by pixel; every swap effect; repeated devices.
  `real_d3d9_dll_test` does the first part through the DLL.

**Not verified** (a visible window is, see "Visible window demo"): real display modes and exclusive full screen, losing the focus for real, real gamma
ramps on the screen, vertical synchronization on the screen (300 frames in a hidden window took 1.7 s with an awake monitor; an earlier note said that `Present` never returns there), frame
pacing, two monitors, and devices created in full screen mode by `CreateDevice` (it activates the window).

### Displays that sleep, change or do not exist

Seen on 2026-12-26 with the owner disconnected, probably with the monitor (3440x1440, 180 Hz) asleep: `real_d3d9_dll_test` failed. The port made the
same calls with the same results as usual. Only `vkGetSwapchainTimingPropertiesEXT` reported 0 for both the refresh duration and the interval, and the
presenter logged a warning for each swap chain, which the test counts as a failure.

| | Asleep (logs of 18:51 to 18:57) | Awake (19:00 to 19:02), ours | Awake, Microsoft's |
| --- | --- | --- | --- |
| Windows: current mode | not recorded | 3440x1440, 180 Hz, one active path, 619 modes, none with 0 or 1 Hz | |
| `GetAdapterDisplayMode` | `D3D_OK` | 3440x1440, 180 Hz | the same |
| Modes of `X8R8G8B8` | as many as awake (from the number of checks) | 215 | 215 |
| `EnumAdapterModes` after the end | not recorded | `D3DERR_INVALIDCALL` | the same |
| `CheckDeviceType`, `CreateDevice`, `Reset`, `Present` | `D3D_OK`, without vertical synchronization | `D3D_OK` | `D3D_OK` |
| 300 frames in a hidden window, interval one | not recorded | 1.7 s | 6.4 s |
| Refresh rate of the Vulkan driver | unknown | 180.0 Hz | |

**Microsoft's answers while the monitor sleeps were not measured:** it was awake again before a program for that existed. What follows is from the documentation:
`dmDisplayFrequency` 0 and 1 stand for the default of the display, and `D3DDISPLAYMODE::RefreshRate` 0 for the default of the adapter.

**Rules of the port.** Those marked with * differ from upstream:

- - A refresh rate of 0 or 1 from Windows is unknown, and always 0 for the application. No rate is made up. Only `GetRasterStatus` needs a number and takes 60 Hz.
- - If Windows does not know the current mode, `GetAdapterDisplayMode` and `GetDisplayMode` answer with the mode of the desktop, or else with the size of the
  monitor and a rate of 0 (`queryDisplayMode()`). They only fail without any monitor.
- - Without any display there still is one adapter, on the primary monitor of the moment. `Direct3DCreate9` works, the list of modes is empty, and it is read again
  as long as it is empty.
- Windowed `CreateDevice`, `Reset` and `Present` ask for no mode. Full screen with a mode that is not available gives `D3DERR_INVALIDCALL`; the device can be reset afterwards.
- - An unknown rate limits nothing: 1 Hz in full screen mode would have set a limit of one frame per second. `Reset` asks for the rate and the monitor again.
- - If the driver does not know the rate, it gets no target times for frames; our own limiter goes on. The log says so as information, not as a warning.
- - **Nothing waits forever for the display.** With vertical synchronization the presenter waited without a limit for a frame to be shown, for an image, and for the
  fence of a present, so a display that shows nothing would stop the game in `Present`. Now it gives up after 1 s, and after 50 ms until the display is back. If there is no
  image, the frame is left out. Only the destruction of a swap chain still waits for its fences without a limit, because Vulkan requires it.
- Not handled: nothing listens to `WM_DISPLAYCHANGE`. A lost surface or a swap chain that is out of date is created again with the next frame.

`d3d9_display_state_test` has six states on the stand-in window system (0 Hz, 1 Hz, no modes, no current mode, only a size, no monitor): the game's questions, a windowed device, resets, frames,
a full screen mode that fails, then waking up with a lost surface and new monitor handles. `core_presenter_test` has the unknown rate and the display that shows nothing.
`real_d3d9_dll_test` prints which state it ran in and passes in both by design; it has only run with the monitor awake since the change.

**Measurements.** A script that measures time should check at its start, and refuse to run or mark the run otherwise:

1. `QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS)` gives at least one path whose target is available, with a refresh rate that is not 0.
2. `EnumDisplaySettings(ENUM_CURRENT_SETTINGS)` gives the expected size and a rate above 1 (`replay_trace.py` already reads it).
3. After the first frames, the log has `Presenter: Reported refresh rate:` with a number and not `Unknown`. **This one decides:** the driver's value is the only one that is known to change.

Check 1 and 3 again at the end. The effect of a sleeping monitor on the clocks of the GPU or on `Present` was not measured.

## Visible window demo

`tools/demo/d3d9_window` is a program to run by hand, built with the rest as `swvk_d3d9_demo`. It is no test. It loads the `d3d9.dll`
next to it or else the one of its build folder by the full path, prints which one was loaded, and creates the device of the game in a
window of 1280x720. `Esc` ends it.

```sh
cmake --build <dir> --target swvk_d3d9_demo
<dir>/tools/demo/d3d9_window/swvk_d3d9_demo.exe                  # animated, with keys
<dir>/tools/demo/d3d9_window/swvk_d3d9_demo.exe --system-d3d9    # the same with Microsoft's DLL
<dir>/tools/demo/d3d9_window/swvk_d3d9_demo.exe --frames 600 --screenshot a.bmp --window-shot b.bmp
<dir>/tools/demo/d3d9_window/swvk_d3d9_demo.exe --frames 1200 --reset-every 40
```

- Keys: `V` vertical synchronization, `M` samples, `B` borderless window, `F11` or `Alt+Enter` exclusive full screen, `H` the HUD. The HUD
  only reads `SWVK_HUD` when it is created, so `H` sets the variable and creates the device again.
- With `--frames` the animation depends on the frame number, so pictures of two runs can be compared. `--screenshot` resolves the back
  buffer with `StretchRect`; `--window-shot` takes what the desktop has for the window. The exit code is 1 if any call failed.
- Validation: set `SWVK_DEBUG=validation` and `SWVK_LOG_PATH=<folder>`, and look for `error:` in `swvk_d3d9_demo_d3d9.log`. The threading
  messages about `VkSwapchainKHR` are the known mistake of the layer, see `tests/support/hidden_window.hxx`.

Compared with Microsoft's DLL on 2026-12-26 (RTX 4080, driver 621.47). Everything is drawn in the same place, and what the window shows is
the same, or 1 of 255 off along multisampled edges. `--screenshot`, which is `StretchRect`, has the same edges as Microsoft's since resolves
average linear light (before: a red of 88 and not 139). Two things differ:

- **Edges with something transparent in front of them**, by up to 19 of 255, see "Multisample resolves".
- **Anisotropic filtering:** textures with one level never get it, so they flicker at flat angles. With mips the result is slightly
  different. Both causes are known, see "Second capture" under "Trace replay". Trilinear filtering is identical.

## Trace replay

Done on 2026-12-26: the captured session of the game (`docs/SWTOR_API_TRACE.md`, 4,934 frames, 3440x1440, 4x) replays completely
through the built `d3d9.dll`. No call fails, the log has no error or warning, and the replay found nothing to fix in the port.

```sh
# Git Bash, repository root. SWVK_APITRACE_BIN is apitrace's bin folder.
python -I tools/swtor/replay_trace.py --dll build/src/d3d9/d3d9.dll --work build/trace_replay
python -I tools/swtor/replay_trace.py ... --reference-dll <d3d9.dll of DXVK>   # has to be equal, bit for bit
python -I tools/swtor/replay_trace.py ... --validate [--sync]                  # with the validation layer
python -I tools/swtor/replay_trace.py ... --time 3
ctest --test-dir build -L trace                                                # the first form
```

The script puts a copy of `d3dretrace.exe` next to the DLL, checks from the log that ours was loaded, replays, and compares 31
frames. About 2 minutes, half of it without pictures of the reference to make. Exit code 77 without the trace or `d3dretrace`. The
test also has the label `corpus`, so `ctest -LE corpus` leaves it out. The pictures can show names: `--work` has to be a folder that git
ignores. The security rules of `docs/SWTOR_API_TRACE.md` apply; the script hides the command line in the trace from the copy of
`d3dretrace`, and keeps only known lines of its output.

### Pictures

Against Microsoft's, with the profile of the driver out of the way (see below):

| Frame | Differ | By more than 8 | Solid | Largest |
| --- | --- | --- | --- | --- |
| 2, 100, 300, 500 | 0 | 0 | 0 | 0 |
| 515, 540, 560 | 0.08 to 0.11 % | 0 | 0 | 7 |
| 580, depth of field | 2.6 % | 0.069 % | 85 | 73 |
| 650, 720, 760, loading | 0.002 % | 0 | 0 | 1 |
| 1760, 1790, loading | 0 | 0 | 0 | 0 |
| 800 to 4932, world (18 frames) | 0.3 to 1.7 % | 0.001 to 0.040 % | 0 to 33 | 37 to 183 |

- "Solid" counts pixels above the threshold whose eight neighbors are above it too: it ignores edges and finds missing objects. The limits
  are 0.06 % and 50 solid pixels, more for frame 580; the two effects of the driver profile below give 8,000 to 29,000.
- Traced since, see "Picture differences traced": frame 580 is now at 0.003 % and 0 solid pixels, and what is left is on edges behind blended triangles.
- **Against upstream** (all of unmodified DXVK at `104cf5c7`, built with Clang as a DLL): before resolves averaged linear light, 31 of 31 frames had the
  same pixels as upstream, on each of the three descriptor models. Since then edges differ from upstream (up to 5.2 % of the pixels), and 10 times
  fewer pixels differ from Microsoft's by more than 8. To check a change that should not be visible, use the DLL from before it as `--reference-dll`.

**The driver's profile for `swtor.exe`:** `d3dretrace` takes the name of the game, and Nvidia's driver then changes how Microsoft's Direct3D 9
behaves. Found with a small program that was run under both names:

- It turns on anisotropic filtering, although the game never asks for it. Our picture is less sharp than that. With `d3d9.samplerAnisotropy = 16`
  only the edges differ from Microsoft's picture with the profile.
- `StretchRect` from the 4x depth buffer gives depth 0 if the target has never been cleared, which the game never does. Everything that is drawn
  into the 1x texture afterwards (transparent objects, screens, light trails) then fails the depth test and is missing. Without the profile,
  Microsoft's picture has these effects, as ours has.

Neither profile effect exists with our DLL, under either name. The script removes the name from its copy of `d3dretrace`; `--profile` keeps it.

### Second capture

`apitrace/swtor.1.trace` (12,796 frames, 14 resets, see `docs/SWTOR_API_TRACE.md`) replays completely through the built `d3d9.dll`, on 2026-12-26 and on
NVIDIA's driver 621.47. No call fails, every `Reset` returns `D3D_OK`, and the log has no error or warning. Nothing in the port had to be fixed for it.

```sh
python -I tools/swtor/replay_trace.py --dll <d3d9.dll> --work <folder> --trace apitrace/swtor.1.trace                    # 72 frames
python -I tools/swtor/replay_trace.py --dll <d3d9.dll> --work <folder> --trace apitrace/swtor.1.trace --validate --sync  # 15 minutes
```

- **No full screen:** `d3dretrace` 14.0 sets `Windowed` and a refresh rate of 0 in `CreateDevice` and every `Reset`, unless it gets `--fullscreen`. The script never passes
  that, sets `SWVK_FORCE_WINDOWED=1` too, and ends the replay if the display mode changes, which it asks for 50 times a second. It never did, with either
  DLL. So exclusive full screen itself is still not tested.
- The script knows the frames of this trace and of the two anti-aliasing captures: 1, 12 and 150 after each reset, and 30 others. It sets
  `d3d9.samplerAnisotropy = 0`, because our default at that time, 16, filtered more than the game asks for, and Microsoft's picture does not have that.
- **Validation:** the whole trace, all resets included, with synchronization validation, a Debug build and descriptor heaps: 223,364 times the known warning
  `Undefined-Value-ShaderOutputNotConsumed-DynamicRendering`, 113 MB, nothing else. As before, the layer crashes when the process ends.

**Pictures** against Microsoft's, by group; the last column is the port since then. It has frames 150 after each reset, where the others,
from before, have 90 after it, mostly still the loading screen:

| Frames | Before: differ | By more than 8 | Solid | Largest | Now: differ, by more than 8, solid, largest |
| --- | --- | --- | --- | --- | --- |
| Start, and 1 and 12 after each reset (33) | 0 to 0.002 % | 0 % | 0 | 0 to 4 | 0 to 0.002 %, 0 %, 0, 0 to 4 |
| Depth of field, 560 (1) | 3.22 % | 0.092 % | 257 | 64 | 3.21 %, 0.092 %, 257, 64 |
| World and loading before anisotropy, up to 4742 (13) | 0.001 to 2.03 % | 0 to 0.014 % | 0 | 1 to 131 | 0.001 to 2.03 %, 0 to 0.014 %, 0, 2 to 131 |
| Anisotropy, 4x and bloom, 4898 to 5200 (3) | 5.01 to 23.7 % | 0.455 to 0.737 % | 2241 to 2342 | 60 to 91 | 1.14 to 1.51 %, 0.007 to 0.013 %, 0, 78 to 91 |
| No samples, 5638 to 6750 (7) | 0 to 23.4 % | 0 to 0.752 % | 0 to 2304 | 0 to 118 | 0.015 to 0.026 %, 0 %, 0, 2 to 3 |
| 4x, FXAA and bloom, 7026 to 8300 (5) | 0.003 to 20.9 % | 0 to 0.799 % | 0 to 2724 | 3 to 95 | 0.97 to 1.14 %, 0.008 to 0.01 %, 1, 41 to 90 |
| 4x and FXAA, with combat, 8690 to 11100 (8) | 0.008 to 34.6 % | 0 to 0.836 % | 0 to 2431 | 5 to 210 | 1.05 to 2.01 %, 0.002 to 0.033 %, 0 to 4, 23 to 111 |
| End, 12200 and 12790 (2) | 21.8 to 21.9 % | 0.467 to 0.485 % | 2479 to 2502 | 83 to 101 | 3.4 to 3.41 %, 0.157 to 0.161 %, 1402 to 1459, 83 to 101 |

- **Anisotropic filtering is the only new difference**, from the frame on where the game turns it on. Two causes, measured with small programs on both
  DLLs, 6 sampler settings, 108 combinations of minification and stretching for each of 2x, 4x, 8x and 16x:
  1. **NVIDIA's Vulkan driver takes coarser mips than its Direct3D 9 driver.** As soon as a sampler is anisotropic, both blend two mips over a part of the
     range only, but not the same part. Ours is up to 0.25 (2x), 0.375 (4x) and 0.5 (8x, 16x) of a level more blurred, also where nothing is stretched. A bias of
     -0.25 makes 8x and 16x equal: the level is the same in all 216 combinations, and a picture with noise differs in 0.08 % of the pixels. For 2x and 4x, -0.1875 is within 0.04.
  2. **Textures with one level**, or with `MIPFILTER` `NONE`: Microsoft filters them anisotropically if the game asks, ours never does, as upstream
     (`makeSamplerKey`). It shows in the interface, whose pictures are drawn with other proportions. With `setAniso` in these two cases, all 224 combinations tested are equal.

  Both are in the port since the evening of 2026-12-26, see "Anisotropic filtering".
  Frames without multisampling are now within 3 of 255 of Microsoft's, and nearly all others as close as those of the first capture.
  The script's limits are 0.06 % and 50 solid pixels now (before: 0.15 % and 250), for every frame. The exception for depth of field is gone.
- **Scenes with depth of field: fixed on 2026-12-26 by the depth resolve** ("Picture differences traced"): at most 0.007 % and no solid pixel. "Ruled out: the depth resolve" below was wrong. The rest describes smaller differences that are
  still there. The scenes are 560, 12200 and 12790 here, 600 of "High" and 5000 and 5800 of "Very High".
  - The depth prepass writes depth packed into three bytes to the 4x back buffer, and the resolve averages the bytes. 1.4 % of the resolved pixels differ from Microsoft's in frame 600,
    nearly all in the lowest byte. For 1,572 pixels the depth itself is off by about 1 of 255, none by more than 1.3.
  - Soft particles (`Particle`, `ParticleHue`) fade with the difference of that depth and their own, multiplied by a constant. That makes a step of 1 visible.
    Glow, blur and color table then spread it.
  - It needs no game data: a mesh of 15,842 triangles with a gradient, no texture and no blending, differs in the same way. Without multisampling, every byte is equal.
  - The difference is in **pixels that several neighboring triangles share.** With every second triangle left out, or with triangles that do not touch, every byte is equal.
  - Lead: with a sample mask of one sample, Microsoft's evaluates texture coordinates 0.19 to 0.24 pixels off the center, toward that sample. Ours stays at the center. At a plain
    edge of a triangle both use the center. What decides that in NVIDIA's Direct3D 9 driver is unknown.
  - Ruled out: the resolve (equal for 11 ways to give up to four different values to the samples), the depth resolve, the vertex shader's arithmetic (the same with positions from the
    processor), `texkill` and alpha to coverage, blending, and the filters.
- **Bloom** (frames 4252 to 8539) has two targets, and its frames are as close as those before. `real_d3d9_session_test` reads the second target itself.
- **2D textures on 3D and cube samplers** (water from frame 1020 on, garments from 1782 on): both DLLs read 0 with an alpha of 0, see
  "Textures of another type" in `docs/SWTOR_API_TRACE.md`. Leaving these draws out of Microsoft's replay changes 301 to 303 pixels by more than 8 in frames 1782 and 1785 (both
  kinds) and 1790 (water), 173 or 174 of them solid; nothing in frame 1060. So they are visible there, and ours has no solid pixel in these three frames.

**Resets and memory.** A small DLL between `d3dretrace` and the real one measured `Reset`, the time between frames, the memory of the process (`QueryVideoMemoryInfo`, private bytes)
and its handles. Other work ran on the machine, more of it during our run.

| Reset, frame | `Reset` ours / Microsoft's, ms | Video memory before, after, ours, MiB | Microsoft's | Highest since the last reset, ours / Microsoft's |
| --- | --- | --- | --- | --- |
| 1, 2470 | 17 / 104 | 1,665, 1,408 | 1,288, 1,036 | 1,954 / 1,315 |
| 2, 2786 | 10 / 81 | 1,427, 1,204 | 1,174, 956 | 1,711 / 1,223 |
| 3, 3050 | 26 / 86 | 1,295, 1,099 | 1,086, 855 | 1,569 / 1,123 |
| 4, 3482 | 8 / 95 | 1,295, 1,099 | 1,059, 840 | 1,569 / 1,107 |
| 5, 3922 | 7 / 75 | 1,295, 1,169 | 1,071, 841 | 1,569 / 1,109 |
| 6, 4252 | 81 / 80 | 1,419, 1,274 | 1,176, 979 | 1,703 / 1,221 |
| 7, 4592 | 8 / 75 | 1,675, 1,530 | 1,197, 1,019 | 1,979 / 1,245 |
| 8, 4748 | 14 / 71 | 1,419, 1,274 | 987, 724 | 1,499 / 892 |
| 9, 5488 | 4 / 96 | 1,675, 1,416 | 1,225, 974 | 1,979 / 1,257 |
| 10, 5920 | 11 / 110 | 1,561, 1,046 | 1,116, 861 | 1,844 / 1,119 |
| 11, 6300 | 5 / 80 | 1,561, 1,046 | 1,058, 859 | 1,844 / 1,116 |
| 12, 6876 | 5 / 78 | 1,558, 1,416 | 1,064, 853 | 1,838 / 1,117 |
| 13, 7438 | 9 / 99 | 1,672, 1,274 | 1,193, 981 | 1,972 / 1,243 |
| 14, 8540 | 6 / 96 | 1,672, 1,530 | 1,246, 992 | 1,972 / 1,249 |

- **Nothing accumulates:** the highest value between two resets is 1,979 MiB before the 7th and 1,987 at the end; handles stay at 456 or 457. Private bytes reach
  3.5 GB early (3,476 MiB before the 1st reset) and stay there; Microsoft's reach 2.4 GB. Ours needs 0.4 to 0.8 GB more video memory at its peaks. Not looked into.
- The whole frame of a reset, with everything released and created again, takes 257 to 320 ms in the quiet part of our run (resets 9 to 14), Microsoft's 1,056 to 1,339 ms.
- In that quiet part (frames 6000 to 8999) 1,000 frames take 30 to 31 s with ours and 31 to 36 s with Microsoft's. This is the time of `d3dretrace`, see "Where the time goes".
- **No stalls of our own found.** Frames of up to 4.4 s in the full runs came from other work. One run of each up to frame 4200 with less of it: 79 s for ours, 101 s for Microsoft's,
  no frame of ours above 150 ms that takes more than twice as long as Microsoft's, resets 1 to 5 in 2 to 14 ms against 75 to 121 ms. In a second full run `Reset` took 3 to 12 ms, and twice 103 to 112 ms.
- `d3dretrace` ends without destroying the device, so objects left at its destruction cannot be seen here. `real_d3d9_session_test` covers it on the driver:
  14 resets, 1,500 textures and 1,500 buffers created, drawn with and released before each, equal memory afterwards, no message of the layer.

### Validation

Whole trace with `VK_LAYER_KHRONOS_validation` 1.4.350, no limit on repeated messages: no error. 24,452 times the warning
`Undefined-Value-ShaderOutputNotConsumed-DynamicRendering`, for shaders that write to a second target that is not bound. The same with
synchronization validation (nothing was planted to see that this one reports something), and with descriptor buffers (before the change of the
resolves). With legacy descriptors the known messages 06479 and 07752 (see "Checks of the draws") come for
nearly every draw, about 13 GB of text in some minutes; the run was stopped. The layer crashes when the process ends without destroying the device, as
`d3dretrace` does (`bad_weak_ptr` in its exit handler, no code of ours on the stack), so the exit code of a validated replay means nothing.

### Time

**Superseded by "Timing (clean run)" below;** kept for the frame of the first start.

RTX 4080, optimized build, no window, `d3dretrace -b`, three warm runs each on 2026-12-26 from 11:37 to 11:44, each frame measured from one `Present` to
the next. "World" is every frame from 1000 on without the second loading screen (1700 to 1849). **Provisional:** other work ran on the machine
that day, nothing checked for it during these runs, and the DLL is from before resolves averaged linear light.

| | Total | Frames per second | World, median | World, 99 % | World, worst |
| --- | --- | --- | --- | --- | --- |
| Ours | 48.9, 41.4, 43.2 s | 101, 119, 114 | 10.9, 9.9, 10.1 ms | 21.8, 15.0, 16.6 ms | 26.9, 22.1, 23.3 ms |
| Microsoft's | 43.7, 44.3, 42.8 s | 113, 111, 115 | 10.1, 10.1, 9.9 ms | 16.6, 16.4, 16.6 ms | 48.6, 48.7, 48.6 ms |
| DXVK | 47.0, 43.4, 42.1 s | 105, 114, 117 | 10.9, 9.9, 9.7 ms | 19.0, 18.2, 17.6 ms | 27.6, 23.7, 29.7 ms |

- No difference in speed can be shown: runs of one DLL differ by more than the DLLs do. `d3dretrace` reads and unpacks the trace on the same processor
  and may be the limit, so these are not frame rates of the game.
- Microsoft's DLL has the same slow frames in every run: 3221 (49 ms) and 2420 (38 to 40 ms). Ours has none above 27 ms in the world in these runs.
- **First run:** with an empty shader cache of ours and an empty cache of the driver, frame 686 takes about 600 ms (597, 610 and 622 ms in three runs; DXVK 616 ms).
  With warm caches it does not stand out. `__GL_SHADER_DISK_CACHE_PATH` moves the driver's cache, so that a first run can be repeated.
- 3 of 9 later runs of ours had stalls of 0.16 to 1.9 s in the world, each time at other frames. See the next section.

### Benchmark captures (2026-12-26, 21:00 to 22:10)

`apitrace/swtor.Korriban.Fight.trace` (combat) and `apitrace/swtor.Fleet.trace` (many characters) are **the standard pair for benchmarks** from now on. What they contain is in "Captures for benchmarks" in
`docs/SWTOR_API_TRACE.md`. Release build of that evening (the DLL was newer than every source), RTX 4080, one process at a time. **29 of the 30 runs met the conditions** of the gate: no encoder session (0 in all samples), GPU idle before
and after, 0.5 to 0.9 cores used by other programs (1.1 to 1.3 with the sampler, whose own use is in that). The exception is `prof_fleet_heap_1`, with 1.1 outside cores in the 3 s after it.

```sh
export SWVK_APITRACE_BIN=<apitrace's bin folder>
W=build-b5-rel/timing/<name>; T=apitrace/swtor.Fleet.trace        # and apitrace/swtor.Korriban.Fight.trace
R="python -I tools/swtor/measure_replay.py run --work $W --dll build-b5-rel/src/d3d9/d3d9.dll --dxvk build-b5/upstream/d3d9.dll --patience 5 --trace $T"
python -I tools/swtor/replay_trace.py --dll build-b5-rel/src/d3d9/d3d9.dll --work $W/pictures --trace $T     # pictures, 2 to 3 minutes
$R --set cold --configs heap --runs 2 --warm-up 0 --cold                # empty caches
$R --set warm --configs heap,microsoft,dxvk --runs 3                    # the table; the ranges and marks of the pair are built in
$R --set prof --configs heap --runs 1 --warm-up 0 --sample 1000         # stacks
$R --set mem --configs heap,microsoft,dxvk --runs 1 --warm-up 0 --memory 20
python -I tools/swtor/measure_replay.py report --work $W --set warm --cpu 960-3702     # fight: --cpu 800-6888
```

One run takes 107 s (fight) or 73 s (fleet) with the checks, so the warm series is 21 and 15 minutes. Here a profile (fight) or memory run (fleet) of each DLL took the place of the warm-up, and ours started
with the caches of the cold runs. Results and the evaluation scripts (`tables.py`, `stacks.py`, `phases.py`, `mem.py`, `merge2.py`, `newpipes.py`) are in `build-b5-rel/timing/bench`, which git ignores.

**Pictures** against Microsoft's: no call fails, no error or warning in the log, 11 of 16 frames within the limits (0.06 % of the pixels by more than 8, 50 solid ones):

| Fight, frame | Differ | By more than 8 | Solid | Largest | Fleet, frame | Differ | By more than 8 | Solid | Largest |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1100 | 2.825 % | 0.013 % | 0 | 126 | 1000 | 6.096 % | 0.056 % | 2 | 249 |
| 1800 | 1.967 % | 0.011 % | 0 | 141 | 1400 | 2.980 % | 0.038 % | 0 | 230 |
| **2600** | 2.871 % | **0.066 %** | 0 | 233 | 1800 | 1.530 % | 0.027 % | 1 | 220 |
| 3400 | 1.522 % | 0.007 % | 0 | 136 | 2200 | 2.091 % | 0.031 % | 0 | 219 |
| 4200 | 1.570 % | 0.013 % | 0 | 56 | **2600** | 2.382 % | 0.019 % | **148** | 152 |
| 5000 | 1.603 % | 0.026 % | 0 | 81 | **3000** | 4.540 % | **0.159 %** | 6 | 181 |
| 5800 | 1.390 % | 0.030 % | 0 | 142 | **3300** | 5.154 % | **0.102 %** | 50 | 184 |
| 6600 | 1.086 % | 0.006 % | 0 | 47 | **3600** | 6.123 % | **0.084 %** | 22 | 213 |

- The parts looked at (the densest area of fight 2600, one crop of each fleet frame over a limit) have every object in its place. The differences there are lines one pixel wide on outlines and edges of triangles, most of
  them behind or in front of glowing, blended surfaces: thin geometry in front of light signs in the fleet. That looks like the known difference of the resolves, but it was not traced to it, and DXVK's picture was not compared.
- **Superseded by "Picture differences traced" below**, for the table and for these points. Fleet 2600 has a smooth patch of about 50x20 pixels at the upper edge (x 2024 to 2070) in a beam of light, where ours is up to 15 levels off. It makes the 148 solid pixels. Not a draw that is missing.
- The limits were left as they are, so the script ends with 1 for both captures.

#### Picture differences traced (2026-12-26, 22:10 to 23:15)

Three causes were looked at, frame by frame and draw by draw (`d3dretrace -S <call>` after single draws, with ours, Microsoft's and DXVK's DLL):

1. **The patch in the light beam, and most of the other lines: ours, and DXVK's too. Fixed.** In fleet 2600 it is one draw, call 35306340: a quad of `EmissiveOnly` (`vs_75b1d3ae746d1504`, `ps_deb6438847d07fd9`), added with `ONE`/`ONE` to the 1x
   target, with the depth test against the resolved depth. Every pixel that both DLLs drew was equal, bit for bit. But ours left out 498 pixels, one pixel wide along everything in front of the quad: the resolved depth was the average of the
   samples there, nearer than the background. Glow then blurs 46 of these pixels, up to 192 levels off, into the smooth patch of 15 levels. The cause is `StretchRect` of the depth buffer, see "Multisample resolves".
2. **`if !b` is right.** `ps_693fc80b27eba8c9` has 26 draws in fleet 2600 and 3000, 5 of them visible: they cover the same pixels as Microsoft's, and add the same, with a difference of 1 level in 7 of 41,371 pixels compared.
3. **What is left: the known blending of Microsoft's driver, not ours, not fixed.** It was called "blended over an edge" in "Multisample resolves". In fleet 3000, 3,872 of about 4,500 wrong pixels of the 4x target come from two draws of light (`Uber`,
   `ps_aa9aa6296a507ede`, `ONE`/`ONE`, calls 44089672 and 44089693). Before them these pixels are right.
   - Ours is the brighter one in 3,868 of the 3,872, by 13 to 16 levels in the median. DXVK averages stored values; its picture is 2 levels from Microsoft's in the median there, so Microsoft's samples have become the average of the stored values.
   - Before the resolve, ours is brighter in 97 to 100 % of the wrong pixels of fleet 1000, 2600, 3000 and 3600, and the average of stored values is within 8 levels of Microsoft's in 92 to 99 % (DXVK's textures are a little more blurred, so not exact).
   - It needs no game data: two areas of 200 and 40 with a common edge, 4x. After one triangle over both that adds a constant, or blends with alpha, all 307 edge pixels (512x512) and 864 (1440x1440) have the average of stored values in Microsoft's
     DLL. None at 256x256, none if the blending changes nothing (`ZERO`/`ONE`), and none if the two areas are drawn again instead of one triangle. Ours keeps the samples in all cases.

| Fight, frame | Differ | By more than 8 | Solid | Largest | Fleet, frame | Differ | By more than 8 | Solid | Largest |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1100 | 2.815 % | 0.011 % | 0 | 37 | 1000 | 2.191 % | 0.027 % | 0 | 73 |
| 1800 | 1.964 % | 0.009 % | 0 | 43 | 1400 | 1.482 % | 0.024 % | 0 | 68 |
| 2600 | 2.446 % | 0.015 % | 0 | 48 | 1800 | 0.970 % | 0.022 % | 0 | 80 |
| 3400 | 1.499 % | 0.006 % | 0 | 40 | 2200 | 1.155 % | 0.025 % | 0 | 85 |
| 4200 | 1.558 % | 0.009 % | 0 | 56 | 2600 | 0.994 % | 0.005 % | 0 | 52 |
| 5000 | 1.395 % | 0.005 % | 0 | 57 | **3000** | 2.180 % | **0.098 %** | 0 | 62 |
| 5800 | 1.233 % | 0.005 % | 0 | 78 | 3300 | 1.774 % | 0.024 % | 0 | 71 |
| 6600 | 1.082 % | 0.006 % | 0 | 47 | 3600 | 3.037 % | 0.053 % | 3 | 73 |

- **15 of 16 frames are within the limits** (before: 11). DXVK, for comparison, has 1.1 to 2.6 % of the pixels off by more than 8, probably mostly from its other resolve and filter.
- **All 115 frames of the four earlier captures are within 0.06 % and 50 solid pixels**, the seven scenes with depth of field too. They had an exception of 0.3 % and 6,000, which is removed from `replay_trace.py`.
- **Fleet 3000 has its own limit of 0.15 %** (owner's decision, 2026-12-26; `FRAME_TOLERANCE` in `replay_trace.py`). Not yet replayed with it. The limit for solid pixels should stay for all, because it finds real errors, and this effect has none in that frame.
- Checked with the DLL of 22:43, which has the unfinished work of that evening on compile workers in it. The first capture with the validation layer and synchronization validation: no error, only the known warning about
  outputs that no target takes (24,452 times, as before).
- `diff_texture` counts the depth resolves as an intended difference, and now has every kind of depth buffer: 42 depth resolves, 3,255,996 checks, 0 mismatches (2,000 sessions, seed 1).

**Warm runs**, three of each DLL in turn, world frames only (fight 800 to 6889, fleet 960 to 3703); lowest / median / highest of the runs:

| Fight | Ours | Microsoft's | DXVK |
| --- | --- | --- | --- |
| World, s | 95.8 / 96.0 / 99.1 | 95.5 / 95.9 / 99.2 | 93.4 / 96.7 / 107.5 |
| Frames per second | 61.5 / 63.5 / 63.6 | 61.4 / 63.5 / 63.8 | 56.7 / 63.0 / 65.2 |
| Median, ms | 14.96 / 15.08 / 15.26 | 14.91 / 14.99 / 15.49 | 14.61 / 15.16 / 17.35 |
| 95 %, ms | 21.6 / 21.7 / 24.8 | 22.0 / 22.1 / 22.7 | 21.3 / 22.1 / 23.4 |
| 99 %, ms | 23.0 / 23.2 / 26.5 | 23.8 / 24.2 / 25.3 | 22.6 / 23.4 / 25.6 |
| 99.9 %, ms | 26.1 / 26.2 / 29.3 | **31.1 / 31.6 / 32.0** | 25.9 / 26.7 / 28.5 |
| Worst, ms | 35.0 / 35.7 / 40.2 | **77.2 / 78.9 / 88.7** | 34.9 / 35.2 / 35.5 |
| 1 % low | 36.0 / 40.4 / 41.0 | 34.5 / 35.2 / 36.3 | 37.5 / 40.3 / 41.6 |
| 0.1 % low | 30.2 / 32.9 / 33.8 | **21.6 / 22.5 / 23.1** | 32.9 / 33.3 / 34.3 |
| Above twice the median; above 33 ms | 2 / 2 / 6; 1 / 2 / 3 | 8 / 9 / 10; 5 / 5 / 6 | 1 / 1 / 3; 1 / 1 / 1 |
| Mean step from frame to frame, ms | 0.54 / 0.55 / 0.56 | **0.67 / 0.70 / 0.72** | 0.53 / 0.53 / 0.56 |

| Fleet | Ours | Microsoft's | DXVK |
| --- | --- | --- | --- |
| World, s | 58.7 / 58.8 / 60.1 | **63.4 / 63.6 / 64.4** | 59.4 / 60.0 / 61.6 |
| Frames per second | 45.7 / 46.7 / 46.7 | **42.6 / 43.1 / 43.3** | 44.5 / 45.7 / 46.2 |
| Median, ms | 18.67 / 18.71 / 19.14 | **19.99 / 20.15 / 20.22** | 18.89 / 19.12 / 19.68 |
| 95 %, ms | 38.7 / 38.8 / 39.9 | **42.7 / 42.9 / 42.9** | 39.6 / 40.0 / 41.0 |
| 99 %, ms | 42.3 / 43.8 / 47.0 | **49.1 / 52.2 / 52.7** | 43.0 / 43.5 / 44.4 |
| 99.9 %, ms | 52.6 / 53.0 / 60.7 | **64.4 / 66.8 / 69.1** | 51.6 / 53.7 / 54.1 |
| Worst, ms | 55.6 / 57.6 / 64.8 | **70.5 / 75.1 / 79.5** | 56.2 / 56.6 / 57.4 |
| 1 % low | 19.2 / 21.1 / 21.2 | **16.9 / 17.1 / 17.8** | 20.9 / 20.9 / 21.1 |
| 0.1 % low | 15.9 / 18.1 / 18.5 | **13.6 / 13.8 / 14.4** | 18.0 / 18.2 / 18.5 |
| Above twice the median; above 33 ms | 254 / 256 / 288; 365 / 367 / 377 | 260 / 276 / 291; 459 / 459 / 461 | 280 / 283 / 289; 386 / 396 / 414 |
| Mean step from frame to frame, ms | 0.90 / 0.90 / 0.91 | **1.45 / 1.47 / 1.50** | 0.87 / 0.89 / 0.89 |

Bold: worse than ours in every run, without overlap.

- **Fight:** the average is the same for all three. Ours is steadier than Microsoft's (0.1 % low +46 %; the 1 % low +15 %, but its ranges overlap: one run of ours was slower as a whole).
- **Fleet:** ours has 8 % more frames per second than Microsoft's, 1 % low +23 %, 0.1 % low +31 %. Against DXVK: 2 % more frames, overlapping; lows equal.
- The many frames above 33 ms in the fleet are the heavy views (from frame 3200 on, about 37 ms), not stalls.
- **Frames that are slow in every run** (over 1.5 times their neighbors), lowest time of the three: ours 804 (35 ms), 3739 (23), 6517 (19) in the fight and 2855 (39), 3105 (27), 3028 (27) in the fleet. Microsoft's has the same ones
  and 1067 (77), 1074 (37), 812 (33); in the fleet 2853 (35) and 1617 (25). DXVK's are those of ours but 3739, and 2853.
- While the world appears (fight 772 to 799, fleet 858 to 959), the worst frame of ours is 50 to 54 and 39 to 49 ms, of Microsoft's 146 to 156 and 86 to 87 ms.
- `d3dretrace` is the limit again (below), so these are not frame rates of the game, and differences of the DLLs are larger than they look here.

**Cold start** (empty caches of ours and the driver, only the list in the DLL), two runs each:

| | Fight | Fleet |
| --- | --- | --- |
| Waits of drawing from 5 ms on, frames 1 to 4 (loading) | 4 and 3; 167 and 142 ms | 2 and 3; 90 and 159 ms |
| Waits while the world appears | **0** | **5 and 5; 298 and 316 ms**, in frames 858, 896 and 914 of the log |
| Waits once the world is complete | **0** | **0** |
| Frames with those waits, ms cold (warm) | | 860: 78, 95 (15); 898: 118, 124 (24); 916: 102, 109 (14) |
| Compiled by the drawing thread | 0 | 0 |
| All frames slower while workers compile | until 1048, factor 1.8, 13 s after the start | until about 1165, factor 1.8, 13 s after the start |
| Added time in that phase, after the world appears | 4.0 s | 4.1 s |
| Pipelines used that are not in the list | at least 7 | 71 of 234 |

- **"No compile stutter" does not hold for unseen content yet.** The fleet uses shaders that no earlier capture drew with. Three times a draw came before the worker had compiled the library: each a frame of 78 to 124 ms.
  The other new pipelines (24 new pairs, 14 with a shader that is not in the list, 48 with a new state) were linked, or their libraries were ready, without a wait of 5 ms or more.
- `d3dretrace` reaches the world 3 s after the start. The game loads for longer, which gives the workers more time; how much that helps was not measured.
- The two shorter waits (9 to 14 ms, frames 858 and 896) are for converting the same pixel shaders to SPIR-V. (The log only named the vertex shader then, which was converted long before.)
- **The other cost is processor time:** until the 1,927 libraries are done (156 to 160 s on all threads), every frame takes 1.8 times as long in this replay, 38 instead of 21 ms at the start of the fight.
- Adding both captures to `known_pipelines.txt` would hide the three waits, and with them this test: the same captures cannot show then how unseen content behaves.

**Cold start on unseen content, before and after** (2026-12-26, 23:13 to 23:25). The design is in `docs/PORT_HANDOFF.md`, "The first draw with a new shader". Fleet, whole capture, Release builds of the same evening
in turn, two cold runs each and then the second of two runs with warm caches. **All eight runs met the conditions of the gate** (0.6 to 0.7 cores used by others), so this is the quiet measurement.

| | Before | After | Warm, before | Warm, after |
| --- | --- | --- | --- | --- |
| Waits of drawing from 5 ms on while the world appears | 5 and 5; 288 and 304 ms | **6 and 6; 164 and 158 ms** | 0 | 0 |
| Longest of them, ms | 100, 100 | **40, 42** | | |
| The same in frames 1 to 4 (loading) | 4 and 3; 172 and 167 ms | 4 and 4; 70 and 75 ms | 0 | 0 |
| Frames over 33 ms, 858 to 1165 | 167, 164 | **15, 17** | 7 | 6 |
| Frames over 33 ms, 858 to 3199 (after that, the views are heavy) | 179, 173 | 26, 22 | 8 | 7 |
| Longest frame, 858 to 3199, ms | 104, 106 | 50, 52 | 42 | 53 |
| Median, 960 to 1165, ms | 34.5, 34.6 | **21.0, 20.9** | 20.4 | 20.5 |
| World frames in the first 15 s, times as long as warm (median) | 1.67, 1.63 | **1.03, 1.01** | | |
| World frame reached after 15 s | 1246, 1247 | 1386, 1400 | 1471 | 1469 |
| Whole capture, s | 69.0, 68.7 | 66.0, 64.8 | 65.3 | 64.0 |
| Processor time of the workers, s | 157, 156 | 135, 134 | 2.3 | 2.5 |

- **What each wait was** (a build that wrote down every task): the pixel shaders `fs.2cc44b6` (frame 858), `fs.83fcd3c` (896) and `fs.808c429` (914). None was in the list, and in the order of creation they were number 1,532, 840 and 484, while the workers had
  finished 102, 259 and 315 libraries of new shaders (and all 245 of known ones). The game set them 15, 7 and 1 ms before the draw. A worker started in the same 0.1 ms, and needed 95, 110 and 104 ms, 99 % of it processor time. So nothing waited for a queue, a priority or a lock. The two short waits were the conversion of the first two.
- **One wait more than before:** `fs.43c5851` in frame 1129, 42 ms. With four workers it is not reached in time anymore. That is the price of the frames in between.
- **Longer loading:** a build that paused in frame 800 had one wait of 10.6 ms with 3 s and none with 6 s (one run each). The replay gets to the world 3 s after the start. How long the game loads was not measured, and neither was the old build with a pause.
- **Why the frames were slow:** the library workers share the 8 cores (16 threads) with the replay. Median of frames 960 to 1099 against warm, one run each, by number of library workers: 1: 0.97, 2: 0.98, 4: 1.03, 7: 1.47, 9: 1.72, 10 (before): 1.70.
  A lock or the driver doing one thing at a time would show with few workers as well, and the workers run 99 % of the time while the world is drawn. So it is the processor: at most 3 % is anything else.
- **The trade:** with 4 workers the rest of the libraries takes up to 30 s of a drawn world (120 s of processor time, calculated) instead of 11, and a new shader can come up in that time. It costs 25 to 60 ms then, once; ten workers cost 14 ms in *every* frame.
- **Fight,** one cold run each up to frame 2500: waits in frames 1 to 4 from 4 with 166 ms to 1 with 26 ms, none in the world before and after; frames 772 to 1048: 203 to 19 over 33 ms, median 37.3 to 22.2 ms.
- **Pictures:** 11 fleet frames are the same in every pixel whether all draws use linked pipelines with the normal libraries or with those for the constants of the state (two builds made for this, without optimized pipelines).
  12 frames of a normal run are the same with and without these libraries.
- Hiding whole captures from the list, to see how good the order is: `hold.py`, `learn.py` (the constants), `an.py` (tasks), `final.py` (this table) in `build-cold-rel`, which git ignores.

**Where the time goes**, one run of ours for each capture with `--sample 1000`, µs per frame of the world (per draw in brackets: 2,541 and 2,634 draws). Processor time from the cycle counters, split by stacks:

| Thread | Fight | Fleet | Inside our DLL / NVIDIA's driver / Windows (fight) |
| --- | --- | --- | --- |
| Main thread, all | 15,461 | 21,714 | |
| Main thread, our DLL and below | **613** (0.24), 4.0 % | **733** (0.28), 3.4 % | 86 / 2 / 12 % |
| `swvk-cs` | **1,589** (0.63) | **1,902** (0.72) | 36 / 59 / 5 % |
| `swvk-submit` | 615 | 709 | 0 / 7 / 93 %; 84 % is the system call of the present |
| `swvk-queue` | 221 | 263 | 1 / 2 / 97 % |
| `swvk-descriptor` | 100 | 127 | 63 / 0 / 37 % |
| Compile workers, warm | 0 | 0 | |

For comparison in the fight, with the sampler before its correction (which does not matter for the main thread): DXVK 560 µs in the main thread, Microsoft's 876; ours in that run 588. The threads other than the main one, from the
warm runs, fight / fleet: ours 2,376 / 2,770, DXVK 2,358 / 2,780, Microsoft's 6,217 / 7,806 µs.

| `swvk-cs` by what it does | Fight, µs (share) | Fleet, µs (share) | Driver's part |
| --- | --- | --- | --- |
| Render passes, barriers, resolves, clears | 372 (23 %) | 426 (22 %) | 81 to 88 % |
| Pipeline state and binding | 322 (20 %) | 385 (20 %) | 67 to 70 % |
| Flushes, command buffers, uploads | 153 (10 %) | 198 (10 %) | 63 to 68 % |
| The draw call and `drawGeneric` | 131 (8 %) | 156 (8 %) | 66 to 68 % |
| Push data (addresses of the constants) | 128 (8 %) | 135 (7 %) | 58 to 68 % |
| Vertex and index buffers; commands that bind them and the layout | 93 + 92 (12 %) | 95 + 126 (12 %) | 0 to 42 % |
| Dynamic state | 83 (5 %) | 75 (4 %) | 84 to 87 % |
| Descriptors | 61 (4 %) | 128 (7 %) | 19 to 22 % |
| State, draw and constant commands; rest | 157 (10 %) | 179 (9 %) | 0 to 8 % |

Each share is known to about 1 to 2.5 points (1,907 and 1,086 samples). Top 15 by self time, fight (843 and 1,907 samples; from about the sixth row on the order is noise):

| Main thread, in our DLL | % of its 613 µs | `swvk-cs` | % of its 1,589 µs |
| --- | --- | --- | --- |
| `copyConstantData` | 6.6 | bind of the vertex layout (`device_bind.cxx:760`) | 2.5 |
| `SetStreamSource` | 5.6 | `updateVertexBufferBindings` | 2.0 |
| `undirtyTextures` | 4.5 | `updateGraphicsPipeline` | 2.0 |
| `updateShaderConstants` | 3.9 | `updatePushDataBindings` | 1.8 |
| `bindVertexBuffer` | 3.4 | `SwvkCsThread::runWorker` | 1.5 |
| `SetIndices` | 3.3 | `drawIndexed` | 1.4 |
| `DrawIndexedPrimitive` | 3.2 | `getImageDescriptor` | 1.4 |
| `bindIndices` | 3.1 | `SwvkGraphicsPipelineStateInfo::hash` | 1.2 |
| `D3D9VertexBuffer::QueryInterface` | 2.6 | state command (`device_state.cxx:3086`) | 1.0 |
| `memcpy` | 2.6 | `getPipelineHandle` | 1.0 |
| `prepareDraw` | 2.4 | `updateGraphicsPipelineState` | 1.0 |
| `D3D9IndexBuffer::QueryInterface` | 2.1 | `updateDescriptorHeapBindings` | 0.9 |
| `SetPixelShader` | 2.0 | state command (`device_state.cxx:3121`) | 0.9 |
| `setStateTexture` | 2.0 | draw command (`device_draw.cxx:469`) | 0.8 |
| `SetVertexShader` | 1.8 | `gatherPushData` | 0.8 |

**Most promising on the processor**, in this order:

1. **Binding pipelines** on `swvk-cs`: 322 and 385 µs, 20 % of the thread. `updateGraphicsPipelineState` with the driver below it is 233 and 289 µs of that. Fewer binds, or cheaper ones.
2. **Fewer submissions:** the fleet has 16.2 submissions per frame (46 render passes, 87 barriers). `SwvkCommandPool::getCommandBuffer` (`vkBeginCommandBuffer`) alone takes 182 µs (11 %) in the fight and 109 µs (6 %) in the fleet. Part of these
   submissions may exist only because the GPU is idle in a replay (31 to 37 % used), so count them in the game first.
3. **Constants, vertex and index buffers in the main thread**, the thread the game runs on: `updateShaderConstants` 99 and 125 µs (16 and 17 % of the DLL there), `SetStreamSource` and `SetIndices` together 140 and 122 µs (23 and 17 %). In the
   fight, `QueryInterface` of the two buffer classes is 29 µs of it (5 %), which DXVK does not have: it casts.

**The sampler had a bias, now corrected** in `measure_sampler.cxx`: it looked at the other threads right after it had suspended the main thread, when they had run out of work. Now the main thread has every second tick for itself. Check: `swvk-cs` is found running
in 9.0 % (fight) and 7.7 % (fleet) of its samples and used 9.0 and 7.6 % of the time by its cycle counter; before, 2.5 against 8.6 %. Do not weight stacks with the cycles in the file: a thread that is found waiting
has used them elsewhere. `stacks.py` counts running samples only.

**Merging draws**, fight, 13 ranges of 20 frames spread over the world, 696,195 draws. `merge` was first tried on 4 frames, and a second count that treats every `Set` call alike gives the same runs in both ranges:

| Neighbors may differ in | Draws in runs of 1 / 2 to 4 / 5 to 16 / 17 and more | At least 2 / 4 / 16 | Mean length from 2 on | Draws saved |
| --- | --- | --- | --- | --- |
| nothing (what `VK_EXT_multi_draw` gets now) | 97.0 / 1.9 / 1.1 / 0 % | 3.0 / 1.2 / 0 % | 2.8 | 1.9 % |
| **shader constants** | 75.6 / 16.8 / 6.7 / 0.9 % | **24.4 / 10.4 / 1.0 %** | 3.0 | **16.3 %** |
| also textures and samplers | 73.0 / 18.1 / 8.0 / 0.9 % | 27.0 / 12.4 / 1.0 % | 3.1 | 18.3 % |
| also vertex and index buffers | 20.5 / 9.5 / 10.4 / 59.6 % | 79.5 / 71.9 / 60.1 % | 13.4 | 73.6 % |

- **What ends a run** of the second row: other vertex or index buffers as the only reason 59 %; other shaders 28 % (never alone); other textures 9 % (2.4 % alone); states 1.3 %, targets 1.2 %.
- Between neighbors in a run, 7 vertex registers change in the median, 10 at 90 %, 116 at most, mostly c0 to c7 and c12 to c14; pixel constants nearly never.
- **Upper bound:** 14.4 % of the draws more than now, 366 per frame. If each cost nothing at all on `swvk-cs`: 229 µs per frame, 14 % of the thread. But the pipeline is bound once for a run already, so a merged draw saves the push data, the
  draw call and its commands, about 0.11 µs: **about 40 µs per frame, 3 % of `swvk-cs`**. The constants still have to be written, now into an array, in the main thread.
- **Not worth building.** The potential is in the last row, which needs shaders that read the vertices themselves, or buffers that share one `VkBuffer`. Not looked into.

**Memory in the fleet**, one run each, every 20 frames, MiB:

| | Ours | Microsoft's | DXVK |
| --- | --- | --- | --- |
| Video memory, median from frame 1500 on; peak | 1,715; 1,971 | 1,274; 1,566 | 1,715; 1,971 |
| Shared memory, median; peak | 342; 342 | 59; 63 | 341; 341 |
| Working set, median; peak | 1,185; 1,193 | 615; 670 | 1,136; 1,145 |
| Private bytes, median; peak | 3,014; 3,279 | 2,057; 2,295 | 2,922; 3,187 |

Our allocator at the last frame (a build of the same objects with one more export, `tools/stats` in `build-b5-rel/timing/clean`):

| Memory | Allocated | Used | Chunks |
| --- | --- | --- | --- |
| Video memory | 1,790 | 1,557 | 10 chunks with 1,288, and 502 in allocations of their own (large targets and similar) |
| Video memory that the processor can write | 20 | 15 | 2 chunks with 12, and 8 on its own |
| Shared memory, cached | 220 | 174 | 7 chunks |
| Shared memory, not cached | 64 | 7 | 1 chunk |

- Of the 405 MiB of video memory more than Microsoft's at the peak, 233 are **not used inside of the chunks**, and about 160 are not from our allocator (1,971 less 1,810): pipelines and other memory of the driver, by exclusion. DXVK has the same.
- The peak is one more chunk of 256 MiB, from frame 3220 on. There is no split into textures, buffers and targets without a change of the code.

**Left out for time** (90 minutes): fewer than five warm runs, so differences below about 4 % cannot be shown; a profile of DXVK with the corrected sampler, so its `-cs` thread has no split; the profile of Microsoft's and DXVK in the fleet;
memory in the fight; the cause of the patch in frame 2600; merging in the fleet; pictures of DXVK.

#### Combined build, 2026-12-27 (12:24 to 13:36)

Release build of the tree with the depth resolve, the library queue, the work of "CPU targets", "Frame pacing" and "Memory" together. "Before pacing" is `build-pace-rel/before/d3d9.dll`; it also lacks the work on memory. RTX 4080, driver 621.47, one replay at a
time, order rotated each round, a cache folder for each DLL. **All 40 replays that were timed or measured met the conditions of the gate; none was discarded** (0.3 to 0.7 cores used by others). World frames, median (lowest to highest):

| Fleet, 5 runs each | Combined | Before pacing | Microsoft's |
| --- | --- | --- | --- |
| Frames per second | **44.3** (44.2 to 44.6) | 44.2 (41.0 to 44.4) | 36.8 (35.6 to 38.3) |
| 1 % low | **21.1** (20.9 to 21.3) | 20.6 (14.9 to 20.8) | 15.2 (15.0 to 15.5) |
| 0.1 % low | **18.5** (18.2 to 18.7) | 17.8 (13.2 to 18.0) | 13.4 (13.2 to 13.6) |
| Worst, ms | **56.2** (55.0 to 57.8) | 59.5 (57.8 to 82.6) | 80.8 (78.6 to 82.8) |
| Mean step, ms | **0.77** (0.74 to 0.81) | 0.97 (0.94 to 1.43) | 1.45 (1.39 to 1.70) |
| Frames above 33 ms | 419 (417 to 424) | 414 (411 to 442) | 557 (498 to 634) |
| *Of the median of each frame:* 1 % low, 0.1 % low, worst, step | 21.2, 18.6, 56.2, 0.61 | 20.8, 17.8, 58.8, 0.87 | 15.3, 13.5, 80.8, 1.33 |

| Fight, 3 runs each | Combined | Before pacing | Microsoft's |
| --- | --- | --- | --- |
| Frames per second | 61.4 (60.9 to 62.3) | 61.0 (61.0 to 61.3) | 51.0 (50.9 to 51.3) |
| 1 % low | **41.0** (40.6 to 41.3) | 38.4 (37.3 to 38.5) | 29.9 (29.6 to 30.0) |
| 0.1 % low | **34.6** (34.6 to 34.6) | 29.5 (29.4 to 31.7) | 21.7 (21.5 to 21.8) |
| Worst, ms | **35.1** (34.6 to 35.2) | 36.8 (36.7 to 38.1) | 80.9 (79.9 to 81.3) |
| Mean step, ms | **0.51** (0.50 to 0.51) | 0.61 (0.60 to 0.64) | 0.72 (0.71 to 0.72) |
| Frames above 33 ms | 1 (1 to 1) | 3 (1 to 3) | 22 (20 to 26) |

- **The lows of the fleet are better than before pacing, by a little:** 1 and 0.1 % low do not overlap; the worst frame only touches (57.77 against 57.76 ms). The frame rate and the number of frames above 33 ms are the same. This compares the whole tree, so it does not say which change did it.
- **The slow episode came back, in the DLL from before pacing:** its first run had 52.7 instead of 39 ms from frame 3460 on (1 % low 14.9), with 0.54 cores used by others. So an episode in that scene does not need the held present. Without that run, "before" has 20.5 to 20.8, 17.7 to 18.0 and 57.8 to 60.1 ms.
  The frame log was therefore not needed.

**Cold start, fleet:** empty database and caches, the list of known pipelines in the DLL.

| Run | Waits from 5 ms on in the world: number, sum, longest | Frames above 33 ms, 858 to 1165 (858 to 959) | First 15 s of the world, times as long as warm (median) | Time of the workers, s |
| --- | --- | --- | --- | --- |
| **Combined, defaults** (2) | 6, 180 and 182 ms, 52 and 51 ms | **133 and 110** (30 and 25) | **1.58 and 1.55** | 155, 155 |
| Combined, `swvk.keepUnusedLibraries = True` | 6, 171 ms, 46 ms | 128 (25) | 1.58 | 155 |
| Before pacing | 6, 168 ms, 47 ms | 131 (28) | 1.61 | 156 |
| **The DLL measured on 2026-12-26** (`build-cold-rel/new`) (2) | 6, 165 and 167 ms, 51 and 42 ms | **147 and 148** (27 and 32) | **1.61 and 1.61** | 158, 157 |
| The same DLL on 2026-12-26 | 6, 164 and 158 ms, 40 and 42 ms | 15 and 17 | 1.03 and 1.01 | 135, 134 |
| Combined, `swvk.numCompilerThreads = 4` | 27, 914 ms, 67 ms | 91 (32), worst 298 ms | 1.43 | not noted |
| Combined, warm (5) | 0 | 6 to 7 | 1 | |

- **Freed libraries cost nothing on a cold start:** the same waits, and frames as with all libraries kept, within what two runs differ by.
- **The frames between the waits are 1.6 times as long as warm, not 1.02 as on the evening before, and that is not a regression of the code:** the very DLL of that evening does the same today, also with that evening's environment variables.
  1.6 is what ten workers cost then. Even with 4 compiler threads in all it is 1.43. So background compiling slows the replay far more today than it did then, and **the gain of "fewer workers while a world is drawn" was not reproduced.** Warm runs are as fast as ever.
- **Explained in "Why the two days differ" below,** which also corrects the lead over Microsoft's in the tables above. Written before that: same driver, no restart since 2026-12-25, no update or power event found, 16 compiler threads in both logs. Not measured: the clock of the processor under load, how many workers run at a time, on which cores. Check that first, before trusting either number.

**Second launch**, right after a cold run, with its caches: **no wait, 6 frames above 33 ms from 858 to 1165 as in every warm run, worst 38 ms, 1.00 times warm; no frame from 858 to 1590 was more than 5 ms above the warm median.** The same with libraries kept (2 such frames).
Later in that run, 11 frames were more than 5 ms above it, the most 16 ms (3474: 48 instead of 32). The five warm runs, which create the libraries again too, have 1 to 5 such frames, at other places and never by more than 10 ms, and the run with libraries kept has 3. So no frame is slow in every launch.
So creating freed libraries again at the first draw cannot be seen while the world appears, and nothing repeatable later. (70 of 651 known pipelines were used, 2.1 s of worker time.)

**Memory, fleet**, one run each, median from frame 1500 on / peak, MiB. It confirms "Memory":

| | Combined | Microsoft's |
| --- | --- | --- |
| Video memory | 1,530 / 1,722 | 1,274 / 1,566 |
| Shared | 202 / 218 | 59 / 63 |
| Private bytes | 2,460 / 2,659 | 2,059 / 2,298 |

**Pictures** against Microsoft's (`replay_trace.py`): fleet exit code 0, no call failed, no error or warning in the log, 8 of 8 frames "ok" (frame 3000 with its own limit of 0.15 %, at 0.098 %). Fight exit code 0, 8 of 8 frames "ok".

Not measured: DXVK; a cold start of the fight; the real game. Raw data and scripts: `build-final-rel` (`bench.py` runs, `ev.py` evaluates), which git ignores.

#### Why the two days differ (2026-12-27, 13:35 to 14:30)

**Cause: the quality of service (QoS) that Windows gives the replay.** Its processor time was scheduled worse on the 27th, nothing was slower and nothing waited. A program has "high" if it, or the program it descends from, owns the window with the focus,
and less otherwise ([Quality of Service](https://learn.microsoft.com/en-us/windows/win32/procthread/quality-of-service)). With less, Windows puts busy threads on both hardware threads of the two preferred cores (0 and 3, processors 0, 1, 6 and 7) while other cores are idle.
`measure_replay.py` now asks for "high" for the replay (`SetProcessInformation`, only that process), and today then gives the numbers of the 26th. Same binaries, fleet unless noted, all runs with the conditions met but one (see below):

| | 26th, evening | 27th, as Windows decides | 27th, "high" |
| --- | --- | --- | --- |
| Microsoft's, frames per second | 43.1 (3 runs) | 36.8 (5), 37.3 and 37.0 again | 42.4, 41.9, 41.0, 43.3 |
| Microsoft's, 1 % low | 17.1 | 15.2 | 17.9, 17.4, 16.9, 17.6 |
| Microsoft's, main thread / driver thread, ms per frame | 22.1 / 7.8 | 26.2 / 9.0 | 22.0 to 23.3 / 7.7 |
| Microsoft's, fight, frames per second; 1 % low | 63.5; 35.2 | 51.0; 29.9 | 62.2, 62.3; 37.6, 37.3 |
| Ours (`build-final-rel`), frames per second | 46.7 (other code) | 44.6 (42.9 to 45.2, 8 runs) | 46.0 (45.0 to 47.7, 8 runs) |
| Ours, fight, frames per second; 1 % low | 63.5 (other code) | 61.4; 41.0 | 64.5, 64.8; 42.5, 42.6 |
| `swvk-cs`, ms per frame | 1.77 (other code) | 1.72 | **1.24** |
| Cold start, `build-cold-rel/new`: first 15 s against warm; frames above 33 ms | 1.02; 15 and 17 | 1.61; 147 and 148, again 1.54; 120 | **0.99; 17** (one run) |

- **Where Microsoft's lost it:** all in processor time of its two busy threads (main +19 %, driver +15 %). Waiting stayed at about 1 ms per frame. The clock was 111 % of the base clock (5.2 GHz) in every full run recorded today, good or bad; the 26th has no record.
- **Proof that it is the sharing of cores:** with the replay limited to one hardware thread per core (affinity 0x5555) and no change of the QoS, Microsoft's has 43.1 frames per second and 21.8 / 7.7 ms. The other hardware thread of the busiest core was in use for 34 % of the time by default, 16 % with "high", 3 % with the affinity.
- **Why ours lost less:** outside a cold start it has one busy thread. On a cold start the compiling threads were put next to the main thread. So the gain of "fewer workers while a world is drawn" is real after all.
- Repeated in short runs of Microsoft's (frames 961 to 1690, in turn): 25.1, 24.9, 24.1 ms by default, 21.6, 21.1, 21.0, 20.4 with "high". A priority of "high" gave 23.8, four small background loads 25.3.
- **What changed between the days is inferred, not measured:** the last input at the machine was at about 23:50 on the 26th. The good runs are from before (last at 23:22). The slow ones, from 03:35 on, are from after; now Explorer has the focus, not the terminal. The focus on the 26th was not recorded, and it was not moved now to test this.

**What it means for older numbers.** All warm numbers from the night of the 27th on are from the worse state. Comparisons of our own DLLs within a series stand, but absolute times are too high (`swvk-cs` by 40 %).
**The lead over Microsoft's in "Combined build" is too large.** With the QoS that the game has, ours has 1.08 times the frame rate and 1.22 times the 1 % low in the fleet (3 runs each), 1.04 and 1.13 in the fight (2 runs each); there it was 1.20 and 1.39, 1.20 and 1.37.
DXVK and the cold start of `build-final-rel` were not repeated.

**Ruled out:** power plan ("GameTurbo (High Performance)" on both days; writing the display timeout at 19:00 on the 26th kept it), core parking (off), clock, heat (GPU at most 52 C), power state of the GPU (0.8 to 1.0 GHz on both days), driver and its update, encoder (0 sessions), virtual machines (none running), timer resolution (1 ms now; not known for the 26th), 3D V-Cache service (stopped; this processor has one cache).

**Slow episodes: still open.** 18 warm runs with the frame log, 9 by default and 9 with "high", had one short episode (frames 1068 to 1087, 1.23 times), by default. The arithmetic probe was unchanged and the cache probe three to five times as high, as in the night. In that second the `System` process used 0.44 cores.
But the same load of `System`, and bursts of Defender with `svchost` of up to one core for two seconds, came in other runs without an episode. So neither is shown to be the cause, and one against none does not show that "high" prevents them.

**How to measure from now on:**

1. Leave `--qos high` (the default). `--qos default` is only for studying this effect.
2. Have `microsoft` in `--configs` of every series, in turn with ours, at least 3 runs each. Compare across days only what `report` prints under "relative to Microsoft's".
3. Drop a series if `report` says REJECT THE SERIES: Microsoft's is more than 5 % from 43.1 (fleet) or 63.5 (fight). After an update of Windows or the driver, measure `REFERENCE` in the script again.
4. Drop runs with marks. New reasons: QoS refused, another power plan than in the first run of the folder or a change during the run, processor below 105 % of its base clock, GPU throttled by heat or its power supply, another program with half a core or more for over a tenth of the run, no record of the machine.

`results.jsonl` now also has the QoS, power plan, program with the focus, minutes since the last input, clocks, temperature, power and the loudest programs. `<label>.machine` has a line for every second: use and clock of each processor, the GPU, transfers, available memory, processor time of other programs (names only).
One run of the fight has the mark "no record of the machine", because a counter of Windows failed for one second; up to a tenth of the seconds may now fail. The new reasons were tested with made-up records, except for the QoS and the power plan, which were not made to fail.

**For the owner:** nothing has to be changed for the measurements. For the game: Process Lasso has not logged anything since 14:25 on the 26th and its service is stopped, though set to start automatically. Its rules give `swtor.exe` the processors 0, 2, ... 14 and the plan "Bitsum Highest Performance". So the game runs differently with and without it; decide which one is wanted before judging the game.

Raw data and scripts: `build-diag` (`bench.py`, `cmp.py`, `cold.py`, `epi.py`, `series`), which git ignores.

### CPU targets (2026-12-27, 00:05 to 03:15)

The three targets above, and the cost of the depth resolve. Each change is in "Deliberate differences from upstream" of `docs/PORT_HANDOFF.md`. **Pictures: all 16 frames of the pair have the same pixels** as with the DLL
from before (`replay_trace.py --reference-dll`), the last time with a DLL that has everything but later changes of the pipeline database (another task).

**Counted first**, with a build that has counters (µs are not comparable there), per frame of the world, fight / fleet, before the changes:

- **Little is redundant.** `SetStreamSource` 3,676 / 2,669 calls, 16 / 24 % of them the same again; `SetIndices` 2,471 / 2,571, 41 / 23 %. What is left is really another buffer for the next draw: binding them at the draw
  instead of at the call would save nothing. No upload of constants (2,087 / 1,945 for vertex shaders) had the contents of the last one.
- **Pipelines:** 677 / 800 binds, 1.5 / 0.1 of them of the pipeline that is bound already. Nearly all come from other shaders.
- **Vertex layouts:** 1,211 / 808 commands, of which only 590 / 670 changed anything. They were a quarter of the bytes in the command stream.
- **Dynamically indexed constants** are 480 / 420 of the uploads, but 95 % of the 1.9 / 1.8 MB: each had all 256 constants.
- **Submissions:** 14.2 / 16.2. About 8 of them split a render pass, which then had to be begun again: that many passes are gone now.

**Why there were that many submissions.** Nothing waits for one: the game has no readbacks, no locks of buffers in use, and its only query is answered at once.

| Cause | Fight | Fleet | Needed? |
| --- | --- | --- | --- |
| A chunk of the command stream was full (16 KiB), 6 chunks since the last submission, or 3 if a render target had changed too early | 7.9 | 7.6 | **No.** Only says that there are commands, usually between two draws of a pass. The GPU is idle, so the heuristic always said yes |
| Another first render target, from 3 chunks on | 3.0 | 5.8 | Not by anybody waiting, but it is the right place: it starts the GPU early and splits nothing |
| `EndScene` | 1.2 | 0.8 | The same |
| `Present`: the rest of the frame, then the copy to the window | 2 | 2 | Yes. The two could be one if the image of the swap chain were acquired first |
| Uploads of textures and buffers, another depth buffer | 0 | 0.1 | No |

The idle GPU does inflate the count, in the game as well as in a replay, as long as the processor is the limit: with two submissions pending, the old rule would have waited for up to 20 chunks. The new rule does not depend on it.

**After**, counted with everything in place, fight and fleet: submissions 14.2 to **6.2** and 16.2 to **7.9**, render passes 25 to 17 and 46 to 38, command buffers begun 39 to 11 and 46 to 15, chunks 61 to 23 and 62 to 26, commands for vertex layouts
1,211 to 607 and 808 to 700, bytes of vertex constants -58 % and -24 %. What is left is another render target (2.4 / 4.9), `EndScene` (1.8 / 1.0) and the present (2).

| µs per frame, one profile each, same quiet hour | Fight before | after | Fleet before | after |
| --- | --- | --- | --- | --- |
| **`swvk-cs`, all** | 1,996 | **1,473** | 2,376 | **1,890** |
| 1. Pipeline state and binding | 391 | 392 | 572 | 538 |
| of it the lookup of the variant | 18 | 16 | 53 | 20 |
| Commands that bind buffers and layouts | 113 | 46 | 150 | 99 |
| 3. Flushes with everything below | 356 | 110 | 318 | 109 |
| of it beginning command buffers | 186 | 47 | 152 | 45 |
| Render passes, barriers, resolves, clears | 386 | 158 | 455 | 264 |
| `swvk-submit` | 626 | 392 | 715 | 469 |
| `swvk-queue` | 229 | 126 | 267 | 165 |
| **Main thread, our DLL** | 615 | **583** | 805 | **692** |
| 2. `updateShaderConstants` | 117 | 79 | 121 | 117 |
| 2. `SetStreamSource` and `SetIndices` | 107 | 103 | 111 | 86 |
| `bindInputLayout` | 33 | 11 | 24 | 15 |
| Handing chunks to `swvk-cs` | 54 | 26 | 53 | 31 |

- The machine was slower than in yesterday's runs (`d3dretrace` itself took 15 % longer), so only compare columns of this table. Shares of `swvk-cs` are known to about 1 to 2.5 points, single functions of the main thread to about 10 µs:
  the changes of `SetStreamSource` with `SetIndices` in the fight, and of target 1, are **within that error**.
- **Target 1 is not solved.** 80 % of it is `vkCmdBindPipeline` in the driver, about 0.45 µs each, and no bind is redundant. Only fewer changes of shaders would help, so sorting draws, which Direct3D 9 does not allow in general.
- **`vkBeginCommandBuffer`:** the driver often needs an exclusive lock there, for new memory. `vkQueuePresentKHR` holds it on `swvk-submit` for all of `NtDxgkSubmitPresentToHwQueue`, which takes 14 % of the time in the fight (2.8 ms per frame) and 8 %
  in the fleet. The thread spins, then sleeps: 709 samples of `swvk-cs` were in there, 231 since the next command buffer is begun before the present. A pool of its own for the second command buffer did not help.
- Tried and undone: that pool, and writing stencil with a first draw for the values 0 and 1 and a stencil test for the rest (445 instead of 320 µs, the driver does not reject the pixels early).

**Depth resolve on the GPU**, 3440x1440, 4x, time stamps around it, everything before it finished. The clock was at 0.9 to 1.0 GHz, because the GPU is mostly idle in a replay; at full speed all of it should take less than half. The three
resolves of color are the measure, since the clock differs between runs:

| Fleet, µs each | Depth | Color, same run | Ratio |
| --- | --- | --- | --- |
| Resolve attachment with sample 0, as before 2026-12-26 | 93 | 86 | 1.1 |
| One sample with a shader, until now | 319 | 83 | 3.8 |
| **Now** | **125** | 73 | 1.7 |

The fight has the same 123 Âµs. So the change of 2026-12-26 cost 0.23 ms per frame at that clock, and 0.03 ms of it is left. It was stencil: NVIDIA has no `VK_EXT_shader_stencil_export`, so the pass had nine full-screen draws, one for depth and one for each bit. Now it
has two. `stencil_bits_test` compares the bits with what the stencil test does to every value, `real_d3d9_resolve_test` resolves stencil after clears, masked writes, counting and a change of only the reference.

**Timing**, conditions of the gate met in all runs, "before" is a build that only lacks these changes, both DLLs in turn after one run each that does not count, world frames, lowest / median / highest:

| | Fleet, before (3) | Fleet, after (3) | Fight, before (6) | Fight, after (5 of 6) |
| --- | --- | --- | --- | --- |
| Frames per second | 42.9 / 43.0 / 43.1 | **43.9 / 43.9 / 44.0** | 59.0 / 59.4 / 59.8 | **60.9 / 61.6 / 61.7** |
| Median, ms | 20.4 / 20.4 / 20.5 | 19.9 / 19.9 / 19.9 | 16.0 / 16.1 / 16.2 | 15.4 / 15.5 / 15.7 |
| 1 % low | 19.0 / 19.1 / 19.1 | **20.5 / 20.6 / 20.7** | 36.8 / 37.5 / 38.5 | 33.4 / 37.7 / 38.8 |
| 0.1 % low | 16.3 / 16.5 / 17.5 | **17.7 / 17.8 / 17.9** | 30.4 / 32.0 / 33.1 | 29.8 / 31.4 / 32.7 |
| Worst, ms | 59.4 / 64.4 / 65.1 | **57.7 / 58.8 / 58.9** | 36.6 / 37.1 / 39.6 | 35.6 / 37.2 / 38.8 |
| Mean step from frame to frame, ms | **0.93 / 0.96 / 0.97** | 1.04 / 1.04 / 1.05 | **0.60 / 0.60 / 0.60** | 0.64 / 0.65 / 0.66 |
| `swvk-cs`, Âµs per frame, medians | 2,171 | **1,741** (-20 %) | 1,868 | **1,381** (-26 %) |
| `swvk-submit` | 611 | 436 | 548 | 368 |
| `swvk-queue` | 224 | 138 | 195 | 111 |
| Main thread with `d3dretrace` | 22,888 | 22,511 | 16,635 | 16,071 |

- **2 % more frames per second in the fleet and 3 to 4 % in the fight**, without overlap. The fleet has 8 % better lows, the fight has the same ones.
- The main thread gains more than our DLL does there (0.4 and 0.6 ms against 0.03 and 0.11). The rest is time of `d3dretrace` itself, probably because the other threads disturb it less. So how much of it the game would see is open.
- **One run of the fight is left out and not explained:** from about frame 2000 to its end, every frame took 1.4 times as long (45.6 frames per second). The time is in the main thread; `swvk-cs` needed the same as always, no other program did anything, and the
  conditions were met. Three more runs of each DLL did not show it again, and neither did any run of the old one. Yesterday one of three runs of DXVK in the fight was 1.15 times as long as the others.
- **The step from one frame to the next is 0.05 to 0.08 ms larger than before**, in every run and all over the capture. The cause was not found. It is not the size of the chunks: with 16 KiB it was 0.99 and 1.04 in the fleet.
- Size of the chunks alone, fleet, two runs each: 32 KiB instead of 16 saves 172 Âµs on `swvk-cs` and 59 Âµs on `swvk-submit`.

**Not built, for the owner:**

1. **Merging draws across buffers** (73.6 % of the draws could be saved). Vertex shaders would read the vertices themselves, from addresses in the array of constants indexed by draw number; buffers of the game would come from one large
   `VkBuffer` for the indices. Expected on `swvk-cs`: at most the draw calls, push data and buffer bindings of the draws saved, calculated about 0.38 of 0.52 ms in the fight, a quarter of the thread. In the main thread nothing or a loss, since the constants and the calls stay.
   Cost: a change of the translation of `dcl` for every vertex format (seven or more, each with conversions), another cache of all shaders, `MultiDrawIndirect` with a parameter buffer, and more work on the GPU for each vertex. Weeks, and a risk for the pictures. **Not
   worth it while `swvk-cs` is idle for 90 % of the frame:** it does not limit the frame rate.
2. **(Built since, see "Frame pacing".)** **One submission for the end of the frame** instead of two: acquire the image first. Saves one submission of 6 to 8. Needs a look at what happens while the acquire waits.
3. **What limits the game's own thread** is what counts for the frame rate, and our DLL is 3 % of it in a replay. The largest parts left are 0.08 to 0.12 ms for writing constants and about 0.1 ms for binding buffers, both mostly cache misses on objects of the game.
   Nothing structural was found there.

**Not done:** a count of submissions in the real game; the depth resolve at full clock; Microsoft's DLL and DXVK again. `tools/port/d3d9` (comparisons with upstream) was
not run: `diff_state` and `diff_texture` have the new parameter of `resolveImage`, but will report the missing vertex layouts, the fewer constants and the other flushes as differences. Raw data: `build-cpu-rel/timing`, which git ignores.

### Memory (2026-12-27)

RTX 4080, driver 621.47, Release builds, `measure_replay.py --memory 20`. Video memory and private bytes are those of the process, median from frame 1500 on / peak, in MiB. "Before" was measured again on the same
night and is a little higher than in "Benchmark captures".

| | Fleet, before | **now** | Microsoft's | Fight, before | **now** |
| --- | --- | --- | --- | --- | --- |
| Video memory | 1,733 / 1,989 | **1,530 / 1,722** | 1,274 / 1,566 | 1,717 / 1,717 | **1,402 / 1,466** |
| Shared (system memory of the GPU) | 342 / 342 | **202 / 218** | 59 / 63 | 344 / 344 | **188 / 220** |
| Private bytes | 3,057 / 3,321 | **2,443 / 2,642** | 2,058 / 2,298 | 3,064 / 3,074 | **2,318 / 2,388** |

**The report:** `SWVK_MEMORY_REPORT=<seconds>` writes one to the log this often (`SwvkMemoryAllocator::logMemoryReport`, `<swtor-vk/memory_report.hxx>`): the process, each heap with what is outside of the allocator, each memory type with its
chunks by size, and what the memory is for. The kinds are counted when memory is allocated and freed, with the lock that is held there anyway. Without the variable, that and one comparison in the clean-up task are all it costs.

**Where the memory is**, fleet. The old DLL has no report, so its column at frame 1500 is a build that only had the report; its end is from the statistics of the evening before:

| MiB | Frame 1500, before | Frame 1500, now | End (peak), before | End (peak), now |
| --- | --- | --- | --- | --- |
| Compressed textures | 714 | 714 | | 947 |
| Other textures | 19 | 19 | | 19 |
| Render targets; depth buffers | 281; 225 | 281; 225 | | 281; 225 |
| Vertex and index buffers | 56 | 56 | | 89 |
| Constant buffers; descriptors | 3; 8 | 4; 8 | | 4; 8 |
| **All of these** | 1,307 | 1,309 | 1,572 | 1,573 |
| **Unused in chunks and pages** | **247** | 53 | **238** | 46 |
| **Outside of the allocator** (driver, swap chain) | **179** | 103 | 161 to 179 | 104 |
| System memory: copies of textures | 92 | 92 | | 92 |
| System memory: copies of buffers | 49 | 0 | 82 | 1 |
| System memory: uploads | 7 | 8 | 7 | 8 |
| **System memory: unused** | **135** | 60 | **103** | 44 |

**Private bytes** (`VirtualQueryEx` on the running process, frame 1500 and later): 1,834 of 3,055 MiB were write-combined pages, which grow and shrink with video memory. With Microsoft's DLL it is the same, 1,504 of 2,018. So **video memory is paid for a second time
in private bytes**, and saving it saves both. Of the rest, `d3dretrace` itself has about 450 in both cases. Ours had two more parts: 250 in chunks of system memory, and **one heap of 580 MiB of the driver, most of it for pipelines**. With `swvk.trackPipelineLifetime` it has 307.

**What each change saves**, from runs with one of them turned off, median / peak (before buffers below 4 KiB kept their copies, which is 1 MiB):

| Change | Video | Private | Option |
| --- | --- | --- | --- |
| Pages of 16 instead of 64 KiB; chunks of at most 64 instead of 256 MiB, mapped 16 instead of 64 | 144 / 208 | about 275 / 292 | none |
| Libraries that nothing was drawn with are not kept | 59 / 59 | 308 / 291 | `swvk.keepUnusedLibraries`, default `False` |
| No copies of static buffers | 0 | 37 / 85, all of it shared memory | `d3d9.releaseBufferCopies`, default `True` |

- **Pages and chunks.** Of the 247 MiB, 172 were free parts of chunks. About 70 were rounding: 3,600 textures of mostly 20 to 90 KiB in pages of 64 KiB. Nothing the application can see changes, so there is no option.
- **Libraries.** The game creates 1,927 shaders and draws with 170. Each of them still gets its library in advance, so that the driver's cache (`SwvkDriverCache`) has it, but the object is destroyed at once unless somebody waits for it. The first draw with a new state creates it again from
  that cache, and then it stays. Without a cache (`SWVK_SHADER_CACHE=0`), all are kept, because the driver might have to compile them again.
- **Static buffers.** The copy that the game writes to now only exists during the lock. Another lock without `D3DLOCK_DISCARD` reads the contents back, waits for the GPU for that, and keeps the copy from then on, so it happens once for each buffer. An application that writes to a
  buffer after `Unlock` needs the option turned off.
  - **"Each is locked once" (`docs/SWTOR_API_TRACE.md`, from the first capture) is not true for the fight:** in frame 772, the first of the world, 429 vertex buffers of 16 bytes are locked twice. The first version read all of them back, 0.1 ms each: the frame took 73 to 78 instead of 31 ms in every run.
  - So buffers below 4 KiB keep their copy, and after 16 buffers were read back, the device releases no more copies. The frame takes 30 ms again. The fleet reads nothing back.
- **Eviction** (only with a full budget) still deals with upstream's amounts, up to 256 MiB (`getEvictionSize`), and not with the size of the smaller chunks: what it keeps free, how much it looks at in one pass, and the largest resource it moves. Checked with the fake driver only.
- An image is now destroyed before the chunk it was in is freed. Upstream does it the other way around, which Vulkan allows.

**Behavior and time.** All 16 frames of the pair have the same pixels as with the DLL from before. World of the fleet, old and new in turn, conditions of the gate met unless noted:

| | Median, ms | Worst, ms | Frames above 33 ms |
| --- | --- | --- | --- |
| Before (3) | 19.9 / 19.9 / 20.1 | 57.8 / 60.4 / 63.9 | 402 / 425 / 463 |
| First version of these changes (2) | 19.6 / 20.1 | 60.3 / 62.3 | 392 / 427 |
| The same without a list of known pipelines from earlier sessions, libraries kept (2) | 20.0 / 20.2 | 60.0 / 63.2 | 430 / 432 |
| And libraries not kept (2) | 19.7 / 19.9 | 60.5 / 64.2 | 407 / 430 |
| Later the same day: before (3) | 19.7 / 20.2 / 20.5 | 58.7 / 59.7 / 60.2 | 402 / 431 / 445 |
| **Final DLL (3)** | 19.5 / 19.8 / 19.9 | 54.9 / 56.4 / 57.2 | 403 / 422 / 423 |

- No loss can be shown. The final DLL also has the work on frame pacing of that night, so its slightly better worst frame does not belong to these changes. A third run of the first version had 5 cores of other work next to it (134 ms, 826 frames) and does not count, and neither does one of the runs without libraries, strictly:
  another replay started right after it.
- The rows without the list are there because known pipelines need no library: without it, most of the 499 pipelines of the fleet are linked, and their libraries created again. How long a single library takes was not measured; the workers need 2.1 s for 1,927 libraries and 580 pipelines with warm caches, so about 1 ms.
- Fight, one run of each: worst frame of the world 37.5 before and 29.3 ms now, 4 and 0 frames above 33 ms. Its first frame of the world is described above ("Static buffers").

**Decided against:**

- **Managed textures:** the game has none (`docs/SWTOR_API_TRACE.md`), so nothing was done for them.
- **Copies of textures** (92 MiB in 115 copies; which textures they belong to was not listed, probably the dynamic ones of the interface): the game locks parts of dynamic textures with flags 0, 675 times in the first capture. Without the copy, such a lock waits for the GPU in the middle of the game. Not video memory.
- **`swvk.trackPipelineLifetime`** saves about as much (private 2,703 instead of 3,029 at frame 1500), but destroys and links pipelines again whenever they are not in use.
- **More defragmentation:** 12 MiB are free in the 64 MiB chunks at the end. There is nothing left to gain.
- **Bytecode and SPIR-V:** small. The cache file with the SPIR-V of all shaders has 28 MB and stays on disk. The shader objects keep the bytecode, which `GetFunction` has to return. Its size was not measured.

**Not built, the largest lead: 128 MiB of video memory** for the `R32F` half of the shadow map, 8192x4096. No draw of this game writes to it (color writes are 0) and nothing samples it (`docs/SWTOR_API_TRACE.md`). Microsoft's DLL most likely allocates it, too. The image could be created when something first writes to or reads from it, and a clear
be remembered until then. Every user of `D3D9CommonTexture::getImage()` has to cope with that.

**What is left of the difference to Microsoft's** at the peak is 156 MiB of video memory: 45 unused, and 104 outside of the allocator, which has the swap chain in it. What Microsoft's has there is unknown. In the fight, ours now has less video memory than before by 315 at the median; Microsoft's was not measured there.

**Not verified:** the real game; other graphics cards, where images can need other alignments; the time for the first draws on a cold start with these defaults; a session of hours. Raw data: `build-mem-rel/timing`, which git ignores.

### Frame pacing (2026-12-27, 03:30 to 06:40)

The three things that "CPU targets" left open: the larger step from frame to frame, the two submissions at present, the slow run. **Pictures:** all 16 frames of the pair have the same pixels as with the DLL from before (`replay_trace.py --reference-dll`). **Validation:** one replay of the first capture with synchronization validation, nothing but the known message.

**The step was not jitter but the same frames in every run.** Half of all steps were as before; a few frames of 2 to 4 ms more made the difference (fleet 1155, 1777, 2343, 2744; fight 1069, 1355, 1838). In them the main thread is **blocked in NVIDIA's
driver**, not in our DLL: the game creates a texture 0.1 to 0.3 ms after a present, and `vkBindImageMemory` needs a lock that `vkQueuePresentKHR` holds on `swvk-submit`. All 265 waits above 0.3 ms in one run of the fleet end with a present.

| Driver call, fleet, median | Alone | During a present |
| --- | --- | --- |
| `vkBindImageMemory` | 0.2 µs | **1,539 µs**, up to 4,149 |
| `vkCreateImage`, `vkGetImageMemoryRequirements2`, `vkDestroyImage` | 0.1 to 2 µs | 0.1 to 3 µs (15 of 74 `vkDestroyImage` above 300) |

- A present takes 1.7 ms, and 0.6 to 0.7 of it is waiting for the GPU to finish the frame. With fewer early submissions the GPU finishes later, the present takes longer (the image is out 1.8 instead of 1.2 ms after the end of the frame), and so does the
  wait of the main thread. So the hypothesis was half right: the later start of the GPU is the cause, but through the lock.
- **Fix:** the submission thread holds a present back until the GPU is done, or until anything else is queued, so that the GPU never runs dry (`m_is_present_held` in `queue.cxx`). The remaining 1.0 ms of a present is still locked.
- **Cost:** the image is out 0.1 ms later (1.93 instead of 1.83 ms in the fleet, 2.41 instead of 2.30 in the fight).

Release builds of one tree that differ only in this, both DLLs in turn, conditions met in all runs, four runs each, world frames, median (lowest to highest):

| | Fleet, before | Fleet, after | Fight, before | Fight, after |
| --- | --- | --- | --- | --- |
| **Mean step, ms** | 1.26 (1.19 to 1.35) | **1.01** (0.94 to 1.35) | 0.76 (0.73 to 0.78) | **0.62** (0.60 to 0.74) |
| Steps above 2 ms | 516 (492 to 573) | **348** (301 to 512) | 493 (474 to 537) | **301** (289 to 412) |
| Frames blocked for more than 0.3 ms | 261 | **53** | 150 | **14** |
| Creating images and buffers, main thread, µs per frame | 148 | **16** | 55 | **3** |
| 1 % low | 20.0 (19.3 to 20.8) | 18.4 (14.7 to 20.2) | 34.3 (32.8 to 36.8) | **36.8** (35.3 to 38.6) |
| 0.1 % low | 17.5 (17.2 to 18.0) | 15.6 (12.4 to 17.1) | 28.6 (25.5 to 31.1) | **31.2** (30.1 to 33.1) |
| Worst, ms | 58.8 (57.3 to 62.5) | 65.1 (59.8 to 84.6) | 39.1 (36.3 to 41.5) | **36.1** (34.8 to 36.6) |
| Frames per second | 43.7 | 44.0 | 60.8 | 60.8 |
| `swvk-cs` / `-submit` / `-queue`, µs per frame | 1,763 / 453 / 156 | 1,720 / 430 / 133 | 1,390 / 374 / 128 | 1,402 / 366 / 113 |
| *Of the median of each frame:* step, ms | 0.96 | **0.76** | 0.54 | **0.44** |
| *the same:* 1 % low, 0.1 % low, worst | 20.8, 17.9, 58.1 | 19.7, 17.6, 57.9 | 39.0, 32.0, 36.7 | 40.6, 34.3, 36.1 |

- **The lows of the fleet are not better, and were worse in this series.** Two of the four runs "after" had an episode of the slow mode below in the heaviest scene (frames 3460 to 3703). Four more runs of the same DLL, later and with less going on: mean step
  0.87 (0.84 to 0.92), of the medians 0.69, lows 21.0 and 18.5, worst 56.1. There was no "before" in that series, so an improvement of the lows in the fleet is **not shown**, and neither is a loss.
- Against the DLL from before last night (fleet, two runs each, another series): 1.12 (1.10 to 1.13), last night's 1.21 (1.15 to 1.27), with the held present 1.02 (1.01 to 1.03).
- The steps of this night are larger than those in "CPU targets" for the same DLL, because more was going on on the machine. Only compare within a series.

**When to submit**, all with the held present, fleet, four runs each. The rule stays as it is:

| | Step, ms | Of the medians | `swvk-submit`, µs | Image out after the frame, ms | Blocked frames |
| --- | --- | --- | --- | --- | --- |
| **Another target or `EndScene`, from 3 chunks on (as is)** | 1.01 / 0.87 | 0.76 / 0.69 | 430 / 415 | 1.93 | 53 |
| Upstream's rule, also at every full chunk | 1.06 | 0.79 | 496 | **1.33** | 93 |
| Another target, from 2 chunks on | 0.85 | 0.63 | 474 | 1.91 | 53 |
| Another target, from 1 chunk on | 1.04 | 0.75 | **1,577** | 1.83 | 49 |

First and second number: the series with the second row, and the one with the last two. Between the first three the ranges of the step overlap. Upstream's rule gets the image out 0.6 ms earlier, for render passes that are split and 66 µs more on `swvk-submit`. That would be the
choice if latency mattered more than work.

**One submission at present:** built. If the presenter has an image and there is no vertical synchronization, the image is acquired first, and the copy to it goes into the last submission of the frame. The semaphore of the image covers a whole
submission, so with vertical synchronization it would hold back the frame, and there it stays two. Saves about 20 to 40 µs per frame on `swvk-submit` and `swvk-queue` together, nothing on the main thread, and changes neither pacing nor latency measurably (one run against two of the held
present alone: 1.05 and 1.02 ms, presented after 1.93 and 1.94 ms).

**The slow run.** Not reproduced as a whole in 10 replays of the fight up to frame 2700 with stacks. What is known:

- In that run, frames took 1.33 to 1.6 times as long from one frame to the next (2082), and the main thread **used all of it as processor time**: 21.7 instead of 16.2 ms. So it did not wait. That rules out the limit of queued chunks, waits for `swvk-cs` or the GPU,
  upload memory that is waited for, mutexes, a lowered priority and the resolution of timers. Priorities are also only lowered in threads that are marked as background, and are restored by a destructor.
- **Short episodes of the same kind are common**, 15 to 300 frames at up to 1.4 times the time, with every DLL, also the one from before these changes. In them, a fixed amount of arithmetic takes as long as ever (4.6 µs), so it is not the clock. `swvk-cs` costs the same, there are no
  page faults, and our draws get slower by the same factor as everything else (304 instead of 224 µs with frames at 1.40), so it is **not a slower path in our DLL**. In most of the longer ones, a list of 4 MiB in memory takes 1.4 to 4 times as long to walk: it is no longer in the cache.
- In 26 slow frames with stacks, the time goes to `RtlFreeHeap`, `RtlSizeHeap` and `d3dretrace` itself, which is limited by cache misses. A second replay on the machine gives the same signature: main thread 1.4 times slower, `swvk-cs` unchanged.
- **Most likely, then: something else on the machine that fills the shared third-level cache.** Windows' search indexer was at work in some episodes, but in others no process used more than 0.1 cores, so what it is remains **open**. That the whole slow run had this cause is an
  inference from the same signature; it had no probes.

**The stall of 1,060 ms** did not come back in 70 replays of this night (some of them on a busy machine), and nothing new is known about it. The longest frame was one of 154 ms in the first replay with empty caches, and the new line in the log named its cause: the CS thread waited for shaders.

**Counters that stay** (`<swtor-vk/frame_log.hxx>`, two system calls and a few additions per frame):

- Always: a line in the log for each frame above 100 ms (at most 100), with the share of processor time of the thread that presents, its waits by cause, the chunks that `swvk-cs` is behind and its wait for shaders; and one line with the sums when the device is destroyed.
  `d3dretrace` ends without destroying it. A stall like the one above now says where it was.
- `SWVK_FRAME_LOG=<file>`: every frame, tab-separated. Also when `swvk-cs`, the present and the GPU were done, why commands were submitted, the longest wait, and in every eighth frame the time in indexed draws, the two probes (`clock`, `cache`), kernel time and page faults.
  To tell the causes apart: `clock` up means a slower processor, `cache` up means memory, `draws` up alone means us, `page_faults` the system, and a low `cycles` against `wall_cycles` means waiting.

**Open then:** the remaining 1.0 ms of each present blocks textures that are created during it. Solved on 2026-12-29, see "Textures during a present". All of this is from replays in a hidden window;
in the visible window of `tools/demo/d3d9_window` a present took 0.1 ms, but with a trivial scene at 6,000 frames per second, where the GPU is never behind and runs at full clock. **So how much of this the real game gains is not known.** The part that waits for the GPU
should be there too; `SWVK_FRAME_LOG` in the game would show it (`presented` minus `executed`, and `wait_creation`).

Raw data and scripts: `build-pace-rel/timing` (`bench.py` runs any number of DLLs in turn, `cmp.py`, `med.py`, `ev.py`, `seg.py` and `slowstacks.py` evaluate), which git ignores.

### Frame-time diagnostics

Finds out whose fault a hitch is: a single frame of 20 to 50 ms among frames of 6. `<swtor-vk/frame_diagnostics.hxx>` records, `<d3d9/timed_device.hxx>` measures the calls, and
`tools/swtor/analyze_hitches.py` says in plain language what the file shows. Nothing is recorded or written unless `SWVK_HITCH_LOG` is set.

| Variable | Meaning |
| --- | --- |
| `SWVK_HITCH_LOG` | File for the records. The switch for everything here. New sessions are added at the end of the file. |
| `SWVK_HITCH_KEY` | Key of the marker: `pause` (default), `scroll`, `insert`, `f1` to `f24`, `none`, or a virtual key code such as `0x13` |
| `SWVK_HITCH_MIN_MS` | Shortest hitch in milliseconds, 20 by default |
| `SWVK_HITCH_FACTOR` | Shortest hitch, relative to the median of the 120 frames before, 2.5 by default |

**How to use it in the game**

1. Set `SWVK_HITCH_LOG`, for example to `C:\swvk-logs\hitches.jsonl` (the folder has to exist), and start the game from the same place, so that it gets the variable.
2. Play. Press **Pause** right after a hitch that you feel. It is not known whether the game uses this key for anything. If it does, or the keyboard has none, set `SWVK_HITCH_KEY`, for example to `f11`
   (one that is not bound in the game's own list of keys).
3. `python -I tools/swtor/analyze_hitches.py C:\swvk-logs\hitches.jsonl`. `--list 30` describes more hitches one by one, `--session 2` or `--session all` takes other sessions of the file, and
   `--frame-log <file>` adds the totals of a `SWVK_FRAME_LOG` of the same session.

**A hitch** is a frame that takes at least `SWVK_HITCH_MIN_MS` and at least `SWVK_HITCH_FACTOR` times the median of the 120 frames before it. The first 120 frames have no median and are never hitches.
A frame goes from one Present to the next, exactly as in `SWVK_FRAME_LOG`, and has the same number.

**What is kept:** the last 600 frames in memory. A hitch writes itself and the 10 frames before and after it. The marker writes all that is in memory, and the next 60 frames. Apart from that there is one line per minute.
The file does not grow beyond 512 MiB per session.

**How it works**

- With the switch, the application gets a `D3D9TimedDevice` wherever it would get the device. It forwards each of the 131 methods and measures them with the processor's time stamp counter. `D3D9DeviceEx` itself stays
  `final` and does not know about it. **Without the switch the object does not exist**, so a call to the device has no check at all.
- Other objects do have one check of a pointer in each call that is measured: locks of buffers and textures, `GetDC`, queries, state blocks, `Present` of a swap chain, and the last `Release` of an object.
- Calls within a call belong to the outer one. Only the thread that presents is measured, calls of other threads are counted. Objects, uploads and memory are recorded on every thread.
- The threads that a frame waits for only fill memory. A thread of its own, `swvk-hitches`, with the lowest priority, looks for hitches ten times a second and writes.
- The key is asked for with `GetAsyncKeyState` once per Present, and only counts while a window of the game has the focus. There are no hooks, and nothing is done to the input.

**The file** has one JSON object per line. `type` is one of these:

- `start`: `clock` (date and time), `device` and `driver` (graphics card), the limits, and `kinds`, the kind of each call.
- `frame`: see below.
- `marker`: `frame`, `t` and `clock` of a press of the key.
- `summary`: once per minute and at the end: `seconds`, `frames`, `hitches`, `p50`, `p95`, `p99`, `p999` and `max` of the frame times in milliseconds. `timer_period` is what `NtQueryTimerResolution` says,
  **for all of Windows**, and `shortest_wait` how long a `Sleep(1)` in this process really took (median of 5). Only the second one tells what the game gets: a program that had not asked for a fine timer was told 1.0 ms and slept for 13.
- `stall`: a thread that was away for 8 ms or more, see "Who the thread waited for".
- `modules`: name and size in memory of every module of the process, without folders. Once, before the first stall. Modules that are loaded later come in another such line after the summary of the minute.

| Field of a frame | Meaning. Times are in milliseconds, unless something else is said. |
| --- | --- |
| `frame`, `t` | Number, and its end in seconds since the first one |
| `ms`, `median` | Its time, and the median of the 120 before |
| `hitch`, `marker` | Only there if true |
| `dll`, `game` | Time inside of our DLL and outside of it, on the thread that presents |
| `running` | Processor time of that thread. The rest of `ms` it was waiting, or Windows ran something else. |
| `calls` | Number and time of every method that was called. A Present that began in the frame before has time here, but does not count. |
| `waits` | Number and time of our own waits by cause, as in `SWVK_FRAME_LOG`. They are part of `calls`. |
| `gaps` | The two longest times between two calls: `ms`, `at` (since the begin of the frame), and the calls `after` and `before` which it was |
| `longest_call` | Name, time and begin of the longest single call |
| `upload_buffer`, `upload_texture` | Bytes copied for the GPU |
| `sums` | For each kind of event: number, bytes, time |
| `events` | The first 128 of them: `what`, `at`, `ms`, `bytes`, `thread` (`game` is the one that presents), and `text`: size, levels and format of a texture, names of the shaders of a pipeline (hashes) |
| `page_faults` | Of the whole process |
| `other_thread_calls` | Calls to the device and its objects from other threads, also those within a call |
| `other_calls` | The same by thread and method: `thread` (number, as in `threads` of a stall), `name`, `count`, `ms`, and `at` and `until`, the begin of the first and the end of the last one since the begin of the frame |
| `processor`, `backlog` | Logical processor at the end; chunks that `swvk-cs` had not executed |
| `executed`, `presented`, `completed` | When `swvk-cs`, the present and the GPU were done, since the end of the frame. Missing if the GPU never got it. |
| `shader_wait` | Time that `swvk-cs` waited for shaders |
| `present_held`, `present_call`, `present_fence`, `present_acquire` | Parts of the time between `executed` and `presented`: our own wait until the GPU is done with the frame, `vkQueuePresentKHR`, the fence of an earlier present, `vkAcquireNextImageKHR` |

Events: `texture`, `target` (render targets and depth buffers), `surface`, `buffer`, `shader`, `pipeline_link` (quick), `pipeline_wait` (a draw had to wait for a compiler), `memory` and `memory_free` (the driver was
asked for a block of memory, or got it back), `reset`, `swapchain`, `dlaa_model`, `dlaa_history`. Events of `swvk-cs` belong to the frame that the game was working on at that time, which is a later one than theirs.

**Who the thread waited for** (`<swtor-vk/stall_sampler.hxx>`, 2026-12-29). A thread `swvk-stalls` looks every 2 ms whether the thread of the game has been between two calls, or `swvk-submit` in a present, for more than 8 ms.
If so, it stops that thread for some microseconds, copies its registers and at most 256 KiB of its stack, lets it go on, and reads the return addresses from the copy. While the thread is stopped, nothing is allocated and no lock
is taken, so it cannot matter what the thread holds. It looks up to 4 times, 7 ms apart. Windows copies the stack (`ReadProcessMemory`), so an address that is not valid cannot raise an exception meanwhile.

**What the others do meanwhile** (since 2026-12-31). The thread of the game often waits for a worker of the game. So during its stalls, `swvk-stalls` asks every 2 ms which threads ran for at least a tenth of the time since the look before, and looks
at the stacks of the two busiest in the same way. Above 64 ms the looks get rarer, one per 1/32 of the time so far. Our own threads are never stopped for this: every thread whose name begins with `swvk-`, and the one that writes the file by its number as well.

| Field of a stall | Meaning |
| --- | --- |
| `where`, `frame`, `t`, `ms` | `game` or `present`, the frame, the end of the stall on the clock of the frames, and its length (1 ms too long at most) |
| `seen` | The part after the first look. The counters below are about that part. |
| `samples` | `at`, `state` (5: it waits, 2: it runs, 1, 3 and 7: it could run and has no processor), `reason` (`KWAIT_REASON` of Windows) and `stack`, module and offset, the innermost function first |
| `workers` | Only with `game`: the looks at other threads: `at`, `thread`, `ran` (its processor time since the look before), `span` (the time since then), `state`, `reason`, and `stack`, at most 24 functions. **These are the begins of the functions**, from the unwind tables in memory, not the places in them, so that looks can be added up |
| `threads` | The 8 threads of the process that ran most: `name`, `start` (module and offset of their first function), `ms` of processor time |
| `process`, `others` | Processor time of the whole process, and of all other programs and Windows together (in version 2 of the file: what was neither idle nor ours) |
| `reads`, `read_bytes`, `page_faults`, `hard_faults` | Of the process. Hard faults are those for which Windows had to read from the disk. In version 2 that is an upper limit, since only the pages read for all programs are counted: 0 means none, more may be another program. |
| `modules` | Size of each module in the stacks. The tool only names functions of Windows if the DLL on the disk still has this size. |

The tool says for each hitch what the thread waited for, from the innermost function of Windows (`NtDelayExecution`: a sleep; `NtWaitForSingleObject`: an event, and so on), and which functions of the game called it. For the workers it
gives the share of each module, the functions that the processor was in, those that were on the stack most, and whether our DLL or D3DX was on it. A look counts as much as the thread ran since the one before. Functions of Windows and D3DX have
names if they are exported; "somewhere after" names the exported one before, which may have nothing to do with it. Those of the game only have offsets. It cannot say who
signaled an event. For that, Windows' own tracing is needed, as an administrator: `wpr -start GeneralProfile -start CPU -filemode`, play until a hitch, `wpr -stop C:\swvk-logs\hitch.etl`, then in Windows Performance Analyzer
"CPU Usage (Precise)", the thread that presents, column "Readying Thread". **Such a file names every program and file in use, so it must not be shared.** This recipe was not tried.

**Privacy:** the file names the graphics card, the driver, and the date and time, and in stalls the modules (without paths) and threads of the game. It has no names of users or characters, no titles of windows, no other programs, no paths and no keys. Of the marker, it only has the time. No shader code or
picture is written, only hashes and sizes.

**What it cannot tell**

- Which thread ended a wait of the game. It shows in which function the thread waited, and who was busy meanwhile.
- Calls to `IDirect3D9` (the interface that lists the graphics cards and display modes), simple getters of textures and buffers, and `AddRef` and `Release` that do not destroy anything count as time of the game.
- `running` is only known for the whole frame. The tool infers from it whether a gap was a wait.
- A hitch on the display with even times between the Presents. If the marker shows no late frame, that is a hint.

**Overhead** (2026-12-29, RTX 4080, Release, `apitrace/swtor.Korriban.Fight.trace`, frames 2000 to 6000, 8 rounds of the three variants in changing order, one that did not count before them; lowest / median / highest of
the 8 runs). "Before" is the DLL from the tree without the diagnostics:

| | Before | Switch off | Switch on |
| --- | --- | --- | --- |
| Mean frame, ms | 14.90 / 14.99 / 15.21 | 14.66 / 15.07 / 15.27 | 14.95 / 15.19 / 15.67 |
| Processor time of the thread that presents, ms per frame | 14.80 / 14.90 / 15.10 | 14.58 / 14.97 / 15.16 | 14.86 / 15.10 / 15.57 |
| 99 % of the frames below, ms | 21.5 / 21.7 / 22.5 | 21.1 / 21.7 / 22.1 | 21.6 / 22.2 / 23.2 |

- **Off: no difference was found.** Compared within each round, the mean frame changes by -0.05 ms, with a standard error of 0.08.
- **On: about 0.25 ms per frame**, with a standard error of 0.15 (median of the rounds 0.16). Per call that is in the order of 15 ns. The 99 % value rises by about 0.6 ms (0.2).
- Nearly all of a replay's frame is `d3dretrace`, so these are costs in milliseconds, not in percent of the game's frame.

**With `swvk-stalls`** (2026-12-29, 23:27 to 00:14, same frames, 6 rounds of the four variants in changing order after one that did not count, the game was closed; lowest / median / highest). "Before" is the DLL without it:

| | Before, off | Now, off | Before, on | Now, on |
| --- | --- | --- | --- | --- |
| Mean frame, ms | 14.90 / 15.02 / 15.24 | 14.87 / 15.10 / 16.11 | 15.05 / 15.15 / 15.61 | 15.00 / 15.43 / 17.02 |
| 99 % of the frames below, ms | 21.5 / 21.7 / 21.9 | 21.6 / 21.7 / 23.2 | 21.6 / 22.0 / 22.6 | 21.9 / 22.4 / 24.9 |

- **Off: +0.22 ms with a standard error of 0.18, on: +0.42 with 0.33. Neither can be told from zero, and the runs were too uneven to exclude some tenths of a millisecond.** With the switch off, nothing is new but five reads of the clock per present, on `swvk-submit`.
- `swvk-stalls` itself needed 0.03 to 0.2 ms of processor time per stall in six of seven, and 2.9 ms in one. The thread of the game only stores two or three numbers per call.
- **One run had 14 late frames, up to 295 ms, and the recording said why:** in all seven stalls the thread was ready to run and got no processor, while other programs used 1,946 ms of processor time within 129 ms, 15 of the 16 processors. Windows Defender and
  another program were busy at that time. Without the record this would have looked like a fault of the measurement.

**The cheaper watcher** (2027-01-01, 00:23 to 01:15, frames 800 to 4499, 8 rounds of the four variants in changing order, the game was closed). In the game, the old `swvk-stalls` used 17 to 20 % of a processor during gaps. The cause was Windows' list of all
processes and threads (`NtQuerySystemInformation`), which it asked for at every look: 1.6 ms each, 5 ms on a busy machine. Now it asks only about this process: 0.12 ms for the list of 120 threads once per stall, and 0.03 ms for their processor time per look.

| | Before | Now |
| --- | --- | --- |
| `swvk-stalls` in the stalls of the replay, share of a processor | 21.1 % (13 stalls) | 1.5 % (9 stalls) |
| The same per stall, median and longest, ms | 3.48, 16.32 | 0.35, 0.48 |
| Mean frame with the switch off, ms, lowest / median / highest | 17.83 / 18.11 / 18.47 | 17.60 / 17.90 / 18.36 |
| Mean frame with the switch on, ms | 17.50 / 18.35 / 18.57 | 18.08 / 18.36 / 18.62 |

- Compared within each round, now against before: **off -0.22 ms (standard error 0.11), on +0.18 (0.17).** On against off: **+0.44 ms per frame (0.09)**, nearly all of it processor time of the thread that calls us, so it is the measuring of each call and not the watcher.
- **The machine was in use** (1 to 3 processors busy with other programs), so the frames are 3 ms longer than in the series above. Compare only within this table.
- The thread that replays is the busy one itself, so this says little about the looks at workers. A test program with 120 threads, one busy worker and waits of 33 ms had 14 looks at the worker per wait for 1.0 ms of processor time (2.7 %). The worker was not measurably slower (100.3 to 101.4 % of its speed without the looks).

**What the replay of the fight shows** (2026-12-29; three warm replays, two with empty caches, and one of each with `SWVK_HITCH_MIN_MS` and `SWVK_HITCH_FACTOR` at 0.0001, which writes every frame). A replay has no game logic, its
window is hidden and the GPU is far from busy, so it can only show what our DLL does to the thread that calls it:

- **No hitch in the world (from frame 1021 on) in any of the five.** All late frames, 63 to 69 per run, are in 3 s of loading. Our DLL had 6 to 7 % of that time, the rest was `d3dretrace`.
- Time in our DLL per frame of the world: median 0.54 ms, 99 % below 0.86 (empty caches: 1.00), **at most 1.7 ms (1.9)**. While loading: at most 5.6 ms (6.2), in frames that create 2,546 objects or 75 MB of textures.
- With empty caches, 10 pipelines were linked, 0.15 to 0.3 ms each, on `swvk-cs`. No draw waited for a compiler in either of the two replays that have every frame.
- **The longest single calls in the world are `CreateTexture`, up to 0.97 ms, and they wait for our own Present.** Of 108 images that took more than 0.3 ms to create (warm), 107 began before the present of the frame before
  had returned on `swvk-submit`, and 103 ended within 0.1 ms of that moment. This is the open point of "Frame pacing": the driver holds a lock in `vkQueuePresentKHR`. Here it costs less than 1 ms. **Fixed since**, see below.
  In a file from the game it would be `creation` in `waits`.
- Blocks of memory: 16 MiB of system memory take the driver 0.1 to 2.0 ms on the thread of the game, 64 MiB of video memory 0.2 to 1.05.
- Hitches caused by the measurement itself: `measure_replay.py` stops all threads for a moment at its `--marks`, 28 ms in one case. Use `--marks 0` to look for hitches.

#### Textures during a present

2026-12-29, RTX 4080, driver 621.47. **The wait is inside of the driver, not at a mutex of ours.** A program with two threads called the driver directly: one presented, the other made one kind of call over and over.
Time of a call that began during a present, median, where the GPU was busy for 25 ms and the present of a hidden window took 25.4 ms:

| Calls that waited until the present was through (about 25.2 ms) | Calls that did not wait (below 1 µs) |
| --- | --- |
| `vkBindImageMemory` (every format, tiling and flag that was tried), `vkDestroyImage`, `vkCreateImageView`, `vkDestroyImageView`, `vkCreateSampler`, `vkAllocateMemory`, `vkFreeMemory`, the first command buffer of a new pool | `vkCreateImage`, `vkGetImageMemoryRequirements`, `vkCreateBuffer`, `vkBindBufferMemory`, `vkMapMemory`, image descriptors for a heap, `vkGetSemaphoreCounterValue`, `vkBeginCommandBuffer` (rarely waits) |

Buffers of the game are parts of large ones, so creating one only waits if a new block of memory is needed. Pipelines were not measured.

- **How long a present takes depends on the window.** Hidden: until the GPU is done with everything in the queue, also with work that was submitted after the frame. Visible (640x360, without the focus, no vertical synchronization; whether other windows covered it was not checked):
  0.06 to 0.13 ms, also with a busy GPU, but single ones took 1 to 7 ms. With vertical synchronization a present and the next acquire took 5 ms together, and calls during that time did not wait.
  So **waits of tens of milliseconds were only seen with a hidden window.** For a window of the size of the screen, full screen, and the game itself, nothing is known.
- **There was a wait at a mutex of ours on top, found by reading:** the allocator destroyed images with its lock held. If `swvk-queue` did that during a present, every thread that needed memory waited too.
- **Fix:** what waits is not done during a present. See "Steadier frames" in `docs/PORT_HANDOFF.md`.

The same program with `SwvkDevice::createImage`, calls that began during a present, before and after (two runs of 3 s each, µs):

| Window, GPU, median present | Before: median, longest | After: median, longest |
| --- | --- | --- |
| Hidden, busy, 25.4 ms | 25,161 and 25,058; 25,502 and 25,577 | **0.5**; 22,665 and 23,326 (*) |
| Hidden, idle, 0.2 ms | 61; 1,166 and 1,191 | **0.6**; 21 and 11 |
| Visible, busy, 0.12 ms | 20 and 3; 1,072 and 792 | **0.7**; 5 and 10 |
| Visible, idle, 0.06 ms | 9; 7,325 and 310 | **0.6**; 91 and 1,751 (*) |

(*) 89 of 21,886 calls in the first row and one of 10,774 in the last took more than 0.2 ms. Most likely they needed a new block of memory, which still waits: the program creates about 100 textures per present, and none is freed before
the present is through. That was not traced. Releasing an image took 0.1 to 0.2 µs, at most 43.

Replay of the fight, Release, warm caches, every frame recorded, three runs each in the order before, after, after, before, before, after. World from frame 1021 on, 5,885 to 5,890 frames with 1,058 textures and surfaces:

| | Before | After |
| --- | --- | --- |
| **Textures that took more than 0.3 ms** | 10, 14, 12 | **0, 0, 0** |
| Longest, ms | 1.09, 0.91, 0.91 | 0.13, 0.13, 0.13 |
| Creating images and buffers, µs per frame | 2.1, 2.3, 2.1 | 0.8, 0.8, 0.8 |
| Our DLL per frame, 99.9 % below, ms | 1.44, 1.51, 1.43 | 1.02, 0.97, 1.08 |
| `swvk-cs` done after the end of the frame, median and 99 %, ms | 0.065, 0.16 | 0.065, 0.16 |
| Mean frame, ms | 15.29, 15.48, 15.39 | 15.41, 15.25, 15.53 |

The gain is **up to 1 ms in about 12 of 5,900 frames**. It does not explain a hitch of 20 ms or more, unless presents take that long in the game: `presented` minus `executed` in a file from the game says so.
All 8 compared frames of the fight have the same pixels with both DLLs, and a validated replay had nothing but the known message.

**What still waits:** the first use of such a texture, on `swvk-cs` instead of the thread of the game, as long as the present is not through (`swvk-cs` had that wait before, for views of render targets, samplers and command pools);
and new blocks of memory, on any thread.

#### The first sessions in the game

2026-12-29, 3440x1440, borderless, 180 Hz, driver 621.47. Two sessions with the recording, 5.4 minutes with DLAA and 3.8 without, and one of the stock game (Microsoft's D3D9, no DLL of ours), measured by the owner with CapFrameX.

**The gaps of about 33 ms are the game's own.** The stock game has the same: 109 hitches in 180 s, one every 1.7 s, against one every 1.8 and 2.4 s with our DLL. What they take on top of a usual frame clusters around 15 to 20 and 26 to 40 ms
in all three. The length of single gaps in our files repeats with a period of 15.3 to 15.8 ms (Rayleigh test, R = 0.26 with 226 and 116 gaps). That is the default clock of Windows, 15.625 ms. **But the ends of the gaps are not aligned
to a common clock** (mean cosine 0.0 over 1,632 and 684 pairs within 1.5 s; `Sleep` in a test program reached only 0.33 to 0.40, so this is a hint and no proof). So a rounded wait is likely, not certain. The stalls in the next file name it.

- **Most of them are not at the place of a frame rate limit.** One would wait at the same place in every frame. Of the gaps of 20 to 45 ms, 55 of 105 (without DLAA 31 of 59) are between `SetDepthStencilSurface` and `SetTransform`, 4.6 ms into the frame, a place
  that is among the two longest gaps in only 1 % of the calm frames. 25 (9) are right after Present, between `DestroyObject` and `CreateQuery`, where a limit could be. The tool shows the place for each cause.
- **Our DLL changes neither timer nor priorities of the game.** The only calls are `NtSetTimerResolution` in `Sleep`, which nothing but the frame rate limiter uses (it was off, and the line it logs is missing), and
  `SetThreadPriority` on threads of our own. `swtor.exe` contains the name `timeBeginPeriod`; whether it calls it is unknown, `shortest_wait` will tell.
- **Experiment: `swvk.timerPeriod = 1`** asks Windows for a clock of 1 ms (`timeBeginPeriod`) for as long as there is a device. **Off by default (0).** If the game's waits are rounded, they shrink. If they are what the game asks for, nothing changes.
  Cost: the processor wakes up more often and uses more power; not measured. Since Windows 10 2004 it only concerns the process that asks. Windows 11 does not guarantee it while the window is completely covered or minimized, so it holds for a game in
  front. To compare, look at `shortest_wait` and at the number of hitches.

**The waits for an image: not the pause before them, and not proven whose.** 25 of 179 hitches with DLAA, 2 of 95 without.

- The thread of the game waits for `swvk-submit`, which is not through with the present of the frame before. That time has four parts (`present_held` and so on), which these files do not have yet. **One of them is our own:** the present is held until
  the GPU is done with the frame, and the GPU waits for the display's image. So "the display system has no free image" was too definite, and the GPU may as well have been late.
- The frame before is calm in nearly all cases. There is no upload, no block of memory and no swap chain that would explain it, and the frame rate limiter, low latency and present timing are off (`Present timing disabled`; nothing calls `VK_NV_low_latency2`).
  Only 10 of 147 gaps of the game have such a present within half a second.
- **Something in our present sets the pace, in spite of `IMMEDIATE`:** over runs of 300 frames, presents come every 5.60 to 5.62 ms. The game's own limit is 180 frames per second (5.56 ms), but it is not what the thread waits for:
  in 90 % of the evenly paced frames (94 % without DLAA) it is idle in `image`, 2.3 ms in the median, and outside of our DLL for 0.02 ms. Which part of the present it is, the new fields will say. The driver has no frame limit and no forced
  synchronization in its profile, and shows Vulkan through DXGI. The stock game has 5.69 ms.
- **With DLAA it is more frequent, and probably not by chance:** 18 moments in 326 s against 3 in 230 s (p = 0.008, if they are independent). With DLAA the GPU was done more than 1 ms after the present in 37 % of the frames in the file, without in 1 %. So
  there is less time left for a delay on the GPU. That is a correlation. The two sessions were different scenes.

A test program (visible window of 640x360 on the 180 Hz display, 3 ms of work per frame, a pause of 33 ms every 0.7 or 1.5 s) **did not reproduce it:**

| Mode | Presents | Longer than 12 ms | Within 100 ms of a pause |
| --- | --- | --- | --- |
| `IMMEDIATE` and `MAILBOX`, with and without GPU work, 3 and 5 images, with and without present timing | 53,127 | 0 | 0 |
| `FIFO`, without GPU work | 36,271 | 1 (21.6 ms) | 0 |
| `FIFO`, with 45 large copies per frame (30 in the first run) | 17,944 | 3 (24.4, 13.2 and 12.5 ms), all in one of three runs | 0 |

The same with the held present of our DLL and at most 180 presents per second, on a display with 100 Hz (three runs of 45 s each, the game was closed):

| Mode | Presents | Our own wait for the GPU, median, longest | Longer than 12 ms after it |
| --- | --- | --- | --- |
| `IMMEDIATE`, 45 copies per frame | about 18,000 | 4.0 ms, 5.2 | 0 |
| `IMMEDIATE`, without GPU work | about 23,900 | 0.36 ms, 4.1 | 0 |
| `FIFO`, 45 copies per frame | about 13,200 | 4.0 ms, 5.3 | 1 (13.1 ms, not near a pause) |

A window that covers the 180 Hz display, as the game's does, may go another way to the screen than a small one. That was not tried.

**No fix was made**, because none could be proven. Options for the owner, none of them measured in the game:

| Option | What it might do | Cost |
| --- | --- | --- |
| `swvk.tearFree = True` (`MAILBOX`) | The display no longer holds up a present | No tearing; the GPU may draw frames that nobody sees |
| `d3d9.maxFrameRate = 170` | The GPU is done before the display asks, so one delay is not passed on | About 5 % fewer frames |
| Wait for the image on `swvk-submit` instead of the thread of the game | The game goes on during the wait, for at most one more frame (the latency is 2) | Up to one frame, 5.6 ms, more latency in paced frames |

**The sessions of 2026-12-31** (normal, and with `swvk.timerPeriod = 1`) have stalls: 196 and 210 of the thread of the game.

- In 99 % of the looks it waits at one place, for an event that another thread of the game signals. One worker (`swtor.exe+0x4dd540`) has nearly all of the processor time meanwhile, 6.0 of 7.6 s and 6.2 of 7.9 s. There are two threads with this start, the second had 0.1 s.
- **No call to our device or its objects came from another thread**, in any of the 2,006 and 2,228 frames in the files. Not counted are simple getters, `AddRef`, `Release` that destroys nothing, and `IDirect3D9`.
- What the worker does is not in these files. `workers` is for that, in the next session.

**Left for later:** queues of each thread of ours and time stamps of the GPU. `SwvkFrameDetails` is the place for numbers per
frame, and a new `SwvkFrameEvent` needs a name in `frame_diagnostics.cxx` and a title in the tool. An unknown field does not disturb the tool.

**Tests do not get the variables of a recording** (`swvk_no_dialogs` in `tests/CMakeLists.txt`, and `own_environment` in `replay_trace.py`). `SWVK_FRAME_LOG` begins its file anew with every device, so with the variables set for the
whole account, a test replaced a recording of the game on 2026-12-29. The game does the same when it starts again: **copy `frames.log` before the next session.** A test that is started by hand still gets them.

**Tests:** `core_stall_sampler_test`, `core_frame_diagnostics_test`, `d3d9_timed_device_test`, for textures during a present `core_memory_test`, `core_image_test`, `real_image_test` and `real_presenter_test`, and `python -I tools/swtor/analyze_hitches_test.py`.

### Timing (clean run, 2026-12-26, 20:29 to 20:46)

**These numbers replace the conclusions of "Time" and of the next section about speed.** First capture, warm caches, one process at a time, in turn. The owner ended the series
early; "Not measured" lists what is missing.

**Conditions, met by all 21 runs counted, before and after each:** no session of the GPU's encoder (also 0 in 453 samples during the runs), GPU at 0 to 3 %, monitor on (3440x1440, one active path
at 180 Hz, 180.0 Hz in the log of every Vulkan run), no game, compiler, test or other replay. Other programs used 0.6 to 0.9 of 16 logical cores during the runs (services for lights, fans and
Corsair, and our monitor). Twice the script waited 10 s for load between two runs: at 20:39 for a listing of processes, at 20:41 for 2.1 cores that were not identified (no run was going on).

Release build of the tree of that evening, `d3dretrace -b`, no window. Everybody filters as the game asks: ours with `d3d9.samplerAnisotropy = 0`, Microsoft's **without the driver's profile for
`swtor.exe`**, which the real game has. Runs counted: 5 of ours, 4 of Microsoft's, 4 of DXVK, after one of each that is not. Lowest / median / highest value of the runs; "world" is frames
1000 to 1699 and 1850 to 4933, "loading" the rest; "1 % low" is from the mean time of the slowest 1 % of the frames:

| | Ours | Microsoft's | DXVK |
| --- | --- | --- | --- |
| All frames, s | 40.4 / 41.2 / 42.0 | 41.4 / 42.2 / 43.1 | 40.4 / 40.5 / 41.3 |
| All frames, frames per second | 117.4 / 119.7 / 122.0 | 114.6 / 116.9 / 119.2 | 119.5 / 121.8 / 122.1 |
| World, frames per second | 101.5 / 103.6 / 105.6 | 100.0 / 102.0 / 104.2 | 103.4 / 105.5 / 105.9 |
| World, median, ms | 9.81 / 9.90 / 10.12 | 9.90 / 10.10 / 10.36 | 9.72 / 9.79 / 9.99 |
| World, 95 %, ms | 12.6 / 12.8 / 13.0 | 12.7 / 12.9 / 13.1 | 12.6 / 12.6 / 12.7 |
| World, 99 %, ms | 13.6 / 14.0 / 14.1 | 13.9 / 14.3 / 14.5 | 13.7 / 13.8 / 14.0 |
| World, 99.9 %, ms | 16.3 / 16.5 / 16.9 | **20.1 / 20.9 / 22.4** | 16.1 / 16.4 / 16.6 |
| World, worst, ms | 16.9 / 17.4 / 23.8 | **46.4 / 46.8 / 48.0** | 16.9 / 17.1 / 17.8 |
| World, 1 % low, frames per second | 65.2 / 67.0 / 67.6 | **56.3 / 57.1 / 57.8** | 67.6 / 67.9 / 68.7 |
| World, 0.1 % low, frames per second | 53.6 / 59.3 / 59.9 | **29.0 / 29.9 / 30.7** | 58.8 / 59.9 / 60.2 |
| World, frames above twice the median; above 33 ms | 0 to 1; 0 | 3 to 5; 2 | 0; 0 |
| Loading, 99 %, ms | 19.9 / 20.2 / 21.0 | **32.0 / 33.2 / 34.3** | 19.9 / 20.0 / 20.4 |
| Loading, worst, ms | 37.6 / 39.2 / 39.5 | **109 / 115 / 117** | 39.2 / 47.3 / 56.5 |
| Loading, 1 % low, frames per second | 38.7 / 39.7 / 40.9 | **17.3 / 17.3 / 17.7** | 35.8 / 37.6 / 38.6 |
| Loading, frames above 33 ms | 1 to 2 | 10 to 13 | 2 |

- **Average: ours and Microsoft's are indistinguishable.** The median of ours is 2.4 % shorter, but the ranges overlap. Against DXVK, ours is 1.7 % longer, and the ranges overlap, too.
- **Lows and consistency: ours is better than Microsoft's in every run**, without overlap: 1 % low +17 % and 0.1 % low twice as high in the world. This comes from few frames that Microsoft's
  has in every run: 3221 (46 to 48 ms), 2420 (38 to 43) and 2259 (20 to 23). Up to the 99 % value there is no difference. While loading, 1, 510, 569, 570, 572, 573, 583, 760 and 765 are among them.
- Lows against DXVK: equal for practical purposes (1 % low about 1 % lower, just without overlap; 0.1 % low overlaps).
- **Ours has no recurring slow frame in the world**, and while loading 583 (38 to 40 ms) and 1 (25 to 38 ms), as DXVK has.
- **Stalls: none** in 13 runs of ours with all descriptor models: no world frame above 24 ms. The 1,060 ms of the next section did not come back; its cause is still unknown.
- `d3dretrace` is still the limit: its main thread is busy for 10.2 to 10.5 ms of each frame with every DLL. These are not frame rates of the game.

**Processor time of the other threads** (from the cycle counters of the threads, frames 1850 to 4932, 1,417 draws per frame; medians of the same runs):

| Per frame, µs | Ours, heaps | Ours, buffers | Ours, legacy | DXVK | Microsoft's |
| --- | --- | --- | --- | --- | --- |
| Command stream (`-cs`) | 1,155 (1,140 to 1,163) | 1,125 (1,105 to 1,147) | 1,339 (1,312 to 1,365) | 1,156 | |
| `-submit` | 435 | 440 | 418 | 435 | |
| `-queue` | 146 | 146 | 149 | 148 | |
| `-descriptor` | 59 | 90 | none | 53 | |
| All threads but the main one | about 1,810 | about 1,820 | about 1,920 | about 1,820 | 4,216, no names |
| Main thread, `d3dretrace` and DLL together | 10,366 | 10,336 | 10,374 | 10,183 | 10,458 |

- Outside the main thread, ours needs less than half of Microsoft's processor time: 1.3 against 3.0 µs per draw. Whether part of Microsoft's is a thread of the driver that waits in a loop was not looked at.
- The share of the DLL in the main thread was not measured again, so there is **no complete "cost of the implementation"** yet. The main threads together differ by less than their runs do.

**Descriptor models** (5 runs with heaps, 4 with buffers, 4 with legacy sets; total 41.2, 41.1 and 41.2 s, all overlapping): heaps and buffers cost the same, since buffers save 30 µs on `swvk-cs` and need 31 µs more on
`swvk-descriptor`. Legacy sets cost 184 µs (16 %) more on `swvk-cs`. **Heaps can stay the default.** Pictures were not compared again; before the resolves in linear light, all three gave equal ones (see "Pictures").

**Memory at frame 4932** (video / shared / private bytes, MiB): ours 1,426 to 1,442 / 277 / 2,656, DXVK 1,426 / 277 / 2,475, Microsoft's 960 / 43 / 1,676. So the 0.5 GiB more is not from the port: DXVK has it as well, already at frame 1000.
What it consists of was not measured.

**Not measured** (cancelled): the second capture (heavy world, resets) with any DLL; cold starts; runs without the known pipelines (there is no option for that alone, only `SWVK_SHADER_CACHE=0` for all caches);
stacks, and with them the share of the DLL in the main thread and the targets for optimization; where the memory goes; equal pictures of the descriptor models; how many draws could be merged.

**How to measure a capture**, for example a short one made for this (Git Bash, repository root):

```sh
export SWVK_APITRACE_BIN=<apitrace's bin folder>
python -I tools/swtor/measure_replay.py check      # only the conditions
python -I tools/swtor/measure_replay.py run --work build-b5-rel/timing/<name> --dll build-b5-rel/src/d3d9/d3d9.dll \
    --dxvk build-b5/upstream/d3d9.dll --trace apitrace/<name>.trace --configs heap,microsoft,dxvk --runs 3 --marks <first>,<last>
python -I tools/swtor/measure_replay.py report --work build-b5-rel/timing/<name> --range <first>-<last> --cpu <first>-<last>
```

- It replays in turn (A B C A B C ...), after one run of each that does not count (`--warm-up 0` leaves it out). `--stop <frame>` ends each replay early. `buffer` and `legacy` are the other descriptor models.
- **The gate** looks at the machine before and after each run and asks for the encoder every 2 s during it. It waits up to 30 minutes (`--patience`) for a stream to end and 3 minutes for other
  load, then runs anyway and writes the reason into the result; `report` counts such runs. Ctrl+C ends the series; what is finished stays in `results.jsonl`, and `report` works on it.
- **Time:** the first capture (1.57 GB, 4,934 frames, 54 million calls) takes 42 s and 7 s for the checks. So a run is about 27 s for each GB, or 0.8 s for each million calls, and a series of N runs with
  three DLLs is 3 x (N + 1) runs: 10 minutes for this capture and N = 3. Totals of one DLL differ by up to 4 %, so three runs only show larger differences. The 15.9 GB capture was not timed here.
- Tried here: `check`, `run` with warm caches, `--stop`, `--marks`, `--memory`, and `report`. `--cold` and `--sample` ran for "Benchmark captures". **Written but never run:** `--no-cache`.
- For the draws that could be merged: `apitrace pickle --calls=0-60000,<first>-<last> <trace> | python -I tools/swtor/analyze_trace.py merge --first-call <first>`. Checked in "Benchmark captures".

Results: `build-b5-rel/timing/clean` (`report.txt`, `results.jsonl`, `out`), which git ignores.

### Timing (2026-12-26, 13:21 to 14:18, machine not quiet)

**Superseded for speed, slow frames and memory by the section above.** Still the only source for the share of the DLL in the main thread, the first run and the compiles.

Release build (`-O3`, with symbols) of the tree with the resolves in linear light, descriptor heaps (the default), no window, `d3dretrace -b`, runs one
at a time and in turn (ours, Microsoft's, DXVK). **The machine could not be made quiet:** a `python.exe` left by an earlier session used one core all the
time, and Windows Update, Defender, Git, Explorer and editors came and went (1.6 to 5.6 cores outside the replay). The game ran during one run of ours.
Ten warm runs of each DLL, in two series. The cells are the lowest / median / highest value of the runs, in ms; "world" is as above, "loading" is the rest:

| | Total, s | Median | 95 % | 99 % | 99.9 % | Worst | > 2x median | > 33 ms |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Ours, world | 43.1 / 58.0 / 64.2 | 10.3 / 14.1 / 14.9 | 13.3 / 20.9 / 21.8 | 15.3 / 23.3 / 25.3 | 19.2 / 26.3 / 54.4 | 22.0 / 27.4 / 1060 | 0 / 0.5 / 46 | 0 / 0 / 14 |
| Microsoft's, world | 42.5 / 58.9 / 66.9 | 9.9 / 13.5 / 15.4 | 13.1 / 21.0 / 24.0 | 15.3 / 23.1 / 29.5 | 22.0 / 27.9 / 147 | 48.8 / 63.8 / 538 | 3 / 6.5 / 41 | 2 / 2.5 / 27 |
| DXVK, world | 41.1 / 60.7 / 79.0 | 9.7 / 14.3 / 19.1 | 12.6 / 21.2 / 32.2 | 14.3 / 23.4 / 35.3 | 18.7 / 25.9 / 39.6 | 21.4 / 28.8 / 46.1 | 0 / 1.5 / 68 | 0 / 0 / 119 |
| Ours, loading | | 1.7 / 1.8 / 6.0 | 9.8 / 13.1 / 17.2 | 19.7 / 21.7 / 36.1 | 27.0 / 29.5 / 46.9 | 37.7 / 39.8 / 52.1 | 201 / 486 / 491 | 1 / 1 / 12 |
| Microsoft's, loading | | 1.2 / 1.3 / 1.4 | 13.8 / 15.1 / 17.5 | 26.5 / 33.6 / 40.0 | 101 / 109 / 149 | 107 / 125 / 174 | 500 / 508 / 520 | 8 / 12 / 20 |
| DXVK, loading | | 1.7 / 1.8 / 2.0 | 9.2 / 13.2 / 13.9 | 19.8 / 21.4 / 23.8 | 37.4 / 39.1 / 42.3 | 39.9 / 42.2 / 44.6 | 480 / 486 / 494 | 2 / 2 / 4 |

The lowest time of every single frame over the ten runs removes most of the noise: the sum is 39.9 s for ours, 39.7 s for Microsoft's and 39.2 s for DXVK,
and the slowest world frame 16.8, 47.7 and 18.0 ms.

- **No difference in the total time can be shown** (the runs of one DLL differ by up to a factor of 1.9), and this tool cannot show one: see "Where the time goes".
- **Slow frames that come back in every run:** Microsoft's has 3221 and 2420 in the world and 1, 510, 570, 583 and 781 while loading, 40 to 170 ms. Ours has 583
  (38 to 52 ms) and 760 (27 to 47 ms) while loading, as DXVK has, and none in the world.

**Stalls:** seen again, but not caused by our DLL as far as the evidence goes. Every process was recorded five times a second in 21 runs (15 of the ten-run series, 6 more of ours).
All 29 world frames above 40 ms and above twice their usual time came while other programs used 3.6 to 15.7 cores, and none came back at the same frame.
Microsoft's DLL had the longest of them, 538 ms at frame 2130, while `TiWorker.exe` (Windows Update) used 14 of 16 logical cores; the longest of ours there was
99 ms at frame 3030, while two `rg.exe` used 12. A stall of ours of 92 ms at frame 1042 had no compile, allocation, swapchain or Vulkan call above 4 ms in it.
With less than two outside cores the median frame takes 1.1 times its lowest time, with two to eight 1.5 times. **Not explained:** 1,060 ms at frame 3873
in one run, before the recording of processes was added.

**Where the time goes** (three profiled runs of ours, two of DXVK, one of Microsoft's; world frames; samples of the stacks, on the loaded machine):

| Per frame | Ours | DXVK | Microsoft's |
| --- | --- | --- | --- |
| Main thread, in `d3dretrace` (own code, heap, reading the file) | 14.5 to 15.0 ms | 15.0 to 15.4 ms | 17.2 ms |
| Main thread, in the DLL and what it calls | 0.69 to 0.71 ms | 0.46 to 0.50 ms | 0.89 ms |
| Main thread, waiting in the DLL | < 0.01 ms | 0.01 ms | 0.06 ms |

- **The replay measures `d3dretrace`.** Its main thread never waits for us: 95 % of its time is parsing the trace (52 %), the heap (42 %) and the file (1 %). It limits
  every one of the three DLLs, so an improvement of ours cannot be seen in the total, and the frame times are not those of the game.
- Processor time of our other threads over a fast run of 42 s: `swvk-cs` 5.2 s (12 %), `swvk-submit` 2.0 s, `swvk-queue` 0.7 s, `swvk-descriptor` 0.3 s. DXVK's are the same.
  64 % of the time of `swvk-cs` is in Nvidia's driver and 30 % in our code; 72 % of `swvk-submit` is one system call of the present.
- **`dynamic_cast` was the difference from DXVK on the main thread** (removed since, see "Objects from interface pointers")**:** 0.17 of our 0.70 ms per frame, in `getCommonTexture`, `SetIndices`, `SetStreamSource`,
  `SetVertexShader`, `SetPixelShader`, `SetVertexDeclaration` and the references of textures. Upstream uses `static_cast` in these places.

**First run** (four runs, empty cache of ours and of the driver): 64.4 to 65.4 s, and 20 or 21 frames above 33 ms, all while loading. No world frame was above 30 ms.

| Frame | 2 | 3 | 512 | 513 | 570 | 571 | 686 | 764 | 766 | 768 | 783 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| First run, ms | 167 | 140 | 43 | 50 | 152 | 65 | 596 | 166 | 102 | 107 | 115 |
| Warm, ms | 0.2 | 6 | 3 | 4 | 12 | 7 | 3 | 4 | 15 | 11 | 7 |

- Together about 1.7 s. Frame 686 is one fragment shader that `swvk-cs` compiles itself, 590 ms (0.6 s of the 1.7 s).
- Created in one session, counted at the Vulkan API: 293 libraries for the stages before the rasterizer, 1,634 for fragment shaders, 28 for vertex input, 26 for
  fragment output, 128 pipelines linked from them, 156 whole pipelines, no compute pipeline. 841 frames start at least one, 478 of them in or after frame 1000.
- The 16 compiler threads take 135 to 145 s together (0.4 s with warm caches): 87 ms for a typical fragment shader, 14 ms for a vertex shader, 38 ms for a whole pipeline.
  Our cache is 28 MB afterwards.

These numbers are from before "Compiling".

How it was measured: Windows' own profiler needs administrator rights, so a small sampler and a Vulkan layer were written for it. They and all results are in
`build-b5-rel/timing`, which git ignores: `m.py` runs, `st.py`, `cold.py`, `an2.py` and `cmp.py` evaluate.

### Compiling (2026-12-26, 14:26 to 15:50, machine not quiet)

Same harness, Release builds, first capture. "Before" is the tree without the known pipelines, "after" with them; the design is in
`docs/PORT_HANDOFF.md`, "Known pipelines and the caches". Other agents used 5 to 15 of the 16 logical cores, so **the times of frames are not
comparable; the numbers of compiles and waits are.** "Cold" is without any cache of ours or of the driver.

**Where the stalls of a cold start came from** (first capture, five runs):

| Frame | Before, ms | Cause |
| --- | --- | --- |
| 1, 2 | 159 to 214 | `swvk-cs` compiles the whole pipeline of both fixed-function shaders, 177 to 245 ms: flat shading changes the interpolation of the pixel shader, so it cannot be linked. Also a built-in pipeline, 14 to 17 ms (by its time, the one for presenting) |
| 2, 3 | 152 to 175 | `swvk-cs` compiles the library of the fixed-function vertex shader, 142 to 176 ms: nobody had asked a worker for it |
| 512, 513 | 43 to 50 | waits for pixel shader libraries that workers have in progress or that are still in the queue |
| 570, 571 | 65 to 586 | the same, six libraries, the longest 138 ms |
| 686 | 604 to 709 | `swvk-cs` compiles the library of the fixed-function pixel shader, 590 to 707 ms: the largest shader of all, first used here, never given to a worker |
| 764, 766, 768, 783 | 102 to 274 | waits for one pixel shader library each, 105 to 210 ms, and 9 to 12 ms for converting shaders to SPIR-V on `swvk-cs` |

- The queue was the problem: 1,927 libraries take 160 to 260 s of processor time, 15 to 24 s with 16 threads. The game draws with 230 of the shaders, in
  this replay from 2 s after the start, and they were compiled in the order in which they were created.
- Writing the shader cache never blocked `swvk-cs`; it has its own thread.

**Before and after**, first capture:

| | Cold, before (5 runs) | Cold, after (3 runs and 1) | Warm, before (3 runs) | Warm, after (3 runs) |
| --- | --- | --- | --- | --- |
| Waits of `swvk-cs` for shaders, ms, from our log | not counted | 0, 63, 310, 0; all in frames 0 to 9 | not counted | **0** |
| Shaders compiled on `swvk-cs`, ms | 945 to 1,141 | 0 | 0 to 23 (from the caches) | **0** |
| Compiles started after frame 100 / 1000 | 1,990 to 2,007 / 1,165 to 1,282 | 2,274 to 2,334 / 831 to 1,435 | 150 / 37 | **0 / 0** |
| All libraries ready, s after the first frame | 15 to 24 | 19 to 22, 71 on a very busy machine | 2.0 | **before the first frame** |
| Time of the driver for compiling, all threads, s | 164 to 259 | 213 to 246, 383 | 0.6 to 1.2 | 0.5 to 0.7 |
| Compiles that a cache answers (< 5 ms) | 14 to 23 of 2,083 | 142 to 146 of 2,501 | 2,073 to 2,081 | 2,499 to 2,501 |
| Largest working set / private memory, MB (1 run before) | 1,407 / 2,915 | 1,586 to 1,627 / 3,093 to 3,136 | 996 / 2,532 | 1,116 to 1,118 / 2,708 to 2,735 |
| Frames > 33 ms after frame 100 in which `swvk-cs` waited for a library; their sum | 9 to 10; 1.5 to 2.2 s | **0** | 0 | **0** |

- What is still compiled late on a cold start are the libraries of shaders that no capture draws with, at the lowest priority. Nothing waits for them.
- The 120 MB more are the pipelines of all four captures, of which one session needs a third, and the cache of the driver.
- The list was made from the same captures. How new combinations behave is shown by the second capture with the list of the others: see below.

**Second capture** (12,796 frames, 14 `Reset`; `d3dretrace` makes all of them windowed). One run each:

| | Cold, before | Cold, after | Libraries warm, list without this capture |
| --- | --- | --- | --- |
| Frames > 33 ms after frame 100 with a wait for a library | 16, 3.8 s together; 11 of them from frame 1020 on | **0** | **0** |
| Waits of `swvk-cs`, from our log | not counted | 1, 132 ms in frame 1 | 1, 0.4 ms |
| Pipelines linked / compiled as a whole after frame 1000 | 323 / 479 | 0 / 1 | 267 / 309, in the background |
| Libraries compiled after the first `Reset` | 0 | 0 | 0 |
| Pipelines linked / compiled in the 60 frames after `Reset` 9, anti-aliasing off | 62 / 75 | 0 / 1 | 63 / 74 |

- **Nothing of a shader is lost in a `Reset`:** the pipelines belong to the backend device, which stays. What a `Reset` needed were new
  variants for other sample counts and targets. They are in the list for 1 and 4 samples, and any other count is linked at once.
- The last column shows a session with combinations that are not in the list: 310 of its pipelines were new, and drawing waited 0.4 ms in all.
- The frame of a `Reset` itself takes 200 to 340 ms before and after, without compiling: the game releases and creates 20,000 objects in it. (0.3 to 1.5 s in the
  run "after", in which tests ran on the same machine.)
- Without the known pipelines, a run with the priorities, the urgent threads and the fixed-function shaders alone still waited 27 times, 1.2 s together, on the first
  capture: the order of the queue is what matters.

Scripts and results: `build-b3-rel/timing` (`m4.py` runs, `an.py` evaluates).

## Names

- `D3D9_BUFFER_DESC` → `D3D9BufferDesc`, `D3D9_COMMON_BUFFER_MAP_MODE_DIRECT` →
  `D3D9CommonBufferMapMode::kDirect`, `D3D9_COMMON_BUFFER_TYPE_REAL` → `D3D9CommonBufferType::kReal`.
  `D3D9DeviceEx::GetDXVKDevice()` → `getSwvkDevice()`, `D3D9DeviceLostState::Ok` → `kOk`,
  `IsD3DCompatible(D3D9Ex)` of the device → `isExtended()`.
- Types keep their name in CamelCase: `D3D9_VK_FORMAT_MAPPING` → `D3D9VkFormatMapping`,
  `D3D9_CONVERSION_FORMAT_INFO` → `D3D9ConversionFormatInfo`, `D3D9_FORMAT_BLOCK_SIZE` →
  `D3D9FormatBlockSize`, `D3D9_SOFTWARE_CURSOR` → `D3D9SoftwareCursor`,
  `D3D9ShaderConstantsVSSoftware` / `PS` → `D3D9ShaderConstantsVsSoftware` / `Ps`,
  `D3D9FixedFunctionVS` → `D3D9FixedFunctionVs`, `D3D9SharedPS` → `D3D9SharedPs`,
  `D3D9TextureStageStateTypes` → `D3D9TextureStageStateType`.
- `D3D9Format::A8R8G8B8` → `D3D9Format::kA8R8G8B8`. Names with an underscore:
  `kR8G8B8G8`, `kG8R8G8B8`, `kD16Lockable`, `kD32FLockable`, `kD32Lockable`, `kS8Lockable`,
  `kVertexData`, `kIndex16`, `kIndex32`, `kMulti2Argb8`, `kA2B10G10R10XrBias`, `kBinaryBuffer`,
  `kNullFormat`, `kOpaque420`, `kL16FourCc`. The text output still has the upstream names.
- Unscoped enumerations became scoped: `D3D9ConversionFormat_YUY2` → `D3D9ConversionFormat::kYuy2`,
  `DXVK_TSS_COLOROP` → `D3D9TextureStageStateType::kColorOp`. Their counts are the constants
  `kD3D9ConversionFormatCount` and `kD3D9TextureStageStateCount`.
- `D3D9_VK_FORMAT_MAPPING::Format`, `FormatSrgb` and `Formats` → `format()`, `formatSrgb()` and
  `formats`. The array is what an image takes as its list of view formats.
- The methods of `IDirect3DShaderValidator9` are `begin()`, `instruction()` and `end()`. The SDK does
  not declare this interface, so there is no name to keep; only the order counts.
- `D3D9ShaderResourceMapping::CbvIndex::VSClipPlanes` → `D3D9ConstantBufferIndex::kVsClipPlanes`,
  its `Count` → `kD3D9ConstantBufferCount`. `getTextureSlotInfo()` → `getTextureSlot()`.
- `D3D9FFShaderModuleSet` → `D3D9FfShaderModuleSet`, `GetShader<Stage>()` → `getShader(stage)`,
  `GetFixedFunctionIsgn()` → the constant `kFixedFunctionInputSignature`, `D3D9FF_VertexBlendMode` →
  `D3D9FfVertexBlendMode`, `TCIMask` → `kTciMask`.
- `D3D9Adapter::GetDXVKAdapter()` → `getSwvkAdapter()`, `IsD3DCompatible(D3D9Ex)` → `isExtended()`.
- `D3DPOOL_MANAGED_EX` → `kD3DPoolManagedEx`. `InvalidSampler` → `isInvalidSampler`.
- `D3D9ShaderOptions::d3d9FloatEmulation` → `floatEmulation`. The pass
  `D3D9ShaderLowerLegacyInputPass` → the function `lowerLegacyInputs(builder, analysis)`.
- `D3D9DeviceChild::GetDevice()` without parameters → `device()`, `GetParent()` → `parent()`.

## Interface changes

- `D3D9CommonBuffer::getBuffer()` and `getBufferSlice()` take the buffer type as a parameter and not as a
  template argument. `determineMapMode` is static. The device's buffer methods take a reference.
- `getCommonBuffer()` of a buffer object returns a reference; the free function returns null for a null
  object, as for shaders.
- `D3D9Options` takes a `const SwvkAdapter*` and not a device, whose adapter is all it used. It is
  null before a device exists. The device passes its own adapter.
- `D3D9Adapter` takes the options and whether the interface is a D3D9Ex one, and not the interface.
  Parameters that upstream ignores are gone: the device type (except for the caps), the flags of the
  identifier and `Windowed` for sample counts. It is an `RcObject`.
- `D3D9FfShaderModuleSet` takes `forceSampleRateShading` and not the device.
- `D3D9InputSignature::find()` returns an `optional` and not an index past the end.
- `D3D9PackedSemantic` is a class with `unpack()`.
- `D3D9VkFormatTable` takes the backend adapter, the reported vendor ID and whether the interface
  is a D3D9Ex one, and not the `D3D9Adapter`, which owns the table.
- `D3D9DeviceChild` converts the device with `getDeviceInterface()`, a function that the device
  defines. Upstream uses a `reinterpret_cast`, because the type is incomplete there.
- `D3D9ConstantBufferLayout` and the copy arguments take spans. `getRanges()` replaces
  `getRangeCount()` and `getRange()`.
- `D3D9SpecData::setTextureStage` takes a `D3D9TextureStageOps`.
- `UpdateStateConstants` is `updateConstants()` and `updateBoolConstants()`, on spans of the
  constants. Selecting the array by shader and constant type is left to the state.
- `D3D9CommonShader` and `D3D9ShaderModuleSet::getShaderModule()` take the backend's device and the
  bytecode as a span whose size is `D3D9ShaderAnalysis::getLength()`. `getShaderModule()` returns the
  shader instead of an `HRESULT` that is always `D3D_OK`. The set is not reference-counted.
- `D3D9VertexShader` and `D3D9PixelShader` keep the bytecode in a vector and take no `MemoryFilePool`,
  which only does something in a 32-bit process. `getCommonShader()` of an object returns a reference;
  the free function of the same name still returns null for a null object.
- `computeShaderKey(type, bytecode, options)` is what upstream's `CreateShaderModule` does to name a
  shader. It uses SHA-1, because the translator's MD5 is not ported, so the names in captures and
  dumps are not DXVK's.
- `worldMatrixState(i)` replaces `D3DTS_WORLDMATRIX(i)`, which the analyzer rejects.

## Removed

- In the textures: `GetResolveImage`, `GetUploadBitmask`, the constructor of a volume with an image of its own
  (no users), `ExportImageInfo` and `SyncSharedTexture` (sharing), `ImageUsage` (interop), `MapTexture`,
  `TouchMappedTexture`, `RemoveMappedTexture` (empty in a 64-bit build).
- In the buffers, for software vertex processing: storage usage of vertex buffers, with the stage and
  access for it (`SupportsSWVP`, only for `ProcessVertices`), cached memory and lock flags for
  `CanOnlySWVP`. The game creates its device with `HARDWARE_VERTEXPROCESSING` only.
- `D3D9Range::Overlaps`, `D3D9CommonBuffer::BufferSliceAlignment`, `m_flushSeqNum` of the device outside
  of one function: no users. `UnmapTextures`: empty in a 64-bit build.
- `TrackBufferMappingBufferSequenceNumber`: one call in `flushBuffer`.
- D3D9On12 types; `DLLEXPORT`, whose work `d3d9.def` does.
- In the interface: `Find9On12Args`, `EnableAdditionalFormats` and `SetD3DCompatibility` (only called by the interop and
  the D3D8 bridge), and the index of the display, which nothing reads.
- Only Direct3D 8: `D3D9VkFormatTable::RefreshFormatSupport`, W11V11U10 support in the table (its
  mapping stays), the option `d3d8.scaleDref` and `D3D9SpecData::setDrefScale`. The byte
  `drefScale` stays in the data, as 0, because the shaders read it.
- Only 32-bit: the option `d3d9.textureMemory`. Upstream reads it under
  `DXVK_USE_UNMAPPABLE_MEMORY` only.
- Not used upstream: `DisassembleShader`, `CompactSparseList`, `GetImageUsageFlags`,
  `GetImageFormatFeatures`, `DXVK_TSS_TCI_*`, `D3D9ShaderConstantsVSHardware`,
  `D3D9SharedPSStages`, the option `shaderDumpPath` with `DXVK_SHADER_DUMP_PATH`.
- `D3D9ShaderAnalysis::GetImageViewType` and `IsSWVP`: no caller in `src/d3d9`. Upstream also writes
  past the end of the view types for a declared sampler above 15.
- `D3D9ShaderResourceMapping::getSwvpBufferIndex`: only for `ProcessVertices`.
- In `D3D9Adapter`: the D3D8 branches, D3D9On12 arguments, `RefreshFormatsTable` and the display index,
  which nothing reads.
- Software vertex processing in the shader conversion: `D3D9ShaderOptions::isSWVP`, the static constant
  buffer as an array of dwords and boolean constants in that buffer. See "Software vertex processing".
- `getUsedConstantCount` of the lowering pass: no caller. The vertex fog mode in the same place: the
  translator only applies fog in pixel shaders before 3.0.
- `D3D9VertexDecl::SetFVF` as a public method. Only the constructor used it.

## Deliberate differences

- A device whose swap chain could not be created is destroyed. Upstream leaks it.
- Listing display modes takes a lock in the interface. Upstream has a data race if two threads ask one interface.
- `GetAdapterDisplayMode` without an output is `D3DERR_INVALIDCALL`. Upstream crashes.
- `D3D9WindowMessageFilter` does nothing for a window that is not hooked. Upstream dereferences the end of its map.
- Creating a device for software or mixed vertex processing logs a warning, and its caps are those for hardware.
- A lock with a size that starts at or behind the end of a buffer makes nothing dirty. Upstream makes a
  range behind the end dirty, and copies it with the unlock: out of bounds on the CPU and the GPU.
- A discard without memory for a new allocation keeps the old memory and waits for the GPU. Upstream
  dereferences null.
- The backend option for the frame rate is `swvk.maxFrameRate`. The `d3d9.*` options are unchanged.
- `getUnsupportedFormatInfo`: upstream initializes the component mask with the aspect, so the aspect
  mask is 0. The port sets the aspect mask. Today's users read the element size, the block size and
  the plane count, which are the same either way, and pass the aspect on in a `VkImageSubresource`.
- `decodeMultiSampleType` rejects every quality level above 4. Upstream shifts by the level, which
  is undefined from 32 on.
- `getTexcoordMask` ignores texture coordinate sets from 11 on. Upstream shifts by 33 bits or more.
- Boolean constants are copied exactly. Upstream copies groups of four, reads past the end of a
  range, and needs a buffer offset that is a multiple of 16. The rest of the buffer is cleared.
- The validator rejects the declaration of an input register above v9 in a pixel shader 3.0, with
  the error 0x12C. Upstream did so until it moved to the new parser (`bedf3008`). Since then it only
  looks at source operands, which a declaration does not have, and the code for this error cannot be
  reached.
- A pixel shader never gets the 8,192 float constants of software vertex processing. Upstream
  assumes them for relative indexing if the device allows software vertex processing, which would
  read past the 224 constants there are. No valid shader does this.
- Registers whose bit does not fit in a mask are ignored by the analysis. Upstream shifts too far.
- An input signature ignores more than 31 inputs. Upstream overwrites its size.
- The analysis logs an error for an invalid version token. Upstream has the message, but it cannot be
  reached.
- The conversion of a shader throws `SwvkError` for a pixel shader that indexes float constants (no
  shader model allows it; upstream reads the buffer and the push data of the vertex shader), for more
  than 512 constants, and for a constant that the analysis does not know.
- `QueryInterface` returns the interface pointer, not the pointer to the class. Same address.
- Uploads end where the source or the target level ends. Upstream reads and copies out of bounds with
  rectangles of `UpdateSurface` or sources of `UpdateTexture` that are too large, shifts the rows of the
  image then, and records copies of 0 texels for small levels of sizes that are no powers of two.
- `ColorFill` of a block-compressed surface fills the blocks of the rectangle. Upstream multiplies its size
  with the block size.
- `GetDC` describes the size of the level, not of the first level; GDI could write behind a smaller one.
  `ReleaseDC` forgets the device context, so a second call fails.
- `AddDirtyRect` of a cube texture rejects a face that does not exist. Upstream writes out of bounds.
- Volumes in planar YUV formats are read with the right distance of the slices. Upstream reads too far.
- Memory of the application that a texture uses is not touched when it is created. Upstream copies it onto
  itself with aligned rows, which damages it if the rows are not a multiple of 4 bytes.
- Copies from or to the format NULL do nothing. Upstream dereferences null.

Kept although they look like upstream mistakes:

- A lock with `D3DLOCK_DISCARD` still reads a texture back that the GPU has written. Upstream's comment says
  the opposite of its code.
- If `d3d9.memoryTrackTest` makes the creation of a texture fail, its memory stays subtracted.
- `ColorFill` does not check its rectangle.
- `D3D9CommonBuffer::needsReadback` is never true without `ProcessVertices`, and the sequence number of a
  buffer is only read if it is. Both could go, with the paths in `lockBuffer` for them.
- After an error, a validator stays unusable: `end()` fails and does not reset it.
- The dynamic constant layout counts up to the lowest used constant of the last used dword, not the
  highest one. The buffer can be too small, and reads past it rely on robustness returning 0.
- `disableTextureStage` puts the alpha operation at bit 5 and not at bit 8. The color operation
  alone turns the stage off, so nothing depends on it.

## Conventions learned here

- Override COM methods with `override`, not `final`: in a template the naming check only recognizes the
  former as somebody else's name.
- Constants of the types `UINT` and `DWORD` take the prefixes `ui` and `dw`. Use `uint32t` for a local.
- `misc-include-cleaner` does not see an `operator<<` that is only used through `str::format`. That
  is why the operator for `D3D9Format` is declared in `<d3d9/format.hxx>`. A file that only formats
  a `D3DRENDERSTATETYPE` that way will have `<d3d9/names.hxx>` reported as unused; stream it
  directly instead.
- `clang-analyzer-optin.core.EnumCastOutOfRange` rejects a `static_cast` of a value that is not an
  enumerator. Use `dakt::bit_cast` where such a value is intended.
- Structures of spans: `= {}` on the members is reported as redundant, and leaving members out of
  a designated initializer warns. Declare the object and assign the fields.
- Expected layout numbers are magic numbers in a `static_assert`, but not in a `constexpr` table.
- `D3DFVF_TEXCOORDSIZEn` expands to an expression without parentheses, which
  `readability-math-missing-parentheses` reports. Shift the format instead.
- A test in a subdirectory of `tests/` needs `include_directories(..)` for `<support/check.hxx>`.

- `test::Checker` has to exist before the first library assertion, but a program with upstream code
  needs the same calls by hand.
- A COM interface that the SDK does not declare needs a protected destructor that is not virtual, and
  then the other special members (`cppcoreguidelines-virtual-class-destructor`).
- An enumeration in the signature of a callback has to keep 32 bits. Lint wants the smallest type for
  the enumeration, so pass a `DWORD` instead.
- `D3DCAPS9 caps = {}` is reported because `D3DDEVTYPE` has no zero value. Use `bit_cast` from bytes.

## Shader comparison

`tools/port/d3d9/diff/run_shader.sh [shaders [seed]]` compares the validator, the analysis, the
fixed-function shaders and the adapter with the unmodified upstream sources. Both sides are built
without assertions. Inputs: every shader model with every register file and 40 indices; 437 shaders
compiled by `d3dcompiler_47.dll`; generated valid shaders and damaged copies of them; for the
validator also calls in a wrong order or with a wrong length; for the adapter, random drivers and
options with 145 formats. `shader_generator.hxx` and `shader_hlsl.hxx` are copies of what the driver of
the translator uses.

Last runs (2026-12-25, 30,000 generated shaders with seed 1, 60,000 with seeds 2 to 4): 17,521,170
checks, 0 mismatches. A check is one compared result, for example the whole analysis of a shader. Eleven
errors that were put into the port on purpose were all found.

Left out, and counted by the driver: shaders for which upstream shifts too far or writes out of bounds,
and opcodes 49 to 63, which do not exist and which the two parsers read differently.

## Shader conversion

`tools/port/d3d9/diff/run_lowering.sh [output directory [generated [option sets]]]` compares
`shader_converter` and `shader_lowering` with upstream's `d3d9_shader.cpp`. It uses the program and the
upstream half of `tools/port/diff/shader_ir`, with the port's real converter. The serialized IR is
compared after the front end, after the pass, and as the shader object stores it; then metadata,
bindings and the SPIR-V, word for word. In contrast to that other script, the IDs of the instructions
have to match as well. `MUTATE` plants an error in the pass.

Last run (2026-12-25, 12,000 generated shaders and 6 option sets; 8 for the game), 0 mismatches:

| Input | Shaders | Conversions | SPIR-V modules | Words |
| ----- | ------- | ----------- | -------------- | ----- |
| compiled HLSL and generated bytecode | 12,272 | 73,632 | 406,080 | 852,528,626 |
| the game | 1,755 | 14,040 | 105,384 | 1,026,894,214 |

The modules of the game include 21,144 of a pixel shader linked with a vertex shader that the manifest
pairs it with. Of the made shaders, 5,190 conversions are left out because a pixel shader indexes
constants, upstream rejects 708, and fails an assertion in 54. Seven errors planted in the pass were
all found. With `SPIRV_VAL`, `spirv-val` accepts the port's code for each of the 1,755 shaders without a
pipeline and for all 2,643 pairs: 4,398 modules, 0 invalid. Some of the generated shaders give
invalid SPIR-V, on both sides the same; which upstream code is behind that was not looked into.

The pass itself does not depend on render states. It only decides where a shader finds them, so what
varies its output is the shader model and stage, the constants, the kinds of samplers and the two
conversion options:

| State | Where the shader reads it |
| ----- | ------------------------- |
| Alpha function and precision, point sprite, clip plane count, depth reference scale | spec constant 0 |
| Fog enable, modes, use of z (shader model 1 and 2) | spec constant 1 |
| Projected samplers (pixel shader 1.x) | spec constant 2 |
| Vertex samplers and booleans | spec constant 3 |
| Pixel sampler types, modes, booleans | spec constants 4, 5, 6 |
| Fog color and distances, alpha reference | shared push data |
| Number of indexed constants, point sizes | push data of the vertex shader |
| Clip planes, texture stages, constants | constant buffers, see `D3D9ConstantBufferIndex` |

Flat shading is not part of the pass: the device passes `getFlatShadingMask()` in the create info, and
the backend applies it when it links a pipeline. sRGB does not reach the shader at all; it is a matter of
image views.

The test `real_d3d9_shader_test` creates pipelines from the shaders of the game through the module set
and the device's pipeline manager, for two states each and on all three descriptor models. By default it
takes one pair for each material; a number N as the argument adds every Nth pair, so 1 takes all.
Last run with all 2,649 pairs, 6 of them with the fixed-function vertex shader (NVIDIA GeForce RTX
4080, optimized build, 10 minutes): 15,894 pipelines, 0 validation messages. Nothing is drawn yet.

### What the device has to do

- Once: take `SwvkDevice::getShaderCompileOptions()`, set `kSemanticIo`, set
  `kEnableSampleRateShading` for `forceSampleRateShading`, clear `kSupports16BitArithmetic` without
  `useFP16`. Fill in `D3D9ShaderOptions` from the options.
- To create a shader: analyze the bytecode with `swvp = false`, check type, version and the numbers of
  constants that the shader defines, compute the key from the first `getLength()` bytes, set
  `flatShadingInputs` to `getFlatShadingMask()`, then ask the one `D3D9ShaderModuleSet` it owns. That
  creates and registers the backend's shader. Errors in the bytecode that only the conversion finds
  show up later, as `SwvkError` in a worker or when a pipeline is created.
- To bind a shader: if `getShader()->needsCompile()`, call `requestCompileShader()`. The constants are
  dirty if the pointer from `getConstantLayout()` differs from the one of the shader before.
- Before a draw: bind the buffers to the slots of `D3D9ConstantBufferIndex`. The static one has the float
  constants, then the integer ones, in the order of the layouts and without gaps. If the float layout is
  indexed dynamically, floats are in the buffer for `kVsDynamicConstants` instead, and
  `D3D9VsPushData::floatCount` is the number of constants in it, which the shader limits indices to.

### Software vertex processing

The port assumes a device that never uses it. `vs_7fc25dd931ce219e` and `vs_904a1c001e83ff98` define c304.
On a hardware device upstream logs "Invalid VS float constant index 305", and `CreateVertexShader` fails
with `D3DERR_INVALIDCALL` without touching the output pointer. There is no fallback. The check is in the
device; analysis, conversion and SPIR-V of both shaders work as they are, with an array of 305
constants plus one. To support them, the device has to

1. let vertex shaders define constants up to c304 or higher (the native limit is 256), and
2. accept and store that many in `SetVertexShaderConstantF`, by raising `floatCount` in the
   `D3D9ConstantLayout` of the vertex shader. `D3D9ShaderConstantsVsSoftware` has room for 8,192.

Nothing in `shader`, `shader_converter` or `shader_lowering` would change. Upstream's way, a device
created with mixed or software vertex processing, costs more: every vertex shader that indexes constants
then gets an array of 8,193, which no longer fits in a uniform buffer.

### Passes without a vertex shader

12 passes of the manifest have only a pixel shader; none has only a vertex shader. They are the blur and
composite passes of three effects, each also as `#firstPass`: `ForceGhost` (techniques
`ForceGhost_NoBloom` and `_WithBloom`), `GaussianBlur` and `GaussianEdgeBlur` (horizontal and
vertical). The passes do not set the vertex shader to null, they do not mention it (state 146 of the
effect is missing, in every other pass it is there). So the effect keeps whatever is bound, and the file
does not say what that is: the game's own full-screen vertex shader, or none, which means
fixed function with transformed vertices. All six pixel shaders read only texcoord0, which both provide.
The real driver test links them with the fixed-function vertex shader. A capture has to settle it.

## Shaders of the game

`swtor_shader_dump/shaders/` holds the game's 1,755 shaders on the owner's machine (212 `vs_3_0`, 1,543
`ps_3_0`). It is copyrighted and not in git. `run_shader.sh` compares them after the other inputs, and
the test `d3d9_shader_corpus_test` checks them in the repository's own build. Both skip without the
folder; `SWVK_SHADER_CORPUS` names another one. Never print or copy the shaders, only file names.

Upstream and the port agree on all of them: 15,795 checks, 0 mismatches (validation of 5,265 call
sequences, analysis with and without software vertex processing). The validator accepts every shader.
What the frontend has to handle:

- **Float constants:** vertex shaders up to c304, pixel shaders up to c167. 99 vertex shaders index them
  with `a0` (c0 to c255 are then all available); no pixel shader does. Nearly all define some.
- **Over the limit:** `vs_7fc25dd931ce219e` and `vs_904a1c001e83ff98`, of the debug materials
  `WireFrame` and `WireFrameDepthFade`, use bone matrices in c0 to c299 and define c304. The device
  rejects them (`D3DERR_INVALIDCALL`, as upstream) unless it was created with software or mixed vertex
  processing.
- **Integer and boolean constants:** only i0, in 4 vertex and 3 pixel shaders, and all of these define
  it. Booleans are common: b0 and b1 in 50 vertex shaders, up to b12 in 1,187 pixel shaders. They are
  passed as specialization constants.
- **Samplers:** no vertex textures. Pixel shaders use up to all 16 (12 shaders), 10 or 11 most often.
  Types: 2D in 1,530 shaders, cube in 583, volume in 14.
- **Vertex inputs:** 1 to 8 of position0, normal0, tangent0, binormal0, color0 to color2 and texcoord0
  to texcoord4, in 31 combinations. No blend weights or indices, although there is skinning: they are
  passed as color1 and color2 (in 50 shaders each).
- **Vertex outputs:** position0, color0, texcoord0 to texcoord9. No fog or point size.
- **Pixel inputs:** color0 (125 shaders, the ones that flat shading applies to), texcoord0 to texcoord9,
  and vPos in 3 shaders. No vFace. In all 2,643 pairs of the manifest, the vertex shader writes every
  input of the pixel shader. 12 passes have only one of the two shaders.
- **Pixel outputs:** one render target in 1,188 shaders, the first two in 355. None writes depth. 1,383
  use `texkill`.
- **Not in use at all:** shader models before 3.0, relative addressing of inputs and outputs, centroid
  inputs. No shader uses the predicate register. 16 pixel shaders have a negated boolean condition (`if !b`), which the port applies and upstream ignores; see `docs/SWTOR_SHADER_CORPUS.md`.

`swtor_shader_dump/shaders_trace/` has 172 more, 82 `vs_3_0` and 90 `ps_3_0`: the interface, 40 % of the draws of
the API trace. They also agree with upstream (1,548 checks), and all 23 pairs that the game draws become pipelines
without a validation message. `docs/SWTOR_SHADER_CORPUS.md`, "Shaders of the interface", has what the frontend
must do for them: `SHORT2` and `FLOAT2` positions with z = 0 and w = 1, `UBYTE4` batch numbers that index up to 240
constants from c0, instancing, no fixed-function vertices.

## Generated and helper files

- `tests/d3d9/format_table.hxx` and `names_table.hxx` come from
  `tools/port/d3d9/gen_d3d9_tables.py`, which reads the upstream sources. Run `clang-format` on them
  afterwards.
- `tools/port/d3d9/diff/` holds the differential tests. `run.sh` links upstream with undefined symbols for
  the adapter and the device, which it never calls. `run_shader.sh` replaces upstream's adapter and
  capabilities with fakes (`up_adapter.cpp`, compiled with `-fno-access-control`).

## Lint conflicts ahead

- `surface` and `volume`: decided, see "Textures".
- Decided: `SetPrivateData` needs a `const_cast`. The one exception is `privateDataInterface()` in
  `<d3d9/resource.hxx>`, listed in `CLAUDE.md`. Nothing else may use it.
- Solved: `window` converts procedures with `dakt::bit_cast<LONG_PTR>`, which no check reports.
- Solved: exported functions that no SDK header declares are named like all others, and `d3d9.def` renames them
  (`DebugSetMute=debugSetMute`).
- `dynamic_item` and `static_item` in `d3d9_state.h` overload `operator&` and convert implicitly.
- `D3D9_QUERY_DATA` is a union that is read by member (`cppcoreguidelines-pro-type-union-access`).
- `LockRect` / `LockBox` and the constant buffers hand out typed pointers into raw memory: go
  through `void*`, as `constant_copy` does.

## The game's graphics settings

The settings of the game's menu and the values its ini file holds for them are in `docs/GAME_INI_MAPPINGS.md` (from the owner, 2026-12-28). The rule since that day: a setting of the menu decides by default, and no entry in `swvk.conf` is needed for it.
