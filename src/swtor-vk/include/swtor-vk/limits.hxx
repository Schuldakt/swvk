/// @file limits.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fixed limits of the rendering backend
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_LIMITS_HXX
#define SWVK_SWTOR_VK_LIMITS_HXX

#include <core/config>

DAKTLIB_BEGIN_NAMESPACE_SWVK

inline constexpr usize kMaxNumRenderTargets        = 8U;
inline constexpr usize kMaxNumVertexAttributes     = 32U;
inline constexpr usize kMaxNumVertexBindings       = 32U;
inline constexpr usize kMaxNumXfbBuffers           = 4U;
inline constexpr usize kMaxNumXfbStreams           = 4U;
inline constexpr usize kMaxNumViewports            = 16U;
inline constexpr usize kMaxNumUniformBufferSlots   = 128U;
inline constexpr usize kMaxNumSamplerSlots         = 128U;
inline constexpr usize kMaxNumResourceSlots        = 1'024U;
inline constexpr usize kMaxNumQueuedCommandBuffers = 32U;
inline constexpr usize kMaxNumQueryCountPerPool    = 128U;
inline constexpr usize kMaxNumSpecConstants        = 20U;
inline constexpr usize kMaxUniformBufferSize       = 65'536U;
inline constexpr usize kMaxVertexBindingStride     = 2'048U;
inline constexpr usize kMaxTotalPushDataSize       = 256U;
inline constexpr usize kMaxSharedPushDataSize      = 32U;
inline constexpr usize kMaxPerStagePushDataSize    = 40U;
inline constexpr usize kMaxReservedPushDataSize    = 16U;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_LIMITS_HXX
