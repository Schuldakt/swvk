// Stands in for the port's header, see device.hxx.
#pragma once
#include <swtor-vk/device.hxx>
namespace dakt::swvk {
  class SwvkContext : public RcObject {
  public:
    std::atomic<uint64_t> chunks = { 0u };
    void addStatCtr(SwvkStatCounter c, uint64_t v) noexcept { if (c == SwvkStatCounter::kCsChunkCount) chunks += v; }
  };
}
