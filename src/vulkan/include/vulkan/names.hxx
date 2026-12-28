/// @file names.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Text output for Vulkan enumerations and small structures
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_VULKAN_NAMES_HXX
#define SWVK_VULKAN_NAMES_HXX

#include <core/config> // IWYU pragma: keep

#include <ostream>

#include <vulkan/loader.hxx>

// These operators write the name of an enumerator, such as VK_FORMAT_R8G8B8A8_UNORM, or its
// numeric value if it has none here. They are declared in the global namespace, where the Vulkan
// types live, so that they are found from any namespace.

auto operator<<(dakt::ostream& os, VkPipelineCacheHeaderVersion e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkResult e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkFormat e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkImageType e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkImageTiling e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkImageLayout e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkImageViewType e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkPresentModeKHR e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkColorSpaceKHR e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkFrontFace e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkPolygonMode e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkBlendFactor e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkBlendOp e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkCompareOp e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkVertexInputRate e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkPrimitiveTopology e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkPresentStageFlagBitsEXT e) -> dakt::ostream&;

// Offsets and extents are written as their components in parentheses, such as (640,480)
auto operator<<(dakt::ostream& os, VkOffset2D e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkOffset3D e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkExtent2D e) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, VkExtent3D e) -> dakt::ostream&;

#endif // SWVK_VULKAN_NAMES_HXX
