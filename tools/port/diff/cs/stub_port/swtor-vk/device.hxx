// Stands in for the port's header: the command stream only counts statistics on the device.
#pragma once
#include <core/config>
#include <atomic>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/stats.hxx>
namespace dakt::swvk {
  class SwvkDevice : public RcObject {
  public:
    std::atomic<uint64_t> syncs = { 0u };
    void addStatCtr(SwvkStatCounter c, uint64_t v) { if (c == SwvkStatCounter::kCsSyncCount) syncs += v; }
  };
}
