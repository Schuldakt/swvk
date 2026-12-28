// Included before everything else in upstream's half: the real headers with other class names, and
// then classes of the harness under the real names. The guards keep the real ones out after that.
#pragma once
#define UPSTREAM 1
#define HUD_VARIABLE "DXVK_HUD"
#define N(x) Dxvk##x
#define DxvkDevice RealDevice
#define DxvkCommandList RealCommandList
#define DxvkImage RealImage
#define DxvkImageView RealImageView
#define DxvkBuffer RealBuffer
#define DxvkBufferView RealBufferView
#define DxvkSampler RealSampler
#define DxvkGpuQuery RealGpuQuery
#define DxvkResourceAllocation RealResourceAllocation
#define Presenter RealPresenter
#include <dxvk/dxvk_device.h>
#include <dxvk/dxvk_context.h>
#undef DxvkDevice
#undef DxvkCommandList
#undef DxvkImage
#undef DxvkImageView
#undef DxvkBuffer
#undef DxvkBufferView
#undef DxvkSampler
#undef DxvkGpuQuery
#undef DxvkResourceAllocation
#undef Presenter
#include "common.inc"
namespace dxvk {
class DxvkBuffer; class DxvkBufferView; class DxvkImage; class DxvkImageView; class DxvkSampler; class DxvkGpuQuery; class DxvkCommandList; class DxvkDevice; class Presenter;
}
