/// @file common_buffer_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how buffers are described, created, locked and uploaded, on the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <config/config.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/state.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using Type     = D3D9CommonBufferType;
using MapMode  = D3D9CommonBufferMapMode;
using test::DeviceSetup;

constexpr UINT  kSize    = 256U;
constexpr DWORD kDynamic = D3DUSAGE_DYNAMIC;
constexpr DWORD kWrite   = D3DUSAGE_WRITEONLY;

constexpr auto  kPools   = dakt::to_array<D3DPOOL>(
  {D3DPOOL_DEFAULT, D3DPOOL_MANAGED, D3DPOOL_SYSTEMMEM, D3DPOOL_SCRATCH, kD3DPoolManagedEx});

/// @brief Creates a device of the backend with frontend options
auto createDevice(const char* config) -> Rc<SwvkDevice> {
  if (*config == '\0') {
    return fake::createDevice({});
  }

  // Describes the physical device, which the second instance finds as well
  const Rc<SwvkDevice> First = fake::createDevice({});
  ::SetEnvironmentVariableA("SWVK_CONFIG", config);

  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// Buffers keep the memory that the application writes to, as upstream's
constexpr const char* kKeepCopies = "d3d9.releaseBufferCopies = False";

/// @returns Options without a configuration
auto defaultOptions() -> D3D9Options {
  return {nullptr, Config()};
}

/// @returns Every buffer copy that was recorded, oldest first in each command buffer
auto findCopies() -> dakt::vector<dakt::string> {
  dakt::vector<dakt::string> result;

  for (const auto& pool : fake::state().pools) {
    for (const auto& buffer : pool->buffers) {
      dakt::ranges::copy_if(
        buffer->commands, dakt::back_inserter(result), [](const dakt::string& command) -> bool {
          return command.starts_with("CopyBuffer2");
        });
    }
  }

  return result;
}

/// @returns Whether a buffer with a staging buffer was uploaded since the last call
auto takeUpload(D3D9CommonBuffer& buffer) -> bool {
  const bool bUploaded = buffer.getMappingBufferSequenceNumber() != 0U;
  buffer.trackMappingBufferSequenceNumber(0U);
  return bUploaded;
}

/// @returns The usage of a buffer without what the backend adds to every buffer
auto usageOf(const SwvkBuffer& buffer) -> VkBufferUsageFlags {
  return buffer.info().usage
         & ~static_cast<VkBufferUsageFlags>(VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
}

/// @returns The pointer that a lock gives out, or null if it fails
auto lock(D3D9CommonBuffer& buffer, UINT offset, UINT size, DWORD flags) -> void* {
  void*         pData  = nullptr;
  const HRESULT Result = buffer.lock(offset, size, &pData, flags);
  return SUCCEEDED(Result) ? pData : nullptr;
}

auto isRange(const D3D9Range& range, uint32t min, uint32t max) -> bool {
  return range.min == min && range.max == max;
}

void checkRange(test::Checker& checker) {
  constexpr D3D9Range kFirst  = {.min = 40U, .max = 60U};
  constexpr D3D9Range kSecond = {.min = 100U, .max = 120U};

  D3D9Range           range;
  checker.check(range.isDegenerate() && range.length() == 0U, "empty at first");

  range.conjoin(kSecond);
  checker.check(isRange(range, kSecond.min, kSecond.max), "an empty range takes over the other");
  range.conjoin(kFirst);
  checker.check(isRange(range, kFirst.min, kSecond.max), "with the gap between the two");
  range.conjoin({.min = kFirst.max, .max = kSecond.min});
  checker.check(isRange(range, kFirst.min, kSecond.max), "nothing new");

  range.clear();
  checker.check(range.isDegenerate() && isRange(range, 0U, 0U), "cleared");
}

void checkValidation(test::Checker& checker) {
  constexpr auto kUsages  = dakt::to_array<DWORD>({0U,
                                                   D3DUSAGE_DYNAMIC,
                                                   D3DUSAGE_WRITEONLY,
                                                   D3DUSAGE_SOFTWAREPROCESSING,
                                                   D3DUSAGE_POINTS,
                                                   D3DUSAGE_RENDERTARGET,
                                                   D3DUSAGE_DEPTHSTENCIL,
                                                   D3DUSAGE_AUTOGENMIPMAP});
  constexpr auto kFormats = dakt::to_array<D3D9Format>(
    {D3D9Format::kVertexData, D3D9Format::kIndex16, D3D9Format::kIndex32, D3D9Format::kUnknown});
  constexpr DWORD kInvalid = D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL | D3DUSAGE_AUTOGENMIPMAP;

  for (const D3DPOOL Pool : kPools) {
    for (const DWORD dwFirst : kUsages) {
      for (const DWORD dwSecond : kUsages) {
        for (const D3D9Format Format : kFormats) {
          for (const bool bExtended : {false, true}) {
            D3D9BufferDesc desc;
            desc.size           = 1U;
            desc.usage          = dwFirst | dwSecond;
            desc.format         = Format;
            desc.pool           = Pool;

            const bool bDynamic = (desc.usage & D3DUSAGE_DYNAMIC) != 0U;
            const bool bPool =
              Pool != D3DPOOL_SCRATCH && (Pool != D3DPOOL_MANAGED || (!bExtended && !bDynamic));
            const bool bValid = bPool && (desc.usage & kInvalid) == 0U;

            checker.check(D3D9CommonBuffer::validateBufferProperties(desc, bExtended)
                            == (bValid ? D3D_OK : D3DERR_INVALIDCALL),
                          "pool and usage");

            desc.size = 0U;
            checker.check(D3D9CommonBuffer::validateBufferProperties(desc, bExtended)
                            == D3DERR_INVALIDCALL,
                          "no size");
          }
        }
      }
    }
  }
}

void checkMapMode(test::Checker& checker) {
  D3D9Options options = defaultOptions();

  for (const bool bAllowed : {false, true}) {
    options.allowDirectBufferMapping = bAllowed;

    for (const D3DPOOL Pool : kPools) {
      for (const DWORD dwUsage : {DWORD{0U}, kWrite, kDynamic, kDynamic | kWrite}) {
        const bool bDirect = bAllowed && Pool == D3DPOOL_DEFAULT && (dwUsage & kDynamic) != 0U;
        checker.check(D3D9CommonBuffer::determineMapMode({.usage = dwUsage, .pool = Pool}, options)
                        == (bDirect ? MapMode::kDirect : MapMode::kBuffer),
                      "only dynamic buffers in the default pool are mapped directly");
      }
    }
  }
}

void checkResolveLock(test::Checker& checker) {
  constexpr UINT      kOffset = 16U;
  constexpr UINT      kLength = 32U;
  constexpr D3D9Range kPart   = {.min = kOffset, .max = kOffset + kLength};
  constexpr D3D9Range kAll    = {.min = 0U, .max = kSize};

  /// @brief A lock of 32 bytes at offset 16, and what it has to become
  struct Row {
      D3DPOOL   pool     = D3DPOOL_DEFAULT;
      DWORD     usage    = 0U;
      DWORD     flags    = 0U;
      DWORD     expected = 0U;
      D3D9Range range;
  };

  constexpr DWORD kDiscard = D3DLOCK_DISCARD;
  constexpr DWORD kKeep    = D3DLOCK_NOOVERWRITE;
  constexpr DWORD kRead    = D3DLOCK_READONLY;
  constexpr DWORD kNoDirty = D3DLOCK_NO_DIRTY_UPDATE;
  constexpr DWORD kNoWait  = D3DLOCK_DONOTWAIT;

  const auto      Rows     = dakt::to_array<Row>({
   {      .pool = D3DPOOL_DEFAULT,.usage = kDynamic,.flags = 0U,.expected = 0U,.range = kPart                                                                                              },
   {  .pool     = D3DPOOL_DEFAULT,
    .usage    = kDynamic,
    .flags    = kDiscard,
    .expected = kDiscard,
    .range    = kAll                                                                                         },
   {      .pool = D3DPOOL_DEFAULT,       .usage = 0U, .flags = kDiscard, .expected = kDiscard,  .range = kAll},
   {      .pool = D3DPOOL_DEFAULT, .usage = kDynamic,    .flags = kKeep,    .expected = kKeep, .range = kPart},
   {  .pool     = D3DPOOL_DEFAULT,
    .usage    = kDynamic,
    .flags    = kDiscard | kKeep,
    .expected = kKeep,
    .range    = kPart                                                                                        },
   {  .pool     = D3DPOOL_DEFAULT,
    .usage    = kDynamic,
    .flags    = kDiscard | kRead,
    .expected = 0U,
    .range    = kPart                                                                                        },
   {      .pool = D3DPOOL_DEFAULT, .usage = kDynamic,    .flags = kRead,       .expected = 0U, .range = kPart},
   {      .pool = D3DPOOL_DEFAULT, .usage = kDynamic,  .flags = kNoWait,       .expected = 0U, .range = kPart},
   {      .pool = D3DPOOL_DEFAULT,       .usage = 0U,  .flags = kNoWait,  .expected = kNoWait, .range = kPart},
   {      .pool = D3DPOOL_DEFAULT,       .usage = 0U, .flags = kNoDirty, .expected = kNoDirty, .range = kPart},
   {      .pool = D3DPOOL_MANAGED,       .usage = 0U,    .flags = kRead,    .expected = kRead,    .range = {}},
   {      .pool = D3DPOOL_MANAGED,       .usage = 0U, .flags = kNoDirty, .expected = kNoDirty,    .range = {}},
   {  .pool     = D3DPOOL_MANAGED,
    .usage    = 0U,
    .flags    = kDiscard | kKeep,
    .expected = 0U,
    .range    = kPart                                                                                        },
   {    .pool = kD3DPoolManagedEx,       .usage = 0U,    .flags = kRead,    .expected = kRead,    .range = {}},
   {.pool     = D3DPOOL_SYSTEMMEM,
    .usage    = kDynamic,
    .flags    = kDiscard,
    .expected = 0U,
    .range    = kPart                                                                                        },
   {    .pool = D3DPOOL_SYSTEMMEM,       .usage = 0U,    .flags = kRead,       .expected = 0U, .range = kPart},
   {    .pool = D3DPOOL_SYSTEMMEM,       .usage = 0U, .flags = kNoDirty, .expected = kNoDirty,    .range = {}},
  });

  D3D9Options     options  = defaultOptions();
  const auto      Resolve  = [&options](const Row& row, bool isLost) -> D3D9BufferLock {
    return D3D9CommonBuffer::resolveLock({.size = kSize, .usage = row.usage, .pool = row.pool},
                                         kOffset,
                                         kLength,
                                         row.flags,
                                         options,
                                         isLost);
  };

  for (const Row& row : Rows) {
    const D3D9BufferLock Lock = Resolve(row, false);
    checker.check(Lock.flags == row.expected, "flags that have an effect");
    checker.check(isRange(Lock.dirtyRange, row.range.min, row.range.max), "dirty range");
  }

  const Row  Discard = {.usage = kDynamic, .flags = kDiscard, .range = {}};
  const auto IsPart  = [&checker](const D3D9BufferLock& lock, dakt::string_view what) -> void {
    checker.check(lock.flags == 0U && isRange(lock.dirtyRange, kPart.min, kPart.max), what);
  };

  IsPart(Resolve(Discard, true), "no discard on a lost device");
  options.allowDiscard = false;
  IsPart(Resolve(Discard, false), "no discard if it is not allowed");

  options.ignoreDefaultBufferLockRange = true;
  checker.check(isRange(Resolve({}, false).dirtyRange, kAll.min, kAll.max),
                "the option to ignore the range");
}

void checkLockBounds(test::Checker& checker) {
  constexpr UINT    kLast   = kSize - 1U;
  constexpr UINT    kHuge   = 0xFFFF'FFFFU;

  const D3D9Options Options = defaultOptions();
  const auto        Range   = [&Options](UINT offset, UINT size) -> D3D9Range {
    return D3D9CommonBuffer::resolveLock({.size = kSize}, offset, size, 0U, Options, false)
      .dirtyRange;
  };

  checker.check(isRange(Range(kLast, 0U), 0U, kSize), "size 0 is everything, at any offset");
  checker.check(isRange(Range(kLast, 1U), kLast, kSize), "the last byte");
  checker.check(isRange(Range(kLast, 2U), kLast, kSize), "cut off at the end");
  checker.check(isRange(Range(1U, kHuge), 1U, kSize), "a size that overflows");

  for (const uint32t Offset : {kSize, kSize + 1U, kHuge}) {
    checker.check(Range(Offset, 1U).isDegenerate() && Range(Offset, kHuge).isDegenerate(),
                  "nothing to upload behind the end");
  }
}

/// @brief What every buffer of a type has, whatever the map mode is
struct TypeInfo {
    D3DRESOURCETYPE    type   = D3DRTYPE_VERTEXBUFFER;
    VkBufferUsageFlags usage  = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VkAccessFlags      access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
};

/// @brief Checks the only buffer of the backend for a directly mapped one
/// @param isReadable Whether the application may read from it
void checkDirectBuffer(test::Checker&          checker,
                       const D3D9CommonBuffer& buffer,
                       const TypeInfo&         type,
                       bool                    isReadable) {
  const Rc<SwvkBuffer>&       Real       = buffer.getBuffer(Type::kReal);
  const VkAccessFlags         HostAccess = isReadable ? VK_ACCESS_HOST_READ_BIT : 0U;
  const VkMemoryPropertyFlags Memory =
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
    | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
    | (isReadable ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  checker.check(
    buffer.getBuffer(Type::kStaging) == nullptr && buffer.getBuffer(Type::kMapping) == Real,
    "a directly mapped buffer is the only one");
  checker.check(usageOf(*Real) == type.usage, "usage, directly mapped");
  checker.check(Real->info().stages
                  == (VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_HOST_BIT),
                "stages, directly mapped");
  checker.check(Real->info().access == (type.access | VK_ACCESS_HOST_WRITE_BIT | HostAccess),
                "access, directly mapped");
  checker.check(Real->memFlags() == Memory, "memory, directly mapped");
  checker.check(!buffer.hasSequenceNumber()
                  && buffer.getMappingBufferSequenceNumber()
                  == SwvkCsThread::kSynchronizeAll,
                "uses are not tracked");
}

/// @brief Checks the two buffers of the backend for one that is not directly mapped
/// @param isReadable Whether the application may read from it
void checkStagedBuffer(test::Checker&          checker,
                       const D3D9CommonBuffer& buffer,
                       const TypeInfo&         type,
                       bool                    isReadable) {
  constexpr VkMemoryPropertyFlags kMemory    = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                               | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                               | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

  const Rc<SwvkBuffer>&           Real       = buffer.getBuffer(Type::kReal);
  const Rc<SwvkBuffer>&           Staging    = buffer.getBuffer(Type::kStaging);
  const VkAccessFlags             HostAccess = isReadable ? VK_ACCESS_HOST_READ_BIT : 0U;

  checker.check(Staging != nullptr && buffer.getBuffer(Type::kMapping) == Staging,
                "the staging buffer is mapped");
  checker.check(usageOf(*Real) == (type.usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT), "usage");
  checker.check(Real->info().stages
                  == (VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT),
                "stages");
  checker.check(Real->info().access == (type.access | VK_ACCESS_TRANSFER_WRITE_BIT), "access");
  checker.check(Real->memFlags() == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "memory");

  checker.check(Staging->info().size
                  == kSize
                  && usageOf(*Staging)
                  == VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                  && Staging->info().stages
                  == (VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT),
                "staging buffer");
  checker.check(Staging->info().access
                  == (VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | HostAccess),
                "access to the staging buffer");
  checker.check(Staging->memFlags() == kMemory, "memory of the staging buffer");
  checker.check(buffer.getMappingBufferSequenceNumber() == 0U, "not used yet");
}

/// @brief Checks a new buffer
void checkNewBuffer(test::Checker&        checker,
                    const DeviceSetup&    setup,
                    const TypeInfo&       type,
                    const D3D9BufferDesc& desc) {
  const bool bDefault = desc.pool == D3DPOOL_DEFAULT;

  if (bDefault) {
    setup->incrementLosableCounter();
  }

  const D3D9CommonBuffer Buffer(setup.device(), desc);
  const bool             bWriteOnly = (desc.usage & kWrite) != 0U;

  checker.check(Buffer.getBuffer(Type::kReal)->info().size == kSize, "size of the buffer");

  if (Buffer.getMapMode() == MapMode::kDirect) {
    checkDirectBuffer(
      checker, Buffer, type, !bWriteOnly || setup->getOptions().cachedWriteOnlyBuffers);
  } else {
    checkStagedBuffer(checker, Buffer, type, !bWriteOnly);
  }

  checker.check(isRange(Buffer.dirtyRange(), 0U, bDefault ? 0U : kSize),
                "all of a buffer in system memory is dirty at first");
  checker.check(Buffer.needsUpload() == !bDefault, "upload before a draw");
  checker.check(Buffer.doPerDrawUpload()
                  == (desc.pool == D3DPOOL_SYSTEMMEM && (desc.usage & kDynamic) != 0U),
                "upload at every draw");
  checker.check(Buffer.getMappedSlice() == Buffer.getBuffer(Type::kMapping)->storage(),
                "mapped memory");
}

/// @brief Checks which buffers of the backend are created for a description
void checkCreation(test::Checker& checker, const DeviceSetup& setup) {
  constexpr TypeInfo kVertex;
  constexpr TypeInfo kIndex = {
   .type   = D3DRTYPE_INDEXBUFFER,
   .usage  = VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
   .access = VK_ACCESS_INDEX_READ_BIT,
  };

  for (const TypeInfo& type : {kVertex, kIndex}) {
    for (const D3DPOOL Pool : {D3DPOOL_DEFAULT, D3DPOOL_MANAGED, D3DPOOL_SYSTEMMEM}) {
      for (const DWORD dwUsage : {DWORD{0U}, kWrite, kDynamic, kDynamic | kWrite}) {
        checkNewBuffer(
          checker, setup, type, {.type = type.type, .size = kSize, .usage = dwUsage, .pool = Pool});
      }
    }
  }

  checker.check(setup->getLosableCounter() == 0U, "destroyed buffers do not block a reset");
}

void checkSlices(test::Checker& checker, const DeviceSetup& setup) {
  constexpr VkDeviceSize      kOffset = 100U;

  const Com<D3D9VertexBuffer> Object  = setup.createBuffer(kSize, 0U);
  const D3D9CommonBuffer&     buffer  = Object->getCommonBuffer();
  const Rc<SwvkBuffer>&       Real    = buffer.getBuffer(Type::kReal);

  checker.check(buffer.getBufferSlice(Type::kReal).matches(SwvkBufferSlice(Real)), "whole buffer");
  checker.check(buffer.getBufferSlice(Type::kReal, kOffset)
                  .matches(SwvkBufferSlice(Real, kOffset, kSize - kOffset)),
                "the rest of a buffer");
  checker.check(
    buffer.getBufferSlice(Type::kReal, kOffset, 4U).matches(SwvkBufferSlice(Real, kOffset, 4U)),
    "a part of a buffer");
  checker.check(buffer.getBufferSlice(Type::kReal, kOffset, kSize)
                  .matches(SwvkBufferSlice(Real, kOffset, kSize - kOffset)),
                "cut off at the end");
  checker.check(!buffer.getBufferSlice(Type::kReal, kSize).defined()
                  && !buffer.getBufferSlice(Type::kReal, kSize + 1U).defined()
                  && !buffer.getBufferSlice(Type::kReal, 0U, 0U).defined(),
                "nothing left");
}

/// @brief Locks a buffer that is written through a staging buffer
void checkStagedLock(test::Checker& checker, const DeviceSetup& setup) {
  constexpr UINT              kOffset = 64U;
  constexpr UINT              kLength = 32U;

  const Com<D3D9VertexBuffer> Object  = setup.createBuffer(kSize, kWrite);
  D3D9CommonBuffer&           buffer  = Object->getCommonBuffer();

  void*                       pBase   = lock(buffer, 0U, 0U, 0U);
  checker.check(pBase == buffer.getMappedSlice()->mapPtr(), "the start of the mapped memory");
  checker.check(buffer.getLockCount() == 1U && isRange(buffer.dirtyRange(), 0U, kSize),
                "locked as a whole");
  checker.check(!buffer.needsUpload(), "uploaded by the unlock and not by a draw");

  checker.check(buffer.unlock() == D3D_OK && buffer.getLockCount() == 0U, "unlocked");
  checker.check(buffer.dirtyRange().isDegenerate() && takeUpload(buffer), "and uploaded");
  checker.check(buffer.unlock() == D3D_OK && buffer.getLockCount() == 0U && !takeUpload(buffer),
                "an unlock without a lock");

  // Nested locks are uploaded together
  checker.check(lock(buffer, kOffset, kLength, 0U)
                  == dakt::next(static_cast<char*>(pBase), kOffset),
                "the pointer starts at the offset");
  checker.check(lock(buffer, 0U, 1U, D3DLOCK_DISCARD) == pBase,
                "the staging buffer is idle, so there is nothing to discard");
  checker.check(buffer.unlock() == D3D_OK && buffer.getLockCount() == 1U && !takeUpload(buffer),
                "still locked once");
  checker.check(buffer.unlock() == D3D_OK && takeUpload(buffer), "the last unlock uploads");

  checker.check(
    lock(buffer, kOffset, kLength, 0U) != nullptr && lock(buffer, 1U, 1U, 0U) != nullptr,
    "two parts");
  checker.check(isRange(buffer.dirtyRange(), 1U, kOffset + kLength), "merged into one range");
  checker.check(buffer.unlock() == D3D_OK && buffer.unlock() == D3D_OK && takeUpload(buffer),
                "one upload");

  // The range that is copied
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  const SwvkResourceBufferInfo Slice = buffer.getBuffer(Type::kReal)->getSliceInfo();
  const dakt::string Region = dakt::format("{}, {}}}", Slice.offset + 1U, kOffset + kLength - 1U);
  checker.check(dakt::ranges::any_of(findCopies(),
                                     [&Region](const dakt::string& command) -> bool {
                                       return command.contains(Region);
                                     }),
                "only the dirty range is copied");

  // Nothing behind the end is read or written
  checker.check(lock(buffer, kSize, 4U, 0U)
                  == dakt::next(static_cast<char*>(pBase), kSize)
                  && buffer.unlock()
                  == D3D_OK
                  && !takeUpload(buffer),
                "a lock behind the end uploads nothing");

  checker.check(buffer.lock(0U, 0U, nullptr, 0U)
                  == D3DERR_INVALIDCALL
                  && buffer.getLockCount()
                  == 0U
                  && buffer.dirtyRange().isDegenerate(),
                "a lock without an output changes nothing");
}

/// @brief Locks a buffer that is mapped directly
void checkDirectLock(test::Checker& checker, const DeviceSetup& setup) {
  const Com<D3D9VertexBuffer> Object = setup.createBuffer(kSize, kDynamic | kWrite);
  D3D9CommonBuffer&           buffer = Object->getCommonBuffer();
  const Rc<SwvkBuffer>&       Real   = buffer.getBuffer(Type::kReal);

  void*                       pFirst = lock(buffer, 0U, 0U, 0U);
  checker.check(pFirst == Real->mapPtr(0U), "the memory of the real buffer");
  checker.check(buffer.unlock() == D3D_OK, "nothing to upload");
  checker.check(!buffer.needsUpload(), "not at a draw either");

  void* pSecond = lock(buffer, 0U, 0U, D3DLOCK_DISCARD);
  checker.check(pSecond != nullptr && pSecond != pFirst, "a discard gives new memory");
  checker.check(lock(buffer, 4U, 4U, D3DLOCK_NOOVERWRITE)
                  == dakt::next(static_cast<char*>(pSecond), 4),
                "no overwrite keeps the memory");
  checker.check(buffer.unlock() == D3D_OK && buffer.unlock() == D3D_OK, "unlocked twice");

  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  checker.check(Real->mapPtr(0U) == pSecond && buffer.getMappedSlice() == Real->storage(),
                "the context gave the memory to the buffer");
  checker.check(lock(buffer, 0U, 0U, 0U) == pSecond && buffer.unlock() == D3D_OK,
                "a lock without flags keeps the memory");

  // Not in use by the GPU, so the wait returns
  checker.check(lock(buffer, 0U, 0U, D3DLOCK_DONOTWAIT) == pSecond && buffer.unlock() == D3D_OK,
                "do not wait is ignored");
}

/// @brief Checks what happens if the GPU wrote to the staging buffer
void checkReadback(test::Checker& checker, const DeviceSetup& setup) {
  const Com<D3D9VertexBuffer> Object  = setup.createBuffer(kSize, 0U);
  D3D9CommonBuffer&           buffer  = Object->getCommonBuffer();
  const Rc<SwvkBuffer>&       Staging = buffer.getBuffer(Type::kStaging);

  buffer.setNeedsReadback(true);
  Staging->acquire(SwvkAccess::kWrite);

  void* pData = nullptr;
  checker.check(buffer.lock(0U, 0U, &pData, D3DLOCK_DONOTWAIT)
                  == D3DERR_WASSTILLDRAWING
                  && pData
                  == nullptr
                  && buffer.getLockCount()
                  == 0U
                  && buffer.needsReadback(),
                "still in use");
  checker.check(lock(buffer, 0U, 0U, D3DLOCK_NOOVERWRITE) != nullptr && buffer.needsReadback(),
                "no overwrite does not wait");

  Staging->release(SwvkAccess::kWrite);
  checker.check(lock(buffer, 0U, 0U, D3DLOCK_DONOTWAIT) != nullptr && !buffer.needsReadback(),
                "idle");

  buffer.setNeedsReadback(true);
  const void* pOld = buffer.getMappedSlice()->mapPtr();
  checker.check(lock(buffer, 0U, 0U, D3DLOCK_DISCARD) != pOld && !buffer.needsReadback(),
                "a discard gives the staging buffer new memory");

  for (uint32t i = 0U; i < 3U; i++) {
    checker.check(buffer.unlock() == D3D_OK, "unlock");
  }

  checker.check(buffer.getLockCount() == 0U, "all unlocked");
}

/// @brief Checks the pools whose buffers are uploaded at draw time
void checkOtherPools(test::Checker& checker, const DeviceSetup& setup) {

  for (const D3DPOOL Pool : {D3DPOOL_MANAGED, kD3DPoolManagedEx, D3DPOOL_SYSTEMMEM}) {
    const Com<D3D9VertexBuffer> Object   = setup.createBuffer(kSize, 0U, Pool);
    D3D9CommonBuffer&           buffer   = Object->getCommonBuffer();
    const bool                  bManaged = Pool != D3DPOOL_SYSTEMMEM;

    checker.check(lock(buffer, 0U, 0U, 0U) != nullptr && buffer.unlock() == D3D_OK, "lock");
    checker.check(!takeUpload(buffer) && buffer.needsUpload(), "unlock does not upload");

    Object->PreLoad();
    checker.check(takeUpload(buffer) == bManaged && buffer.needsUpload() == !bManaged,
                  "only managed buffers can be preloaded");
    Object->PreLoad();
    checker.check(!takeUpload(buffer), "nothing left to preload");

    setup->flushBuffer(buffer);
    static_cast<void>(takeUpload(buffer));
    checker.check(lock(buffer, 0U, 0U, D3DLOCK_READONLY) != nullptr, "read-only lock");
    checker.check(buffer.needsUpload()
                    == !bManaged
                    && ((buffer.getMapFlags() & D3DLOCK_READONLY) != 0U)
                    == bManaged,
                  "read-only locks of managed buffers dirty nothing");
    checker.check(
      lock(buffer, 0U, 0U, 0U) != nullptr && (buffer.getMapFlags() & D3DLOCK_READONLY) == 0U,
      "one more lock, for writing");
    checker.check(buffer.unlock() == D3D_OK && buffer.unlock() == D3D_OK, "unlock both");
    checker.check(buffer.getMapFlags() == 0U, "no flags are left");
  }
}

void checkSlotTracking(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint16t                                       kFirstSlots = 0x8005U;
  constexpr uint16t                                       kOtherSlot  = 0x0002U;

  const Com<D3D9VertexBuffer>                             First  = setup.createBuffer(kSize, 0U);
  const Com<D3D9VertexBuffer>                             Second = setup.createBuffer(kSize, 0U);

  dakt::array<D3D9VertexBufferBinding, caps::kMaxStreams> bindings;
  bindings[0U].vertexBuffer    = First.ptr();
  bindings[1U].vertexBuffer    = Second.ptr();
  bindings[2U].vertexBuffer    = First.ptr();
  // Not in the mask of bound slots
  bindings[3U].vertexBuffer    = First.ptr();
  bindings.back().vertexBuffer = First.ptr();

  D3D9VbSlotTracking tracking;
  tracking.bound = kFirstSlots | kOtherSlot;

  tracking.markNeedsUpload(bindings, First->getCommonBuffer());
  checker.check(tracking.needsUpload == kFirstSlots, "every slot with the buffer");
  tracking.markNeedsUpload(bindings, Second->getCommonBuffer());
  checker.check(tracking.needsUpload == (kFirstSlots | kOtherSlot), "one more buffer");
}

/// @brief Locks far more memory than may be in flight
void checkThrottling(test::Checker& checker, const DeviceSetup& setup) {
  constexpr UINT              kLargeSize = 4U << 20U;
  constexpr uint32t           kLocks     = 100U;

  const Com<D3D9VertexBuffer> Dynamic    = setup.createBuffer(kLargeSize, kDynamic | kWrite);
  const Com<D3D9VertexBuffer> Static     = setup.createBuffer(kLargeSize, kWrite);
  D3D9CommonBuffer&           direct     = Dynamic->getCommonBuffer();
  D3D9CommonBuffer&           staged     = Static->getCommonBuffer();
  bool                        bAll       = true;

  for (uint32t i = 0U; i < kLocks; i++) {
    bAll = lock(direct, 0U, 0U, D3DLOCK_DISCARD)
           != nullptr
           && direct.unlock()
           == D3D_OK
           // Not all of it, so that the context does not allocate even more to avoid a barrier
           && lock(staged, 0U, kLargeSize / 2U, 0U)
           != nullptr
           && staged.unlock()
           == D3D_OK
           && bAll;
  }

  checker.check(bAll, "600 MiB pass through a device with less memory");
}

/// @brief Checks a discard for which there is no memory
void checkOutOfMemory(test::Checker& checker, const DeviceSetup& setup) {
  // Does not fit into the host memory of the fake device a second time
  constexpr UINT              kHugeSize = 40U << 20U;

  const Com<D3D9VertexBuffer> Object    = setup.createBuffer(kHugeSize, kDynamic);
  D3D9CommonBuffer&           buffer    = Object->getCommonBuffer();
  const void*                 pBefore   = lock(buffer, 0U, 0U, 0U);

  checker.check(pBefore != nullptr && lock(buffer, 0U, 0U, D3DLOCK_DISCARD) == pBefore,
                "the buffer keeps its memory if there is none left");
  checker.check(buffer.unlock() == D3D_OK && buffer.unlock() == D3D_OK, "unlock");
}

void checkOptions(test::Checker& checker) {
  {
    const DeviceSetup Setup(createDevice(""));
    checkOutOfMemory(checker, Setup);
  }

  {
    const DeviceSetup           Setup(createDevice("d3d9.forceDrawTimeBufferUpload = True"));
    const Com<D3D9VertexBuffer> Object = Setup.createBuffer(kSize, 0U);
    D3D9CommonBuffer&           buffer = Object->getCommonBuffer();

    checker.check(lock(buffer, 0U, 0U, 0U) != nullptr && buffer.unlock() == D3D_OK, "lock");
    checker.check(!takeUpload(buffer) && buffer.needsUpload(), "left to the draw");
  }

  {
    const DeviceSetup Setup(
      createDevice("d3d9.releaseBufferCopies = False; d3d9.cachedWriteOnlyBuffers = True"));
    checkCreation(checker, Setup);
  }

  {
    const DeviceSetup Setup(
      createDevice("d3d9.releaseBufferCopies = False; d3d9.allowDirectBufferMapping = False"));
    checkCreation(checker, Setup);

    const Com<D3D9VertexBuffer> Object = Setup.createBuffer(kSize, kDynamic);
    checker.check(Object->getCommonBuffer().getMapMode() == MapMode::kBuffer, "never direct");
  }

  {
    // Never submits on its own, but has to when it runs out of staging memory
    const DeviceSetup Setup(createDevice("d3d9.reproducibleCommandStream = True"));
    checkThrottling(checker, Setup);
  }
}

/// @brief Locks buffers whose copy only exists while they are locked
void checkReleasedCopies(test::Checker& checker) {
  constexpr UINT              kLarge     = 4'096U;
  constexpr UINT              kOffset    = 64U;
  constexpr uint32t           kReadbacks = 16U;
  const DeviceSetup           Setup(createDevice(""));

  const Com<D3D9VertexBuffer> Object = Setup.createBuffer(kLarge, kWrite);
  D3D9CommonBuffer&           buffer = Object->getCommonBuffer();

  checker.check(!buffer.hasCopy() && buffer.getBuffer(Type::kStaging) == nullptr,
                "a new buffer has no copy");
  checker.check((usageOf(*buffer.getBuffer(Type::kReal)) & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) != 0U,
                "its contents can be read back");

  // Two locks at a time share the copy
  void* pBase = lock(buffer, 0U, 0U, 0U);
  checker.check(pBase
                  != nullptr
                  && dakt::ranges::all_of(dakt::span(static_cast<const uint8t*>(pBase), kLarge),
                                          [](uint8t value) -> bool { return value == 0U; }),
                "a new buffer is full of zeroes");
  checker.check(lock(buffer, kOffset, 4U, 0U) == dakt::next(static_cast<char*>(pBase), kOffset),
                "the second lock gets the same memory");
  checker.check(buffer.unlock() == D3D_OK && buffer.hasCopy() && !takeUpload(buffer),
                "locked once more");
  checker.check(buffer.unlock() == D3D_OK && takeUpload(buffer) && !buffer.hasCopy(),
                "uploaded and released");
  checker.check(buffer.unlock() == D3D_OK, "an unlock without a lock");

  // Nothing of the contents is needed
  Setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  const usize Copies = findCopies().size();
  checker.check(lock(buffer, 0U, 0U, D3DLOCK_DISCARD)
                  != nullptr
                  && !takeUpload(buffer)
                  && buffer.unlock()
                  == D3D_OK
                  && !buffer.hasCopy(),
                "a discard does not read back");
  Setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  checker.check(findCopies().size() == Copies + 1U, "one copy, which is the upload");

  // Whoever wants the contents gets them, and keeps the copy from then on
  checker.check(lock(buffer, kOffset, 4U, 0U) != nullptr && takeUpload(buffer),
                "a lock without a discard reads back");
  checker.check(buffer.unlock() == D3D_OK && buffer.hasCopy(), "the copy stays");
  checker.check(lock(buffer, 0U, 0U, 0U)
                  == buffer.getMappedSlice()->mapPtr()
                  && buffer.unlock()
                  == D3D_OK
                  && buffer.hasCopy(),
                "and is used again");

  // A lock that changes nothing
  const Com<D3D9VertexBuffer> Other = Setup.createBuffer(kLarge, 0U);
  D3D9CommonBuffer&           other = Other->getCommonBuffer();
  checker.check(lock(other, kLarge, 4U, 0U)
                  != nullptr
                  && other.unlock()
                  == D3D_OK
                  && !takeUpload(other)
                  && !other.hasCopy(),
                "a lock behind the end uploads nothing");

  // The copies of all others have to stay
  for (const D3DPOOL Pool : {D3DPOOL_MANAGED, D3DPOOL_SYSTEMMEM}) {
    const Com<D3D9VertexBuffer> Kept = Setup.createBuffer(kLarge, 0U, Pool);
    checker.check(Kept->getCommonBuffer().hasCopy()
                    && lock(Kept->getCommonBuffer(), 0U, 0U, 0U)
                    != nullptr
                    && Kept->Unlock()
                    == D3D_OK
                    && Kept->getCommonBuffer().hasCopy(),
                  "uploaded at a draw");
  }

  checker.check(Setup.createBuffer(kLarge, kDynamic)->getCommonBuffer().hasCopy(),
                "dynamic buffers are mapped directly");

  checker.check(Setup.createBuffer(kLarge - 1U, 0U)->getCommonBuffer().hasCopy(),
                "small buffers keep their copy");

  // One readback was above. After a few more, nothing is released anymore.
  for (uint32t i = 1U; i < kReadbacks; i++) {
    const Com<D3D9VertexBuffer> Again = Setup.createBuffer(kLarge, 0U);
    D3D9CommonBuffer&           again = Again->getCommonBuffer();
    checker.check(lock(again, 0U, 0U, 0U)
                    != nullptr
                    && again.unlock()
                    == D3D_OK
                    && !again.hasCopy()
                    && lock(again, 0U, 0U, 0U)
                    != nullptr
                    && again.unlock()
                    == D3D_OK
                    && again.hasCopy(),
                  "released once, and read back once");
  }

  const Com<D3D9VertexBuffer> Last = Setup.createBuffer(kLarge, 0U);
  checker.check(lock(Last->getCommonBuffer(), 0U, 0U, 0U)
                  != nullptr
                  && Last->Unlock()
                  == D3D_OK
                  && Last->getCommonBuffer().hasCopy(),
                "the limit is reached");
}

auto run() -> int {
  test::Checker checker;

  checkRange(checker);
  checkValidation(checker);
  checkMapMode(checker);
  checkResolveLock(checker);
  checkLockBounds(checker);

  fake::install();
  fake::reset();

  for (const DWORD dwFlags : {DWORD{0U}, DWORD{D3DCREATE_MULTITHREADED}}) {
    const DeviceSetup Setup(createDevice(kKeepCopies), false, dwFlags);

    checkCreation(checker, Setup);
    checkSlices(checker, Setup);
    checkStagedLock(checker, Setup);
    checkDirectLock(checker, Setup);
    checkReadback(checker, Setup);
    checkOtherPools(checker, Setup);
    checkSlotTracking(checker, Setup);
    checkThrottling(checker, Setup);

    checker.check(Setup->getLosableCounter() == 0U, "all buffers are gone");
  }

  checkReleasedCopies(checker);
  checkOptions(checker);
  checker.check(fake::isClean(), "nothing is left behind");

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
