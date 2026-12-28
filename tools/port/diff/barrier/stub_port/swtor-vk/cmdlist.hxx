// Stands in for the port's command list, device, buffers and images.
#pragma once
#include <core/config>
#include <vector>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>
#include "common.inc"
DAKTLIB_BEGIN_NAMESPACE_SWVK
enum class SwvkCmdBuffer : uint8t { kExecBuffer, kInitBuffer, kInitBarriers, kSdmaBuffer, kSdmaBarriers };
#define N(x) Swvk##x
#define FORMAT SwvkFormatInfo
#include "resources.inc"
  void cmdPipelineBarrier(SwvkCmdBuffer cmd, const VkDependencyInfo& d) { write(uint32_t(cmd), d); }
};
#undef N
#undef FORMAT
DAKTLIB_END_NAMESPACE_SWVK
