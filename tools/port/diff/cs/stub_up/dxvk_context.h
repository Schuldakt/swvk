// Stands in for upstream's header, see dxvk_device.h.
#pragma once
#include "dxvk_device.h"
namespace dxvk {
  class DxvkContext : public RcObject {
  public:
    std::atomic<uint64_t> chunks = { 0u };
    void addStatCtr(DxvkStatCounter c, uint64_t v) { if (c == DxvkStatCounter::CsChunkCount) chunks += v; }
  };
}
