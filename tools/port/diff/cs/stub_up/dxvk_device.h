// Stands in for upstream's header: the command stream only counts statistics on the device.
#pragma once
#include <atomic>
#include <string>
#include "dxvk_stats.h"
#include "../util/log/log.h"
#include "../util/rc/util_rc.h"
#include "../util/rc/util_rc_ptr.h"
#include "../util/util_env.h"
#include "../util/util_error.h"
#include "../util/util_flags.h"
#include "../util/util_likely.h"
#include "../util/util_math.h"
#include "../util/util_time.h"
namespace dxvk {
  class DxvkDevice : public RcObject {
  public:
    std::atomic<uint64_t> syncs = { 0u };
    void addStatCtr(DxvkStatCounter c, uint64_t v) { if (c == DxvkStatCounter::CsSyncCount) syncs += v; }
  };
}
