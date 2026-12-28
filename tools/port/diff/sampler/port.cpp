#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <core/config>
#define private public
#include <swtor-vk/descriptor_info.hxx>
#undef private
#include <log/log.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/sampler.hxx>
#include "common.inc"
using namespace dakt::swvk;
#define N(x) Swvk##x
static StubVk* g_vk;
void Logger::info(const std::string&) { g_vk->logs[0]++; }
void Logger::warn(const std::string&) { g_vk->logs[1]++; }
void Logger::error(const std::string&) { g_vk->logs[2]++; }
SwvkDescriptorProperties::SwvkDescriptorProperties(SwvkDevice*) { }
static void setAlignment(SwvkDevice& d, VkDeviceSize a) { static SwvkDescriptorProperties p(nullptr); p.m_set_alignment = a; d.props = &p; }
// The stub buffer does not use the allocator
alignas(64) static std::byte g_allocator[64];
static SwvkSamplerPool* newPool(SwvkDevice* d) { return new SwvkSamplerPool(d, *reinterpret_cast<SwvkMemoryAllocator*>(g_allocator)); }
static Rc<SwvkResourceDescriptorHeap> newHeap(SwvkDevice* d) { return makeRc<SwvkResourceDescriptorHeap>(d); }
#include "body.inc"
Trace trace_up();
int main() {
  auto a = trace_up(), b = run(); size_t bad = 0;
  if (a.size() != b.size()) printf("size %zu %zu\n", a.size(), b.size());
  for (size_t i = 0; i < a.size() && i < b.size(); i++) if (a[i] != b[i] && bad++ < 5) printf("at %zu: %llx %llx\n", i, (unsigned long long)a[i], (unsigned long long)b[i]);
  printf("cases: %llu samplers returned, %llu of them the default one, %llu created in a used slot\n", (unsigned long long)g_samplers, (unsigned long long)g_defaults, (unsigned long long)g_recycled);
  printf("%zu checks, %zu mismatches\n", a.size(), bad);
  return bad || a.size() != b.size();
}
