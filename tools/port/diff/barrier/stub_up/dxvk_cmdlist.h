// Stands in for upstream's command list, device, buffers and images. The barrier sources are not touched.
#pragma once
#include <windows.h>
#include <vector>
#include "dxvk_access.h"
#include "dxvk_format.h"
#include "dxvk_pipelayout.h"
#include "../util/util_bit.h"
#include "../util/rc/util_rc_ptr.h"
#include "../vulkan/vulkan_util.h"
#include "common.inc"
namespace dxvk {
enum class DxvkCmdBuffer : uint32_t { ExecBuffer, InitBuffer, InitBarriers, SdmaBuffer, SdmaBarriers, Count };
#define N(x) Dxvk##x
#define FORMAT DxvkFormatInfo
#include "resources.inc"
  void cmdPipelineBarrier(DxvkCmdBuffer cmd, const VkDependencyInfo* d) { write(uint32_t(cmd), *d); }
};
#undef N
#undef FORMAT
}
