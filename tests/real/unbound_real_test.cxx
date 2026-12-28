/// @file unbound_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the dummy resources on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string_view>

#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/unbound.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::Model;
using test::real::RealDevice;

/// @returns Whether the whole buffer is zero
auto isZero(const SwvkResourceBufferInfo& info) -> bool {
  return dakt::ranges::all_of(dakt::span(static_cast<const uint32t*>(info.mapPtr),
                                         static_cast<usize>(info.size / sizeof(uint32t))),
                              [](uint32t word) -> bool { return word == 0U; });
}

/// @brief Writes and binds the buffer in the ways it was created for
void useBuffer(const RealDevice& real, const SwvkResourceBufferInfo& info) {
  test::real::execute(
    *real.device(), [&info](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
      vkd.vkCmdFillBuffer(cmd, info.buffer, info.offset, info.size, 0U);
      test::real::fullBarrier(vkd, cmd);
      vkd.vkCmdBindVertexBuffers(cmd, 0U, 1U, &info.buffer, &info.offset);
      vkd.vkCmdBindIndexBuffer(cmd, info.buffer, info.offset, VK_INDEX_TYPE_UINT32);
    });
}

/// @brief Writes a descriptor set with the buffer and the sampler, which validates both
void writeDescriptors(test::Checker&                checker,
                      const RealDevice&             real,
                      const SwvkResourceBufferInfo& buffer,
                      VkSampler                     sampler) {
  constexpr uint32t kBindings = 3U;
  constexpr auto    kTypes    = dakt::to_array<VkDescriptorType>({
   VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
   VK_DESCRIPTOR_TYPE_SAMPLER,
  });
  static_assert(kTypes.size() == kBindings);

  const vk::DeviceFn&                                  vkd      = *real.device()->vkd();

  dakt::array<VkDescriptorSetLayoutBinding, kBindings> bindings = {};
  dakt::array<VkDescriptorPoolSize, kBindings>         sizes    = {};

  for (uint32t i = 0U; i < kBindings; i++) {
    bindings[i].binding         = i;
    bindings[i].descriptorType  = kTypes[i];
    bindings[i].descriptorCount = 1U;
    bindings[i].stageFlags      = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    sizes[i]                    = {.type = kTypes[i], .descriptorCount = 1U};
  }

  auto layoutInfo = vk::makeStruct<VkDescriptorSetLayoutCreateInfo>(
    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
  layoutInfo.bindingCount = kBindings;
  layoutInfo.pBindings    = bindings.data();

  auto poolInfo =
    vk::makeStruct<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
  poolInfo.maxSets             = 1U;
  poolInfo.poolSizeCount       = kBindings;
  poolInfo.pPoolSizes          = sizes.data();

  VkDescriptorSetLayout Layout = VK_NULL_HANDLE;
  VkDescriptorPool      Pool   = VK_NULL_HANDLE;
  VkDescriptorSet       Set    = VK_NULL_HANDLE;

  checker.check(vkd.vkCreateDescriptorSetLayout(vkd.device(), &layoutInfo, nullptr, &Layout)
                  == VK_SUCCESS
                  && vkd.vkCreateDescriptorPool(vkd.device(), &poolInfo, nullptr, &Pool)
                  == VK_SUCCESS,
                "set layout and pool");

  auto setInfo =
    vk::makeStruct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
  setInfo.descriptorPool     = Pool;
  setInfo.descriptorSetCount = 1U;
  setInfo.pSetLayouts        = &Layout;
  checker.check(vkd.vkAllocateDescriptorSets(vkd.device(), &setInfo, &Set) == VK_SUCCESS, "a set");

  const VkDescriptorBufferInfo BufferInfo = {
   .buffer = buffer.buffer,
   .offset = buffer.offset,
   .range  = buffer.size,
  };
  const VkDescriptorImageInfo SamplerInfo = {
   .sampler     = sampler,
   .imageView   = VK_NULL_HANDLE,
   .imageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
  };

  dakt::array<VkWriteDescriptorSet, kBindings> writes = {};

  for (uint32t i = 0U; i < kBindings; i++) {
    writes[i]        = vk::makeStruct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    writes[i].dstSet = Set;
    writes[i].dstBinding      = i;
    writes[i].descriptorCount = 1U;
    writes[i].descriptorType  = kTypes[i];
    writes[i].pBufferInfo     = &BufferInfo;
    writes[i].pImageInfo      = &SamplerInfo;
  }

  // With a descriptor heap there is no sampler object
  vkd.vkUpdateDescriptorSets(vkd.device(),
                             sampler != VK_NULL_HANDLE ? kBindings : kBindings - 1U,
                             writes.data(),
                             0U,
                             nullptr);

  vkd.vkDestroyDescriptorPool(vkd.device(), Pool, nullptr);
  vkd.vkDestroyDescriptorSetLayout(vkd.device(), Layout, nullptr);
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    SwvkUnboundResources         dummies(real.device().ptr());

    const SwvkResourceBufferInfo Buffer = dummies.bufferInfo();
    checker.check(Buffer.buffer
                    != VK_NULL_HANDLE
                    && Buffer.gpuAddress
                    != 0U
                    && Buffer.size
                    == kMaxUniformBufferSize,
                  "the buffer");
    checker.check(Buffer.mapPtr != nullptr && isZero(Buffer), "filled with zeroes");
    checker.check(dummies.bufferInfo().mapPtr == Buffer.mapPtr, "the buffer is created once");

    const SwvkSamplerDescriptor Sampler = dummies.samplerInfo();
    checker.check((Sampler.samplerObject != VK_NULL_HANDLE)
                    == (test::real::modelOf(*real.device()) != Model::kHeap),
                  "a sampler object unless there is a descriptor heap");
    checker.check(dummies.samplerInfo().samplerIndex == Sampler.samplerIndex,
                  "the sampler is created once");

    useBuffer(real, Buffer);
    writeDescriptors(checker, real, Buffer, Sampler.samplerObject);
    checker.check(isZero(Buffer), "still filled with zeroes");
  });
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
