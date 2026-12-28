---
name: d3d9-port-progress
description: "Running status of the DXVK D3D9 port into swtor-vk — which files are done (build + lint + test), what is next, open items for the user"
metadata:
  node_type: memory
  type: project
  originSessionId: 8e9b86cc-0672-46f2-a8ff-79aeabfcb623
  modified: 2026-12-25T07:48:24.838Z
---

Status as of 2026-12-25 (update this file as files are finished). Scope and rules:
[[d3d9-port-scope]], [[d3d9-port-decisions]]. Nothing is committed (user's choice).

**Done = builds on dev + windows-mingw, clang-tidy clean, test where it makes sense.**

util, done (lint checked through an in-repo test where the file has templates): bit.hxx (+test,
x86 path also run under Rosetta), vector.hxx (+test), version.hxx (+test), math.hxx (+test; fixed
alignDown, dropped unused clamp/divCeil/kPi), ratio.hxx + singleton.hxx (+ratio test),
rc/rc.hxx, rc/rc_ptr.hxx (+test; in `src/util/rc/include/rc/`), error.hxx, env.hxx (header
only), luid.hxx (header only), file.hxx (header only), flush.hxx (header only),
com/include.hxx, library.hxx (new: loadLibrary/freeLibrary/procAddress), log/log.hxx + log.cxx,
thread.hxx + thread.cxx (+test), sync/spinlock.hxx, sync/ticketlock.hxx, sync/scoped.hxx +
scoped.cxx, sync/signal.hxx (+sync test; RecursiveSpinlock and CallbackFence dropped as unused).

util, user's ports that lint clean as headers but whose templates have NOT been linted through
a test yet, nor compared line by line with upstream: lazy.hxx, lru.hxx, string.hxx,
hotpatch.hxx, gdi.hxx.

Also done (2026-12-25, second pass): string.hxx + string.cxx (+test; redesigned on spans and
string views: `decodeChar(span)`, `encodeChar(span, cp)`, `transcodeString(span dst, sv src)`,
`transcodedLength<D>(sv)`, `transcode<D>(sv)`, `fromWs`, `toWs`, `toPath` returns
`filesystem::path`, `format(args...)`, `strlcpy(span, sv)`, `split`, `toLower`), env.cxx (+test),
config/config.hxx + config.cxx (+test; in `src/util/config/include/config/`; no app-profile
table and no `getAppConfig`; env names `SWVK_CONFIG_FILE` / `SWVK_CONFIG`, file `swvk.conf`;
`getOption` returns the fallback for undefined options, strings included; `applyTristate` is a
free function).

Logger: ctor takes `dakt::string_view` and is noexcept; an empty name means no log file. A
module defines `Logger Logger::instance("d3d9.log"sv);` (a `const char*` argument trips
bugprone-throwing-static-initialization). Tests that link logging code define
`Logger Logger::instance(dakt::string_view{});`.

Also done (third pass): matrix.hxx + matrix.cxx (+test; no float[4][4] ctor — d3d9 util will
convert D3DMATRIX by named members), com/object.hxx (`ComObject`, `ComObjectClamp`;
`addRefPrivate`/`releasePrivate`/`privateRefCount`/`hasLiveReferences`; counters are private,
subclasses use protected `refCount()`), com/pointer.hxx (`Com<T, Public>`, explicit raw-pointer
ctor, `makeCom<T>(args...)`, `ref()`), com/guid.hxx + guid.cxx, com/private_data.hxx +
private_data.cxx (+com test). Removed as unused: hotpatch.hxx, com/destruction_notifier,
com/data.cxx placeholder.

Also done (fourth pass): small_vector.hxx (+test; `SmallVector<T, N>` is a `pmr::vector` over
an embedded-block memory resource: no union or placement new; std container method names;
`isEmbedded()`, `kEmbeddedCapacity`; ~32 bytes larger than upstream and moves are element-wise),
sha1/sha1.hxx (`Sha1Context`, own C++ implementation, FIPS vectors) + sha1/util.hxx + util.cxx
(`Sha1Hash`; `compute(span<const Sha1Data>)`, `digest()` returns the array) (+test).

Also done: lru.hxx (`LruList`, splice-based) + lazy.hxx (atomic fast path; fixes upstream data
race) (+lazy_lru test), flush.cxx (+test: 200k comparisons against the upstream control flow).
19 tests in total, all passing; everything above builds on dev and windows-mingw.

Also done: time.hxx (`HighResolutionClock`; `getTimeFromCounter`, `getFrequency`,
`getCounter`, `getTicks`, `getVkTimeDomain`) + sleep.hxx/sleep.cxx (+time test).

**vulkan component: done.** loader.hxx/.cxx (generated tables, 315 functions; classes
`vk::LibraryLoader/InstanceLoader/DeviceLoader` + `vk::LibraryFn/InstanceFn/DeviceFn`; Win32
surface only; wine keyed-mutex entries dropped; missing library gives null functions instead of
a crash), names.hxx/.cxx (generated `case` tables), util.hxx (constants are `vk::kAccessReadMask`
etc.; `vk::extensionName`, `makeExtension(string_view)`). Tests in tests/vulkan/. CMake links
`Vulkan::Headers` and `SPIRV-Headers::SPIRV-Headers` (subdirectories added as SYSTEM).

**spirv component: done.** include.hxx (exports spirv.hpp and GLSL.std.450.h),
instruction.hxx (`SpirvInstruction`, `SpirvInstructionIterator`; hold a `span<uint32t>` of the
module), code_buffer.hxx/.cxx (`SpirvCodeBuffer`; ctors take `span<const uint32t>` /
`istream&` / `vector&&`, `putStr(string_view)`, `end()` is static). Test in tests/spirv/.
src/spirv/CMakeLists.txt added to the root build.

**util: done** (fifth pass): file.hxx/.cxx (`util::File` owns a `unique_ptr<FileIface>`; byte
spans for I/O; +test), unmap.hxx (64-bit variant only: `MemoryFilePool` stub and
`MemoryFileRegion`, uninitialized allocator-backed block; SWTOR is 64-bit so the 32-bit
memory-file pool is not ported; +test), luid.cxx (+test), gdi.hxx/.cxx (rewritten as
`gdi::createDcFromMemory`, `gdi::destroyDcFromMemory`, `gdi::setPresentRect`; D3DKMT functions
are looked up in gdi32 at run time). Removed: shared_res (D3D9Ex shared resources are not
supported), win32_compat.hxx (broken; recreate a shim only if a D3D9 file needs one on
non-Windows hosts).

**wsi component: done.** Free functions in `wsi::` (monitor.hxx, window.hxx, platform.hxx), a
Win32 implementation and a null implementation for other hosts; no driver class, no
SDL/GLFW/X11/Wayland backends, no `wsi::init/quit`, no EDID/HDR metadata (needs
libdisplay-info; D3D9 only reaches it through the dropped interop interface). Fallible getters
return `dakt::Result<T>`; `WindowState` replaces `DxvkWindowState`; unused parameters of the
Win32 backend were dropped (`resizeWindow(window, w, h)`, `setWindowMode(monitor, mode)`,
`enterFullscreenMode(monitor, window, state)`). Windows build links user32 and gdi32.

28 tests in total, all passing; everything builds on dev and windows-mingw.

**dxvk core (src/swtor-vk, headers under `<swtor-vk/...>`, types renamed Dxvk* → Swvk*,
option keys `swvk.*`): in progress.** src/swtor-vk/CMakeLists.txt lists only ported files. Done:
hash.hxx (`SwvkHashState::value()`, explicit conversion), limits.hxx (`kMaxNum...` constants
instead of an enum), recycler.hxx, access.hxx/.cxx (`SwvkAccess` index enum + `SwvkAccessFlag`
mask enum + `toFlag()`; `SwvkObjectTracker::track(void*, ReleaseFn)` and `track(Rc<T>&&)` store
{object, release function} pairs instead of placement-new'd polymorphic refs — the resource
ref in sparse/memory must be written as such a pair, one release function per access kind),
options.hxx/.cxx (`SwvkOptions`), allocator.hxx/.cxx (`SwvkPageAllocator`, `SwvkPoolAllocator`;
64-bit masks only; `getPageAllocationMask` takes a span; verified identical to upstream over
17.6M differential checks), stats.hxx (`SwvkStatCounter` k-enumerators, `kStatCounterCount`),
signal.hxx/.cxx (`SwvkSignalTracker`; fixes upstream's duplicate-entry bug), format.hxx/.cxx
(generated table `kFormatInfos`, `lookupFormatInfo`, `SwvkFormatQuery::handleType` is a flags
mask; verified identical to upstream for all 157 formats), shader_key.hxx/.cxx
(`SwvkShaderHash(stage, codeSize, span hash, span metaHash = {})`), shader_io.hxx/.cxx
(`SwvkShaderIoVar`, `SwvkShaderIo`; `getVar` returns a const reference); both verified against
upstream with 3.7M differential checks. Tests in tests/swtor-vk/. 34 tests in total, all
passing. `str::compareCaseInsensitive(sv, sv)` and `str::toLower(char)` were added back to
string.hxx (shader_io needs them).

Table generation notes: designated initializers need every field without a default written
out (`.flags = {}`), nested arrays of structs are written with typed elements and single braces
(`.planes = { SwvkPlaneFormatInfo{...}, }`), and big tables use `dakt::to_array<T>({...})` so
that the closing has a trailing comma. Wrap generated tables in `// clang-format off/on`.

Gotcha: `dakt::span(member)[i] = value;` as a statement parses as a declaration; bind the span
to a name first.

Not ported: dxvk_include.h (umbrella; every file includes what it uses), dxvk_annotation.h
(needs ID3DUserDefinedAnnotation from d3d11_1.h; decide with d3d9_annotation), openvr/openxr.

Remaining dxvk order by dependency level: gpu_event, gpu_query (need device/cmdlist), descriptor,
graphics_state, platform_exts, renderpass, util, then descriptor_info, device_filter, fence,
memory, then instance, pipelayout, sparse, ... context (11k lines), device, cs, hud.
dxbc-spirv is needed from shader_ir on. The user initialized the upstream submodules on
2026-12-25, so `~/Desktop/Repos/dxvk/subprojects/dxbc-spirv` is available to port from.

Known lint conflict ahead: d3d9 SetPrivateData gets a `const void*` that is really an
`IUnknown*` to AddRef; cppcoreguidelines-pro-type-const-cast will reject the const_cast. Ask the
user when that file is ported.

x86 code can be run on this Mac: build a test with `clang++ -target x86_64-apple-macos` and run
it with `arch -x86_64`.

API notes for later files: Thread/ConditionVariable use camelBack on every platform
(`notifyOne`, `waitFor`, `hardwareConcurrency`, `setPriority`); mutex types keep the std
Lockable names. `ConditionVariable::Lock` = `dakt::unique_lock<Mutex>`. All util header sets
are PUBLIC in src/util/CMakeLists.txt so tests can include them. Tests wrap their body in
`run()` and `main` catches everything (bugprone-exception-escape); lambdas need trailing return
types; test literals need named constants.

Then: vulkan → spirv → wsi → dxvk → dxbc-spirv (not yet in tree; upstream submodule is not
initialized in ~/Desktop/Repos/dxvk) → d3d9. `Logger::instance` is defined by the module entry
file (d3d9 main.cxx), not yet written.

Helper scripts live in the session scratchpad and may be gone; recreate from
[[d3d9-port-decisions]] (check = clang-format, build dev, ctest, clang-tidy; wintidy = clang-tidy
with MinGW target).

Open items to tell the user:
- Upstream bugs fixed in thread.hxx (Windows condition variable): `wait_until` passed
  `now - time`; `wait_for` truncated sub-ms timeouts to 0; predicate overloads returned on the
  first wake-up.
- `Thread::setPriority` on non-Linux POSIX keeps the current policy (macOS has no SCHED_IDLE).
- `include/native/windows/windows_base.h` line 17 has `#include <stindt.h>` (typo, C branch).
- gdi.hxx uses a NOLINTBEGIN for naming/narrowing that is not in the CLAUDE.md exception list.

Stand-in Windows headers (`include/native/windows`, the user's restyled copies of upstream's)
had real defects, fixed 2026-12-25: `IUnknown` had camelBack methods and a virtual destructor
(now `QueryInterface`/`AddRef`/`Release`, no destructor), `SHORT` was 1 byte, `E_NOINTERFACE`
was misspelled, plus typos in inactive branches. A probe program (sizeof of every type and
value of every constant in upstream's windows_base.h) now prints the same for both header
sets. Tell the user; if more stand-in oddities show up, compare with
`~/Desktop/Repos/dxvk/include/native/windows` first.


## Instance cluster (done 2026-12-25)

device_info.hxx/.cxx (`SwvkDeviceCapabilities`; generated by scratchpad `gen_devinfo.py` +
`devinfo_body.cxx` from upstream; feature table is a constexpr array of {extension member
pointer, accessor lambda, required, name}; no macros), adapter.hxx/.cxx (`SwvkAdapter`, cached
`info()`, `checkCompatibility()` returns optional<string>), device_filter.hxx/.cxx, instance.hxx/
.cxx (`SwvkInstance(flags, loaderProc = nullptr)`, `kVulkanApiVersion`). 35 tests pass.

- Dropped with interop: device/instance import, `queryDevice*` copy-out calls (replaced by
  `getEnabledExtensions()` / `getEnabledQueues()` spans), extension providers (instance asks
  `wsi::getInstanceExtensions()`), D3DKMT adapter handle (`kmtLocal`), LUID / device-id lookup,
  iGPU/dGPU linking, `enableExtensions`.
- `SwvkAdapter::createDevice()` is declared but NOT defined yet: define it when device is ported
  (upstream body is in dxvk_adapter.cpp; use caps.getFeatures().core, getEnabledExtensions(),
  getEnabledQueues()).
- Engine name sent to the driver stays "DXVK" (drivers key their tuning on it). Env vars:
  `SWVK_DEBUG`, `SWVK_FILTER_DEVICE_NAME`, `SWVK_FILTER_DEVICE_UUID`.
- `SwvkError` now derives from `dakt::exception` (lint: bugprone-std-exception-baseclass).
- `vk::makeStruct<T>(sType)` (zero bytes via bit_cast; value-init trips
  bugprone-invalid-enum-default-initialization for structs holding VkDriverId etc.) and
  `vk::fixedString(charArray)` are in vulkan/util.hxx. Use makeStruct for every Vulkan struct.
- tests/support/fake_vulkan.hxx is a fake driver (`test::fake::driver()`, `Device`,
  `getInstanceProcAddr`) for instance-level tests; extend it with device functions later.
- Lint notes: private members are `m_lower_case`; std::array with runtime index needs span;
  `scoped_lock` not `lock_guard`; no constant-seeded RNG in tests; VkBool32 members after
  struct members (padding check); enum base type must be the smallest that fits.
- `SWVK_VERSION` compile definition comes from src/swtor-vk/CMakeLists.txt.

## Leaf files after the instance cluster (2026-12-25)

renderpass.hxx and util.hxx/.cxx (`swvk::util::` image/mapping/blend helpers) are done; util was
verified against upstream with 4.06M differential checks; 36 tests pass. API changes:
`packImageData` takes byte spans instead of raw pointers; `SwvkBuiltInShaderStage` holds a
`span<const uint32t>`; `SwvkBuiltInGraphicsState::dynamicStates` is a span. VkClearColorValue
(a union) is read/written whole with `bit_cast` to `array<float,4>` / `array<uint32t,4>`.

descriptor.h is NOT ported yet: `DxvkLegacyDescriptor` is a union whose members' addresses go to
vkUpdateDescriptorSets; decide its form (variant vs. struct) when porting its users
(descriptor_info, pipelayout, context).

Patching tip: clang-format here aligns declarations even across a blank line into the next
function header (`void      checkX(`); put a `///` comment before the first function after a
constant, and locate functions with regex (`void\s+name`) or rewrite whole functions.
Next leaves: graphics_state.h (format, limits), then descriptor/bind_mask/constant_state need
buffer/image/sampler, which need device/memory: the big device cluster comes after that.

## Pause point 2026-12-25 (user is moving the work to a Windows PC)

graphics_state.hxx is done (`SwvkIaInfo` ... `SwvkGraphicsPipelineStateInfo`,
`SwvkPipelineVariantTable`); 37 tests pass, dev + windows-mingw builds and lint clean. The
pipeline state has explicit `reserved` members instead of memset: it must keep
`has_unique_object_representations` (static_assert) because eq/hash work on raw bytes; size is
416 bytes as upstream. graphics_state was NOT differentially tested against upstream (only the
in-repo test); do that if anything looks off.

Not transferred by a repo copy: this memory directory, and the scratchpad helpers (check.sh,
wintidy.sh, gen_devinfo.py + devinfo_body.cxx, the diff/ harnesses). They can be recreated; the
generated device_info files are in the repo and can be edited by hand from now on.

Next: descriptor.h (union decision), then the device cluster (device, memory, buffer, image,
sampler, cmdlist, barrier, sparse, descriptor_info, pipelayout ...), which is mutually
dependent and has to be ported together. `SwvkAdapter::createDevice()` is still undefined.

## Handoff (2026-12-25)

The Ralph loop was cancelled at iteration 9 on the user's "stop". Helper scripts now live in the
repo under `tools/port/` (check.sh, wintidy.sh, devinfo generator, diff harnesses with run.sh;
all verified from there), copies of these notes are in `tools/port/notes/`, and
`docs/PORT_HANDOFF.md` is the handoff document for the agent continuing on the user's Windows PC.
Keep that document current when the status changes.
