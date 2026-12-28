#include <cmath>
#include "dxvk_buffer.h"
#define private public
#include "dxvk_descriptor_info.h"
#undef private
#include "dxvk_device.h"
#include "dxvk_descriptor_heap.h"
#include "dxvk_sampler.h"
#include "common.inc"
using namespace dxvk;
#define N(x) Dxvk##x
static StubVk* g_vk;
// Only the number of messages is compared
void Logger::info(const std::string&) { g_vk->logs[0]++; }
void Logger::warn(const std::string&) { g_vk->logs[1]++; }
void Logger::err(const std::string&) { g_vk->logs[2]++; }
DxvkDescriptorProperties::DxvkDescriptorProperties(DxvkDevice*) { }
DxvkDescriptorProperties::~DxvkDescriptorProperties() { }
static void setAlignment(DxvkDevice& d, VkDeviceSize a) { static DxvkDescriptorProperties p(nullptr); p.m_setAlignment = a; d.props = &p; }
static DxvkSamplerPool* newPool(DxvkDevice* d) { return new DxvkSamplerPool(d); }
static DxvkResourceDescriptorHeap* newHeap(DxvkDevice* d) { return new DxvkResourceDescriptorHeap(d); }
#include "body.inc"
Trace trace_up() { return run(); }
