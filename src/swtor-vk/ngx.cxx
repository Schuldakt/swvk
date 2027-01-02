/// @file ngx.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief DLAA: anti-aliasing at native resolution by NVIDIA's DLSS
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/ngx.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/ngx_library.hxx>
#include <swtor-vk/options.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/library.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The lock for all calls to NGX in this process, which has no locks of its own
auto ngxLock() noexcept -> Mutex& {
  static Mutex mutex;
  return mutex;
}

/// @brief Keeps everybody away from the queues. NGX does not say whether it uses them.
class QueueLock {

  public:
    explicit QueueLock(SwvkDevice& device)
        : m_device(&device) {
      m_device->lockSubmission();
    }

    ~QueueLock() {
      try {
        m_device->unlockSubmission();
      } catch (...) {
        dakt::terminate();
      }
    }

    QueueLock(const QueueLock&)                    = delete;
    QueueLock(QueueLock&&)                         = delete;
    auto operator=(const QueueLock&) -> QueueLock& = delete;
    auto operator=(QueueLock&&) -> QueueLock&      = delete;

  private:
    SwvkDevice* m_device;
};

auto fail(SwvkNgxError error) noexcept -> dakt::unexpected<SwvkNgxError> {
  return dakt::unexpected(error);
}

/// @brief Writes to the log why there is no DLAA
auto logFailure(dakt::string_view what, SwvkNgxError error) -> dakt::unexpected<SwvkNgxError> {
  Logger::warn(dakt::format("DLAA: {}: {}", what, describe(error)));
  return fail(error);
}

/// @brief Writes to the log if something went wrong that changes nothing anymore
void logResult(dakt::string_view what, const SwvkNgxResult<void>& result) {
  if (!result) {
    Logger::warn(dakt::format("DLAA: {}: {}", what, describe(result.error())));
  }
}

/// @returns A folder of this user for NGX, which exists, or nothing
auto getDataPath() -> dakt::filesystem::path {
  const dakt::string Base = env::getEnvVar("LOCALAPPDATA");

  if (Base.empty()) {
    return {};
  }

  const dakt::string Path = Base + "\\swvk\\ngx";
  return env::createDirectory(Path) ? str::toPath(Path) : dakt::filesystem::path();
}

/// @brief Makes everything before visible to everything after
void recordFullBarrier(SwvkCommandList& list) {
  auto barrier          = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.dstStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;

  auto dependency       = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  dependency.memoryBarrierCount = 1U;
  dependency.pMemoryBarriers    = &barrier;

  list.cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, dependency);
}

/// @returns The one aspect of an image that NGX reads
auto getAspect(const SwvkImage& image) noexcept -> VkImageAspectFlags {
  const VkImageAspectFlags Aspects = image.formatInfo()->aspectMask;
  return (Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U
           ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT)
           : Aspects;
}

/// @brief Makes sure that NGX can use an image
/// @returns Whether it can
auto prepareImage(SwvkContext& context, const Rc<SwvkImage>& image, VkImageUsageFlagBits usage)
  -> bool {
  const SwvkImageCreateInfo& info = image->info();

  if (info.sampleCount != VK_SAMPLE_COUNT_1_BIT) {
    return false;
  }

  SwvkImageUsageInfo usageInfo;
  usageInfo.usage  = usage;
  usageInfo.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  usageInfo.access = usage == VK_IMAGE_USAGE_STORAGE_BIT
                       ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
                       : VK_ACCESS_SHADER_READ_BIT;
  usageInfo.layout = VK_IMAGE_LAYOUT_GENERAL;

  return context.ensureImageCompatibility(image, usageInfo);
}

} // namespace

auto describe(SwvkNgxError error) noexcept -> dakt::string_view {
  switch (error) {
    case SwvkNgxError::kNotBuilt    : return "SWVK was built without NVIDIA's DLSS SDK";
    case SwvkNgxError::kNotRequested: return "it is not turned on";
    case SwvkNgxError::kNotNvidia   : return "it needs an NVIDIA GPU with NVIDIA's driver";
    case SwvkNgxError::kLibraryNotFound:
      return "nvngx_dlss.dll was not found. Copy it next to the program, or set swvk.ngxPath";
    case SwvkNgxError::kExtensionsMissing:
      return "the driver does not have the Vulkan extensions, or the device needed safe mode";
    case SwvkNgxError::kNoDataPath   : return "%LOCALAPPDATA%\\swvk\\ngx cannot be created";
    case SwvkNgxError::kInvalidSize  : return "the size of the picture or of an image is wrong";
    case SwvkNgxError::kImageUnusable: return "an image cannot be used for it";
    case SwvkNgxError::kNotReady     : return "it was not started";
    case SwvkNgxError::kDeviceLost   : return "the Vulkan device was lost";
    case SwvkNgxError::kNotSupported : return "this GPU or version of Windows does not support it";
    case SwvkNgxError::kPlatformError:
      return "the driver reports an error, or misses a Vulkan extension";
    case SwvkNgxError::kLibraryNotLoaded : return "NVIDIA's runtime does not accept nvngx_dlss.dll";
    case SwvkNgxError::kInvalidParameter : return "NVIDIA's runtime rejects a parameter";
    case SwvkNgxError::kDriverTooOld     : return "it needs a newer driver";
    case SwvkNgxError::kOutOfMemory      : return "there is not enough video memory";
    case SwvkNgxError::kUnsupportedFormat: return "NVIDIA's runtime does not support a format";
    case SwvkNgxError::kDataPathUnwritable:
      return "NVIDIA's runtime cannot write to %LOCALAPPDATA%\\swvk\\ngx";
    case SwvkNgxError::kDenied: return "NVIDIA does not allow it for this program";
    default                   : return "NVIDIA's runtime gives no reason";
  }
}

class SwvkNgx::View : public RcObject {

  public:
    /// @throws SwvkError if the view cannot be created
    View(Rc<vk::DeviceFn> vkd, const VkImageViewCreateInfo& info)
        : m_vkd(dakt::move(vkd)) {
      const VkResult Status = m_vkd->vkCreateImageView(m_vkd->device(), &info, nullptr, &m_handle);

      if (Status != VK_SUCCESS) {
        throw SwvkError(str::format("DLAA: Failed to create an image view: ", Status));
      }
    }

    ~View() { m_vkd->vkDestroyImageView(m_vkd->device(), m_handle, nullptr); }

    View(const View&)                                  = delete;
    View(View&&)                                       = delete;
    auto               operator=(const View&) -> View& = delete;
    auto               operator=(View&&) -> View&      = delete;

    [[nodiscard]] auto handle() const noexcept -> VkImageView { return m_handle; }

  private:
    Rc<vk::DeviceFn> m_vkd;
    VkImageView      m_handle = VK_NULL_HANDLE;
};

/// The kernels of NGX read images with handles of VK_NVX_image_view_handle. These are positions in
/// the driver's own descriptor heap, and the driver only uses that again once a command buffer
/// binds a descriptor set. NGX binds none. With one of our heaps bound, it reads descriptors of
/// something else: the picture is black, and the device is lost after a while (seen in 621.47).
///
/// By the specification, binding any descriptor set invalidates the descriptor heaps. So this
/// pushes a set that nothing reads.
class SwvkNgx::HeapSwitch {

  public:
    /// @throws SwvkError if a Vulkan object cannot be created
    explicit HeapSwitch(Rc<vk::DeviceFn> vkd)
        : m_vkd(dakt::move(vkd)) {
      VkDescriptorSetLayoutBinding binding = {};
      binding.descriptorType               = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
      binding.descriptorCount              = 1U;
      binding.stageFlags                   = VK_SHADER_STAGE_COMPUTE_BIT;

      auto setInfo                         = vk::makeStruct<VkDescriptorSetLayoutCreateInfo>(
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
      setInfo.flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
      setInfo.bindingCount = 1U;
      setInfo.pBindings    = &binding;

      if (m_vkd->vkCreateDescriptorSetLayout(m_vkd->device(), &setInfo, nullptr, &m_set_layout)
          != VK_SUCCESS) {
        throw SwvkError("DLAA: Failed to create a descriptor set layout");
      }

      auto layoutInfo =
        vk::makeStruct<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
      layoutInfo.setLayoutCount = 1U;
      layoutInfo.pSetLayouts    = &m_set_layout;

      if (m_vkd->vkCreatePipelineLayout(m_vkd->device(), &layoutInfo, nullptr, &m_layout)
          != VK_SUCCESS) {
        m_vkd->vkDestroyDescriptorSetLayout(m_vkd->device(), m_set_layout, nullptr);
        throw SwvkError("DLAA: Failed to create a pipeline layout");
      }
    }

    ~HeapSwitch() {
      m_vkd->vkDestroyPipelineLayout(m_vkd->device(), m_layout, nullptr);
      m_vkd->vkDestroyDescriptorSetLayout(m_vkd->device(), m_set_layout, nullptr);
    }

    HeapSwitch(const HeapSwitch&)                    = delete;
    HeapSwitch(HeapSwitch&&)                         = delete;
    auto operator=(const HeapSwitch&) -> HeapSwitch& = delete;
    auto operator=(HeapSwitch&&) -> HeapSwitch&      = delete;

    /// @param commands Command buffer that NGX is about to record to
    /// @param view Any view that can be sampled, in the general layout
    void record(VkCommandBuffer commands, VkImageView view) const {
      const VkDescriptorImageInfo Image = {
       .sampler     = VK_NULL_HANDLE,
       .imageView   = view,
       .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
      };

      auto write = vk::makeStruct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
      write.descriptorCount = 1U;
      write.descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
      write.pImageInfo      = &Image;

      auto info =
        vk::makeStruct<VkPushDescriptorSetInfoKHR>(VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_INFO_KHR);
      info.stageFlags           = VK_SHADER_STAGE_COMPUTE_BIT;
      info.layout               = m_layout;
      info.descriptorWriteCount = 1U;
      info.pDescriptorWrites    = &write;
      m_vkd->vkCmdPushDescriptorSet2KHR(commands, &info);
    }

  private:
    Rc<vk::DeviceFn>      m_vkd;
    VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout      m_layout     = VK_NULL_HANDLE;
};

SwvkNgx::SwvkNgx(Rc<SwvkDevice> device, dakt::unique_ptr<SwvkNgxApi> api)
    : m_device(dakt::move(device))
    , m_api(dakt::move(api)) {
}

SwvkNgx::~SwvkNgx() {
  // The DLLs of NVIDIA may be gone already when the process ends
  if (!m_started || this_thread::isInModuleDetachment()) {
    return;
  }

  try {
    m_device->waitForIdle();
    destroyFeature();

    const dakt::scoped_lock Lock(ngxLock());
    const QueueLock         Queue(*m_device);

    logResult("Failed to shut down", m_api->shutdown(m_device->handle()));
  } catch (...) {
    dakt::terminate();
  }
}

auto SwvkNgx::checkSupport() const -> SwvkNgxResult<void> {
  const SwvkInstance& instance = *m_device->instance();

  if (m_api == nullptr) {
    return fail(SwvkNgxError::kNotBuilt);
  }

  if (instance.options().enableNgx == Tristate::kFalse) {
    return fail(SwvkNgxError::kNotRequested);
  }

  if (!m_device->adapter()->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY)) {
    return fail(SwvkNgxError::kNotNvidia);
  }

  if (!instance.ngxLibrary()) {
    return fail(SwvkNgxError::kLibraryNotFound);
  }

  if (!m_device->hasNgxExtensions()) {
    return fail(SwvkNgxError::kExtensionsMissing);
  }

  return {};
}

auto SwvkNgx::init() -> SwvkNgxResult<void> {
  if (!m_init_result) {
    m_init_result = start();

    logResult("Not available", *m_init_result);
  }

  return *m_init_result;
}

auto SwvkNgx::start() -> SwvkNgxResult<void> {
  if (const auto Status = checkSupport(); !Status) {
    return Status;
  }

  const SwvkNgxLibrary& library = *m_device->instance()->ngxLibrary();
  const auto&           vki     = m_device->vki();

  SwvkNgxInitInfo       info;
  info.instance            = vki->instance();
  info.adapter             = m_device->adapter()->handle();
  info.device              = m_device->handle();
  info.getInstanceProcAddr = vki->getLoaderProc();
  info.getDeviceProcAddr =
    util::functionCast<PFN_vkGetDeviceProcAddr>(vki->sym("vkGetDeviceProcAddr"));
  info.dataPath    = getDataPath();
  info.libraryPath = library.directory;

  if (info.dataPath.empty()) {
    return fail(SwvkNgxError::kNoDataPath);
  }

  const auto              Begin = HighResolutionClock::now();
  const dakt::scoped_lock Lock(ngxLock());
  const QueueLock         Queue(*m_device);

  if (const auto Status = m_api->init(info); !Status) {
    return Status;
  }

  m_started               = true;
  const auto Capabilities = m_api->getCapabilities();

  if (!Capabilities || !Capabilities->isAvailable) {
    SwvkNgxError error = Capabilities ? Capabilities->reason : Capabilities.error();

    if (Capabilities && Capabilities->needsUpdatedDriver) {
      Logger::warn(dakt::format("DLAA: It needs at least driver {}.{:02}",
                                Capabilities->minDriverMajor,
                                Capabilities->minDriverMinor));
      error = SwvkNgxError::kDriverTooOld;
    }

    // Nothing of it is needed anymore
    logResult("Failed to shut down", m_api->shutdown(m_device->handle()));
    m_started = false;
    return fail(error);
  }

  const auto Time =
    dakt::chrono::duration_cast<dakt::chrono::milliseconds>(HighResolutionClock::now() - Begin);
  Logger::info(dakt::format("DLAA: Started NVIDIA's runtime in {} ms", Time.count()));

  // It may prefer one that it has downloaded
  for (const dakt::filesystem::path& path : getLoadedNgxLibraries()) {
    Logger::info(dakt::format(
      "DLAA: Loaded {}, version {}", str::fromWs(path.native()), readFileVersion(path).toString()));
  }

  return {};
}

auto SwvkNgx::setFeature(SwvkContext& context, const SwvkNgxFeatureInfo& info)
  -> SwvkNgxResult<void> {
  if (!m_started) {
    return fail(SwvkNgxError::kNotReady);
  }

  if (m_feature == info) {
    return {};
  }

  releaseFeature(context);

  if (info.extent.width < kMinExtent.width || info.extent.height < kMinExtent.height) {
    return logFailure("Not used", SwvkNgxError::kInvalidSize);
  }

  if (m_device->getDeviceStatus() != VK_SUCCESS) {
    return logFailure("Not used", SwvkNgxError::kDeviceLost);
  }

  const Rc<SwvkCommandList> List   = context.beginExternalRendering();

  const auto                Status = [&] -> SwvkNgxResult<void> {
    const dakt::scoped_lock Lock(ngxLock());
    const QueueLock         Queue(*m_device);

    return List->recordExternal([&](VkCommandBuffer commands) -> SwvkNgxResult<void> {
      return m_api->createFeature(m_device->handle(), commands, info);
    });
  }();

  // Also if it has failed, since it may have recorded something
  recordFullBarrier(*List);

  // There may be something to release after a failure as well
  m_created = true;

  if (!Status) {
    return logFailure("Failed to create the feature", Status.error());
  }

  m_feature = info;
  return {};
}

auto SwvkNgx::describeImage(ViewSlot& slot, const SwvkImage& image, VkImageUsageFlagBits usage)
  -> SwvkNgxImage {
  const SwvkNgxImage Image = {
   .view   = VK_NULL_HANDLE,
   .image  = image.handle(),
   .format = image.info().format,
   .aspect = getAspect(image),
  };

  Rc<SwvkResourceAllocation> storage = image.storage();

  if (slot.storage != storage) {
    auto usageInfo =
      vk::makeStruct<VkImageViewUsageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
    usageInfo.usage = usage;

    auto info     = vk::makeStruct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    info.pNext    = &usageInfo;
    info.image    = Image.image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format   = Image.format;
    info.subresourceRange = {
     .aspectMask     = Image.aspect,
     .baseMipLevel   = 0U,
     .levelCount     = 1U,
     .baseArrayLayer = 0U,
     .layerCount     = 1U,
    };

    // The old view is still there if this throws, and command lists have their own references
    slot.view    = makeRc<View>(m_device->vkd(), info);
    slot.storage = dakt::move(storage);
  }

  SwvkNgxImage result = Image;
  result.view         = slot.view->handle();
  return result;
}

auto SwvkNgx::evaluate(SwvkContext& context, const SwvkNgxInputs& inputs) -> SwvkNgxResult<void> {
  if (!m_feature) {
    return fail(SwvkNgxError::kNotReady);
  }

  // What is wrong stays wrong in the next frame, so there is no evaluation until the next feature
  const auto Fail = [this](SwvkNgxError error) -> SwvkNgxResult<void> {
    m_feature.reset();
    return logFailure("Turned off", error);
  };

  struct Item {
      const Rc<SwvkImage>* image = nullptr;
      VkImageUsageFlagBits usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  };

  const dakt::array<Item, kImageCount> Items = {
   Item{        .image = &inputs.color, .usage = VK_IMAGE_USAGE_SAMPLED_BIT},
   Item{        .image = &inputs.depth, .usage = VK_IMAGE_USAGE_SAMPLED_BIT},
   Item{.image = &inputs.motionVectors, .usage = VK_IMAGE_USAGE_SAMPLED_BIT},
   Item{       .image = &inputs.output, .usage = VK_IMAGE_USAGE_STORAGE_BIT},
  };

  const VkExtent3D Extent = {
   .width  = m_feature->extent.width,
   .height = m_feature->extent.height,
   .depth  = 1U,
  };

  // Everything is checked before the first image is changed
  if (!dakt::ranges::all_of(Items, [&Extent](const Item& item) -> bool {
        return *item.image != nullptr && (*item.image)->info().extent == Extent;
      })) {
    return Fail(SwvkNgxError::kInvalidSize);
  }

  if (inputs.color == inputs.output) {
    return Fail(SwvkNgxError::kImageUnusable);
  }

  if (m_device->getDeviceStatus() != VK_SUCCESS) {
    return Fail(SwvkNgxError::kDeviceLost);
  }

  if (!dakt::ranges::all_of(Items, [&](const Item& item) -> bool {
        return prepareImage(context, *item.image, item.usage);
      })) {
    return Fail(SwvkNgxError::kImageUnusable);
  }

  dakt::array<SwvkNgxImage, kImageCount> images;

  try {
    if (m_device->canUseDescriptorHeap() && m_heap_switch == nullptr) {
      m_heap_switch = dakt::make_unique<HeapSwitch>(m_device->vkd());
    }

    for (usize i = 0U; i < kImageCount; i++) {
      images[i] = describeImage(m_views[i], **Items[i].image, Items[i].usage);
    }
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return Fail(SwvkNgxError::kImageUnusable);
  }

  const auto [Color, Depth, MotionVectors, Output] = images;

  const SwvkNgxFrame Frame                         = {
   .color         = Color,
   .depth         = Depth,
   .motionVectors = MotionVectors,
   .output        = Output,
   .jitterX       = inputs.jitterX,
   .jitterY       = inputs.jitterY,
   .motionScaleX  = inputs.motionScaleX,
   .motionScaleY  = inputs.motionScaleY,
   .reset         = inputs.reset,
  };

  // Everything before is complete and visible after this, and all images are in the general layout
  const Rc<SwvkCommandList> List   = context.beginExternalRendering();

  const auto                Status = [&] -> SwvkNgxResult<void> {
    const dakt::scoped_lock Lock(ngxLock());

    return List->recordExternal([&](VkCommandBuffer commands) -> SwvkNgxResult<void> {
      if (m_heap_switch != nullptr) {
        m_heap_switch->record(commands, Frame.color.view);
      }

      return m_api->evaluate(commands, Frame);
    });
  }();

  recordFullBarrier(*List);

  for (usize i = 0U; i < kImageCount; i++) {
    List->track(*Items[i].image,
                Items[i].usage == VK_IMAGE_USAGE_STORAGE_BIT ? SwvkAccess::kWrite
                                                             : SwvkAccess::kRead);
    List->track(m_views[i].view);
  }

  return Status ? Status : Fail(Status.error());
}

void SwvkNgx::releaseFeature(SwvkContext& context) {
  if (!m_created) {
    return;
  }

  context.flushCommandList(nullptr, 0U);
  m_device->waitForIdle();
  destroyFeature();
}

void SwvkNgx::destroyFeature() {
  m_feature.reset();
  m_views = {};

  if (!dakt::exchange(m_created, false)) {
    return;
  }

  const dakt::scoped_lock Lock(ngxLock());
  const QueueLock         Queue(*m_device);

  logResult("Failed to release the feature", m_api->releaseFeature());
}

DAKTLIB_END_NAMESPACE_SWVK
