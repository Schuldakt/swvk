/// @file util_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the Vulkan helpers against the values the DXVK originals produce
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <support/check.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

constexpr uint32t kMip   = 3U;
constexpr uint32t kLayer = 5U;
constexpr uint32t kCount = 6U;

void              checkSubresources(test::Checker& checker) {
  constexpr VkImageSubresource kSubres = {
   .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
   .mipLevel   = kMip,
   .arrayLayer = kLayer,
  };

  constexpr VkImageSubresourceLayers kLayers = {
   .aspectMask     = VK_IMAGE_ASPECT_DEPTH_BIT,
   .mipLevel       = kMip,
   .baseArrayLayer = kLayer,
   .layerCount     = kCount,
  };

  constexpr VkImageSubresourceRange kRange = {
   .aspectMask     = VK_IMAGE_ASPECT_DEPTH_BIT,
   .baseMipLevel   = kMip,
   .levelCount     = 1U,
   .baseArrayLayer = kLayer,
   .layerCount     = kCount,
  };

  constexpr VkImageSubresourceRange kSingleRange = {
   .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
   .baseMipLevel   = kMip,
   .levelCount     = 1U,
   .baseArrayLayer = kLayer,
   .layerCount     = 1U,
  };

  constexpr VkImageSubresourceLayers kSingleLayers = {
   .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
   .mipLevel       = kMip,
   .baseArrayLayer = kLayer,
   .layerCount     = 1U,
  };

  constexpr VkImageSubresourceLayers kPickedLayers = {
   .aspectMask     = VK_IMAGE_ASPECT_DEPTH_BIT,
   .mipLevel       = kMip + 2U,
   .baseArrayLayer = kLayer,
   .layerCount     = kCount,
  };

  checker.check(vk::makeSubresourceRange(kLayers) == kRange, "range from layers");
  checker.check(vk::makeSubresourceRange(kSubres) == kSingleRange, "range from subresource");
  checker.check(vk::makeSubresourceLayers(kSubres) == kSingleLayers, "layers from subresource");
  checker.check(vk::pickSubresourceLayers(kRange, 2U) == kPickedLayers, "pickSubresourceLayers");

  const VkImageSubresource FromLayers = vk::pickSubresource(kLayers, 2U);
  const VkImageSubresource FromRange  = vk::pickSubresource(kRange, 1U, 2U);
  checker.check(FromLayers.mipLevel == kMip && FromLayers.arrayLayer == kLayer + 2U,
                "pickSubresource from layers");
  checker.check(FromRange.mipLevel
                  == kMip
                  + 1U
                  && FromRange.arrayLayer
                  == kLayer
                  + 2U
                  && FromRange.aspectMask
                  == VK_IMAGE_ASPECT_DEPTH_BIT,
                "pickSubresource from range");

  const auto Range =
    [](uint32t mip, uint32t mips, uint32t layer, uint32t layers) -> VkImageSubresourceRange {
    return {
     .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
     .baseMipLevel   = mip,
     .levelCount     = mips,
     .baseArrayLayer = layer,
     .layerCount     = layers,
    };
  };

  checker.check(vk::checkSubresourceRangeOverlap(Range(0U, 4U, 0U, 4U), Range(3U, 2U, 3U, 2U)),
                "ranges that share a corner overlap");
  checker.check(!vk::checkSubresourceRangeOverlap(Range(0U, 3U, 0U, 4U), Range(3U, 2U, 0U, 4U)),
                "adjacent mip ranges do not overlap");
  checker.check(!vk::checkSubresourceRangeOverlap(Range(0U, 4U, 0U, 3U), Range(0U, 4U, 3U, 1U)),
                "adjacent layer ranges do not overlap");
  checker.check(vk::checkSubresourceRangeSuperset(Range(0U, 4U, 0U, 4U), Range(1U, 3U, 2U, 2U)),
                "superset");
  checker.check(!vk::checkSubresourceRangeSuperset(Range(1U, 3U, 0U, 4U), Range(0U, 2U, 0U, 4U)),
                "not a superset");
}

void checkAspects(test::Checker& checker) {
  constexpr VkImageAspectFlags kDepthStencil =
    VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  constexpr VkImageAspectFlags kTwoPlanes =
    VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT;
  constexpr VkImageAspectFlags kThreePlanes = kTwoPlanes | VK_IMAGE_ASPECT_PLANE_2_BIT;

  checker.check(vk::getWritableAspectsForLayout(VK_IMAGE_LAYOUT_GENERAL)
                  == (VK_IMAGE_ASPECT_COLOR_BIT | kDepthStencil),
                "general layout");
  checker.check(vk::getWritableAspectsForLayout(VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
                  == kDepthStencil,
                "depth-stencil attachment layout");
  checker.check(
    vk::getWritableAspectsForLayout(VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL)
      == VK_IMAGE_ASPECT_STENCIL_BIT,
    "stencil-only writable layout");
  checker.check(vk::getWritableAspectsForLayout(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                  == 0U
                  && vk::getWritableAspectsForLayout(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
                  == 0U,
                "read-only and unhandled layouts");

  checker.check(vk::getPlaneCount(VK_IMAGE_ASPECT_COLOR_BIT) == 1U, "single-plane count");
  checker.check(vk::getPlaneCount(kTwoPlanes) == 2U && vk::getPlaneCount(kThreePlanes) == 3U,
                "multi-plane counts");

  checker.check(vk::getPlaneIndex(VK_IMAGE_ASPECT_PLANE_0_BIT)
                  == 0U
                  && vk::getPlaneIndex(VK_IMAGE_ASPECT_PLANE_1_BIT)
                  == 1U
                  && vk::getPlaneIndex(VK_IMAGE_ASPECT_PLANE_2_BIT)
                  == 2U,
                "getPlaneIndex");
  checker.check(vk::getPlaneAspect(0U)
                  == VK_IMAGE_ASPECT_PLANE_0_BIT
                  && vk::getPlaneAspect(2U)
                  == VK_IMAGE_ASPECT_PLANE_2_BIT,
                "getPlaneAspect");

  VkImageAspectFlags mask = kDepthStencil;
  checker.check(vk::getNextAspect(mask) == kDepthStencil && mask == 0U,
                "depth-stencil is taken as one aspect");

  mask = kThreePlanes;
  checker.check(vk::getNextAspect(mask)
                  == VK_IMAGE_ASPECT_PLANE_0_BIT
                  && vk::getNextAspect(mask)
                  == VK_IMAGE_ASPECT_PLANE_1_BIT
                  && vk::getNextAspect(mask)
                  == VK_IMAGE_ASPECT_PLANE_2_BIT
                  && mask
                  == 0U,
                "planes are taken one at a time, lowest first");
}

void checkMisc(test::Checker& checker) {
  constexpr uint64t kHandle = 0x1234567890ULL;
  constexpr uint32t kColor  = 0xFF8000U;
  constexpr float   kHalf   = 128.0F / 255.0F;

  int               object  = 0;
  checker.check(vk::getObjectHandle(kHandle) == kHandle, "64-bit handle");
  checker.check(vk::getObjectHandle(&object) != 0U && vk::getObjectHandle<int>(nullptr) == 0U,
                "pointer handle");

  checker.check(
    vk::isValidDebugName("name") && !vk::isValidDebugName("") && !vk::isValidDebugName(nullptr),
    "isValidDebugName");

  using Formats = dakt::pair<VkFormat, VkFormat>;
  checker.check(vk::getSrgbFormatPair(VK_FORMAT_B8G8R8A8_SRGB)
                  == Formats(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB)
                  && vk::getSrgbFormatPair(VK_FORMAT_R8G8B8A8_UNORM)
                  == Formats(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB),
                "sRGB pair from either format");
  checker.check(vk::getSrgbFormatPair(VK_FORMAT_R16G16B16A16_SFLOAT)
                  == Formats(VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED),
                "format without an sRGB pair");

  const VkDebugUtilsLabelEXT Label = vk::makeLabel(kColor, "pass");
  checker.check(Label.sType
                  == VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT
                  && dakt::string_view(Label.pLabelName)
                  == "pass"
                  && Label.color[0]
                  == 1.0F
                  && Label.color[1]
                  == kHalf
                  && Label.color[2]
                  == 0.0F
                  && Label.color[3]
                  == 1.0F,
                "makeLabel");
  checker.check(vk::makeLabel(0U, "x").color[3] == 0.0F, "a zero color is transparent");

  // Value-initialized and then assigned: these structures have dozens of fields
  VkPhysicalDeviceVulkan12Features features12 = {};
  features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;

  VkPhysicalDeviceVulkan11Features features11 = {};
  features11.sType                   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
  features11.pNext                   = &features12;

  VkPhysicalDeviceFeatures2 features = {};
  features.sType                     = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features.pNext                     = &features11;

  const void* pConstHead             = &features;
  void*       pHead                  = &features11;

  checker.check(vk::scanChain(pConstHead, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
                  == &features12,
                "scanChain finds a later structure");
  checker.check(vk::scanChain(pHead, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES)
                  == &features11,
                "scanChain finds the head");
  checker.check(vk::scanChain(pConstHead, VK_STRUCTURE_TYPE_APPLICATION_INFO) == nullptr,
                "scanChain of a missing structure");

  dakt::vector<VkStructureType> visited;
  vk::iterChain(pConstHead, [&visited](const VkBaseInStructure* pStructure) -> void {
    visited.push_back(pStructure->sType);
  });
  checker.check(visited
                  == dakt::vector<VkStructureType>{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                  },
                "iterChain visits every structure in order");
}

void checkExtensions(test::Checker& checker) {
  auto extensions = dakt::to_array<VkExtensionProperties>({
   vk::makeExtension("VK_KHR_swapchain"),
   vk::makeExtension("VK_EXT_robustness2"),
   vk::makeExtension("VK_KHR_maintenance5"),
  });

  checker.check(
    vk::extensionName(extensions[0]) == "VK_KHR_swapchain" && extensions[0].specVersion == 0U,
    "makeExtension");

  dakt::ranges::sort(extensions, vk::SortExtension());
  checker.check(vk::extensionName(extensions[0])
                  == "VK_EXT_robustness2"
                  && vk::extensionName(extensions[1])
                  == "VK_KHR_maintenance5"
                  && vk::extensionName(extensions[2])
                  == "VK_KHR_swapchain",
                "SortExtension orders by name");

  checker.check(VkExtent2D{.width = 1U, .height = 2U}
                  == VkExtent2D{.width = 1U, .height = 2U}
                  && VkExtent2D{.width = 1U, .height = 2U}
                  != VkExtent2D{.width = 2U, .height = 1U},
                "VkExtent2D comparison");
  checker.check(VkOffset3D{.x = 1, .y = 2, .z = 3}
                  == VkOffset3D{.x = 1, .y = 2, .z = 3}
                  && VkOffset3D{.x = 1, .y = 2, .z = 3}
                  != VkOffset3D{.x = 1, .y = 2, .z = 4},
                "VkOffset3D comparison");
  checker.check(VkExtent3D{.width = 1U, .height = 2U, .depth = 3U}
                  != VkExtent3D{.width = 1U, .height = 2U, .depth = 4U}
                  && VkOffset2D{.x = 1, .y = 2}
                  == VkOffset2D{.x = 1, .y = 2},
                "VkExtent3D and VkOffset2D comparison");
}

auto run() -> int {
  test::Checker checker;

  checkSubresources(checker);
  checkAspects(checker);
  checkMisc(checker);
  checkExtensions(checker);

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
