/// @file context_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the foundation of the context on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_recording.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::context::createBuffer;
using test::context::createStaging;
using test::context::kSysmem;
using test::context::kVidmem;
using test::context::Recording;
using test::context::Sequence;
using test::real::RealDevice;
using Words                 = dakt::vector<uint32t>;

constexpr uint32t kWordSize = sizeof(uint32t);

auto              readWords(const SwvkBuffer& buffer) -> Words {
  Words words(buffer.info().size / kWordSize);
  dakt::memcpy(words.data(), buffer.mapPtr(0U), words.size() * kWordSize);
  return words;
}

/// @brief Runs random copies and uploads, and repeats them on the host
void checkBuffers(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kBuffers = 6U;
  constexpr uint32t kSize    = 256U;
  constexpr uint32t kSteps   = 1'200U;
  constexpr uint32t kActions = 40U;

  struct Entry {
      Rc<SwvkBuffer> buffer;
      Words          model;
  };

  SwvkDevice&         device = *real.device();
  Recording           context(real.device());
  Sequence            random;
  dakt::vector<Entry> entries;

  const auto          Generate = [&random](uint32t count) -> Words {
    Words words(count);
    dakt::ranges::generate(words, [&random] -> uint32t { return random.next(~0U); });
    return words;
  };

  for (uint32t i = 0U; i < kBuffers; i++) {
    // Those in system memory are read by the transfer queue
    Entry& entry = entries.emplace_back(
      createBuffer(device, VkDeviceSize{kSize} * kWordSize, i % 3U == 2U ? kSysmem : kVidmem),
      Generate(kSize));
    context->uploadBuffer(
      entry.buffer, 0U, createStaging(device, entry.model), 0U, entry.buffer->info().size);
  }

  for (uint32t step = 0U; step < kSteps; step++) {
    const uint32t Action = random.next(kActions);
    Entry&        dst    = entries[random.next(kBuffers)];

    if (Action == 0U) {
      if (random.next(2U) == 0U) {
        // As before a present. The commands so far still belong to the current list.
        context->prepareCommandList();
      }

      context->flushCommandList(nullptr, 0U);
    } else if (Action == 1U) {
      // What the frontend does with a constant buffer: new storage, then an upload
      dst.model = Generate(kSize);
      context->invalidateBuffer(dst.buffer, dst.buffer->allocateStorage());

      // In pieces, which the context puts together again
      const Rc<SwvkBuffer> Staging = createStaging(device, dst.model);
      const uint32t        First   = 1U + random.next(kSize - 1U);

      context->uploadBuffer(dst.buffer, 0U, Staging, 0U, VkDeviceSize{First} * kWordSize);
      context->uploadBuffer(dst.buffer,
                            VkDeviceSize{First} * kWordSize,
                            Staging,
                            VkDeviceSize{First} * kWordSize,
                            VkDeviceSize{kSize - First} * kWordSize);
    } else if (Action <= 4U) {
      // From memory that the GPU does not write
      const uint32t Count  = 1U + random.next(kSize);
      const uint32t Offset = random.next(kSize - Count + 1U);
      const Words   Data   = Generate(Count);

      dakt::ranges::copy(Data, dakt::span(dst.model).subspan(Offset).begin());
      context->copyBuffer(dst.buffer,
                          VkDeviceSize{Offset} * kWordSize,
                          createStaging(device, Data),
                          0U,
                          VkDeviceSize{Count} * kWordSize);
    } else {
      const Entry& src = entries[random.next(kBuffers)];

      if (src.buffer == dst.buffer) {
        continue;
      }

      // Often everything, since that may replace the storage
      const uint32t Count     = random.next(3U) == 0U ? kSize : 1U + random.next(kSize);
      const uint32t SrcOffset = random.next(kSize - Count + 1U);
      const uint32t DstOffset = random.next(kSize - Count + 1U);

      dakt::ranges::copy(dakt::span(src.model).subspan(SrcOffset, Count),
                         dakt::span(dst.model).subspan(DstOffset).begin());
      context->copyBuffer(dst.buffer,
                          VkDeviceSize{DstOffset} * kWordSize,
                          src.buffer,
                          VkDeviceSize{SrcOffset} * kWordSize,
                          VkDeviceSize{Count} * kWordSize);
    }
  }

  dakt::vector<Rc<SwvkBuffer>> results;

  for (const Entry& entry : entries) {
    results.push_back(createBuffer(device, entry.buffer->info().size, kSysmem));
    context->copyBuffer(results.back(), 0U, entry.buffer, 0U, entry.buffer->info().size);
  }

  context.finish();

  for (uint32t i = 0U; i < kBuffers; i++) {
    checker.check(readWords(*results[i]) == entries[i].model, "contents after random copies");
  }
}

/// @brief Checks when a copy gives its destination new storage instead of waiting for it
void checkDiscard(test::Checker& checker, const RealDevice& real) {
  constexpr VkDeviceSize kSmall = 4'096U;
  constexpr VkDeviceSize kLarge = 64U << 10U;

  SwvkDevice&            device = *real.device();
  Recording              context(real.device());

  const auto             Replaced = [&](VkDeviceSize size, VkDeviceSize copied) -> bool {
    const Rc<SwvkBuffer> Src = createBuffer(device, size, kVidmem);
    const Rc<SwvkBuffer> Dst = createBuffer(device, size, kVidmem);

    context->copyBuffer(Dst, 0U, Src, 0U, copied);
    const auto Storage = Dst->storage();
    context->copyBuffer(Dst, 0U, Src, 0U, copied);
    return Dst->storage() != Storage;
  };

  checker.check(Replaced(kSmall, kSmall), "a small buffer in use is replaced");
  checker.check(!Replaced(kSmall, kSmall / 2U), "not if a part of it stays");
  checker.check(!Replaced(kLarge, kLarge), "not if it is large");
}

auto createImage(SwvkDevice& device, uint32t mips, uint32t layers, bool shared) -> Rc<SwvkImage> {
  constexpr VkExtent3D kExtent = {.width = 16U, .height = 16U, .depth = 1U};

  SwvkImageCreateInfo  info;
  info.format      = VK_FORMAT_R8G8B8A8_UNORM;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = kExtent;
  info.numLayers   = layers;
  info.mipLevels   = mips;
  info.usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access =
    VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
  info.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.shared = shared ? VK_TRUE : VK_FALSE;
  return device.createImage(info, kVidmem);
}

/// @brief Clears every subresource to a color of its own and reads them back
///
/// The commands are recorded into the list that the context gives out. Layouts and barriers come
/// from the context.
void checkImageLayouts(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t    kMips   = 3U;
  constexpr uint32t    kLayers = 4U;
  constexpr uint32t    kTexels = 16U;
  constexpr float      kMax    = 255.0F;

  SwvkDevice&          device  = *real.device();
  Recording            context(real.device());

  const Rc<SwvkImage>  Image = createImage(device, kMips, kLayers, false);
  const Rc<SwvkBuffer> Result =
    createBuffer(device, VkDeviceSize{kMips} * kLayers * kTexels * kWordSize, kSysmem);

  const auto                Default = Image->info().layout;
  const auto                All     = Image->getAvailableSubresources();
  const auto                Clear   = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  const auto                Read    = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  const Rc<SwvkCommandList> List    = context->beginExternalRendering();
  List->track(Image, SwvkAccess::kWrite);
  List->track(Result, SwvkAccess::kWrite);

  checker.check(Image->queryLayout(All) == VK_IMAGE_LAYOUT_UNDEFINED, "a new image has no layout");

  // Subresource by subresource, so that they are in different layouts in between
  for (uint32t i = 0U; i < kMips * kLayers; i++) {
    VkImageSubresourceRange range = All;
    range.baseMipLevel            = i % kMips;
    range.levelCount              = 1U;
    range.baseArrayLayer          = i / kMips;
    range.layerCount              = 1U;

    context->transformImage(Image, range, VK_IMAGE_LAYOUT_UNDEFINED, Clear);
    checker.check(Image->queryLayout(range) == Clear, "ready to be cleared");

    VkClearColorValue color = {};
    color                   = {
     .float32 = {static_cast<float>(i) / kMax, 0.0F, 0.0F, 1.0F}
    };
    List->cmdClearColorImage(
      SwvkCmdBuffer::kExecBuffer, Image->handle(), Clear, color, dakt::span(&range, 1U));
  }

  // The context does not know about commands that others record, and with unified layouts there is
  // no transition that would wait for them
  context->emitGraphicsBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);

  // Ends the suspended pass, which returns everything to the default layout, and then transitions
  context->transformImage(Image, All, Default, Read);
  checker.check(Image->queryLayout(All) == Read, "ready to be read");

  for (uint32t i = 0U; i < kMips * kLayers; i++) {
    const SwvkResourceBufferInfo Slice = Result->getSliceInfo(VkDeviceSize{i} * kTexels * kWordSize,
                                                              VkDeviceSize{kTexels} * kWordSize);

    auto region         = vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
    region.bufferOffset = Slice.offset;
    region.imageSubresource = {
     .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
     .mipLevel       = i % kMips,
     .baseArrayLayer = i / kMips,
     .layerCount     = 1U,
    };
    region.imageExtent = {.width = 4U, .height = 4U, .depth = 1U};

    auto copyInfo =
      vk::makeStruct<VkCopyImageToBufferInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
    copyInfo.srcImage       = Image->handle();
    copyInfo.srcImageLayout = Read;
    copyInfo.dstBuffer      = Slice.buffer;
    copyInfo.regionCount    = 1U;
    copyInfo.pRegions       = &region;
    List->cmdCopyImageToBuffer(SwvkCmdBuffer::kExecBuffer, copyInfo);
  }

  context->emitGraphicsBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_PIPELINE_STAGE_HOST_BIT,
                               VK_ACCESS_HOST_READ_BIT);
  context.finish();

  const Words Pixels  = readWords(*Result);
  bool        correct = true;

  for (uint32t i = 0U; i < Pixels.size(); i++) {
    constexpr uint32t kOpaque = 0xFF000000U;
    correct                   = correct && Pixels[i] == (kOpaque | (i / kTexels));
  }

  checker.check(correct, "every subresource has its own color");
}

/// @brief Checks that a swap chain image leaves a command list in its default layout, and that
///        other images do not
void checkSharedImages(test::Checker& checker, const RealDevice& real) {
  Recording context(real.device());

  for (const bool bShared : {false, true}) {
    const Rc<SwvkImage> Image  = createImage(*real.device(), 1U, 1U, bShared);
    const auto          All    = Image->getAvailableSubresources();
    const auto          Layout = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

    context->transformImage(Image, All, VK_IMAGE_LAYOUT_UNDEFINED, Layout);
    context->flushCommandList(nullptr, 0U);
    checker.check(Image->queryLayout(All) == (bShared ? Image->info().layout : Layout),
                  "layout after a command list");

    context->transformImage(Image, All, Image->info().layout, Image->info().layout);
    checker.check(Image->queryLayout(All) == Image->info().layout, "back in the default layout");
  }
}

void checkEventsAndQueries(test::Checker& checker, const RealDevice& real) {
  constexpr uint64t     kValue = 7U;

  SwvkDevice&           device = *real.device();
  Recording             context(real.device());

  const Rc<SwvkEvent>   Event     = device.createGpuEvent();
  const Rc<SwvkQuery>   Begin     = device.createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
  const Rc<SwvkQuery>   End       = device.createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
  const Rc<SwvkQuery>   Occlusion = device.createGpuQuery(VK_QUERY_TYPE_OCCLUSION, 0U);
  const Rc<sync::Fence> Signal    = makeRc<sync::Fence>(0U);

  for (uint32t round = 0U; round < 3U; round++) {
    Begin->begin();
    End->begin();
    Occlusion->begin();

    context->beginQuery(Occlusion);
    context->writeTimestamp(Begin);
    context->signalGpuEvent(Event);
    context->writeTimestamp(End);
    context->endQuery(Occlusion);

    Begin->end();
    End->end();
    Occlusion->end();

    context->signal(Signal, kValue + round);
    context->addStatCtr(SwvkStatCounter::kCmdDrawCalls, 1U);
    context->endFrame();

    checker.check(Event->test() == SwvkGpuEventStatus::kPending, "not submitted yet");
    context.finish();
    checker.check(Event->test() == SwvkGpuEventStatus::kSignaled, "the event is signaled");
    checker.check(Signal->value() == kValue + round, "the signal is notified");

    SwvkQueryData first;
    SwvkQueryData second;
    SwvkQueryData samples;
    checker.check(Begin->getData(first)
                    == SwvkGpuQueryStatus::kAvailable
                    && End->getData(second)
                    == SwvkGpuQueryStatus::kAvailable
                    && first.value
                    != 0U
                    && first.value
                    <= second.value,
                  "timestamps in order");
    checker.check(
      Occlusion->getData(samples) == SwvkGpuQueryStatus::kAvailable && samples.value == 0U,
      "nothing was drawn");
  }
}

/// @brief Nests and splits debug regions, with captures of single frames
///
/// The validation layer reports labels that are ended without having begun.
void checkDebugging(test::Checker& checker) {
  constexpr uint32t kFrames = 4U;

  ::SetEnvironmentVariableA("SWVK_CAPTURE_FRAMES", "0:2");
  RealDevice real(checker, {.debug = "capture"});

  {
    Recording            context(real.device());

    const Rc<SwvkBuffer> Src = createBuffer(*real.device(), kWordSize, kVidmem);
    const Rc<SwvkBuffer> Dst = createBuffer(*real.device(), kWordSize, kVidmem);

    for (uint32t i = 0U; i < kFrames; i++) {
      context->beginDebugLabel(vk::makeLabel(0U, "Outer"));
      context->beginDebugLabel(vk::makeLabel(0U, "Inner"));
      context->copyBuffer(Dst, 0U, Src, 0U, kWordSize);

      const VkDebugUtilsLabelEXT Reason = vk::makeLabel(0U, "Inside of both regions");
      context->flushCommandList(&Reason, 0U);

      context->insertDebugLabel(vk::makeLabel(0U, "Between"));
      context->endDebugLabel();
      context->endDebugLabel();
      // There is none left
      context->endDebugLabel();
      context->endFrame();
      context.finish();
    }
  }

  real.finish();
  ::SetEnvironmentVariableA("SWVK_CAPTURE_FRAMES", nullptr);
}

/// @brief Binds and unbinds everything
///
/// What it does shows in draws. Here, nothing may stay bound that keeps the device alive.
void checkBindings(test::Checker& checker, const RealDevice& real) {
  constexpr dakt::array<uint32t, 2> kData  = {1U, 2U};
  constexpr VkShaderStageFlags      kStage = VK_SHADER_STAGE_FRAGMENT_BIT;

  Recording                         context(real.device());
  const Rc<SwvkBuffer>              Buffer = createBuffer(*real.device(), kWordSize, kVidmem);

  context->bindVertexBuffer(1U, SwvkBufferSlice(Buffer), kWordSize);
  context->bindVertexBufferRange(1U, 0U, kWordSize, 0U);
  context->bindIndexBuffer(SwvkBufferSlice(Buffer), VK_INDEX_TYPE_UINT16);
  context->bindUniformBuffer(kStage, 0U, SwvkBufferSlice(Buffer));
  context->bindUniformBufferRange(kStage, 0U, 0U, kWordSize);
  context->bindResourceSampler(kStage, 0U, real.device()->createSampler(SwvkSamplerKey()));
  context->pushData(VK_SHADER_STAGE_ALL_GRAPHICS, 0U, dakt::as_bytes(dakt::span(kData)));
  context->setSpecConstants(3U, kData);

  context->bindShader<VK_SHADER_STAGE_VERTEX_BIT>(nullptr);
  context->bindShader<VK_SHADER_STAGE_FRAGMENT_BIT>(nullptr);
  context->bindResourceImageView(kStage, 0U, nullptr);
  context->bindResourceBufferView(kStage, 0U, nullptr);
  context->bindRenderTargets(SwvkRenderTargets(), VK_IMAGE_ASPECT_COLOR_BIT);
  context->bindVertexBuffer(1U, SwvkBufferSlice(), 0U);
  context->bindIndexBuffer(SwvkBufferSlice(), VK_INDEX_TYPE_UINT32);
  context->bindUniformBuffer(kStage, 0U, SwvkBufferSlice());
  context.finish();

  checker.check(!Buffer->isInUse(SwvkAccess::kRead), "bindings do not count as uses by the GPU");
}

/// @brief Records nothing, and records lists without the submission queue
void checkRecording(test::Checker& checker, const RealDevice& real) {
  const Rc<SwvkContext> Context = makeRc<SwvkContext>(real.device());

  for (uint32t i = 0U; i < 3U; i++) {
    const Rc<SwvkCommandList> List = real.device()->createCommandList();
    Context->beginRecording(List);
    checker.check(Context->beginExternalRendering() == List, "the current list");
    checker.check(Context->endRecording(nullptr) == List, "the finished list");
    real.device()->submitCommandList(List, 0U);
  }

  real.device()->waitForIdle();
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  checkRecording(checker, real);
  checkBindings(checker, real);
  checkBuffers(checker, real);
  checkDiscard(checker, real);
  checkImageLayouts(checker, real);
  checkSharedImages(checker, real);
  checkEventsAndQueries(checker, real);
}

void run(test::Checker& checker) {
  const auto CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, CheckAll);
  // With layout transitions, which drivers with unified layouts do not need
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.enableUnifiedImageLayouts = False"});
  checkDebugging(checker);

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", nullptr);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
