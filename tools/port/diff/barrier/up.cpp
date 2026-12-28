// Compiled with the stubs in stub_up in place of the real command list, device, buffers and images.
#include "dxvk_cmdlist.h"
#include <algorithm>
#include <utility>
#define private public
#include "dxvk_barrier.h"
#undef private
#include "common.inc"
using namespace dxvk;
#define N(x) Dxvk##x
#define FMT DxvkFormatInfo
#define U48(x) bit::uint48_t(x)
#define ACCESS(x) DxvkAccess(x)
#define CMD(x) DxvkCmdBuffer(x)
#define VALID m_rootMaskValid
#define SUBTREE m_rootMaskSubtree
#define HEADER header
#define RANGE addressRange
#define OPVALUE(x) uint16_t(x)
static DxvkAccessOp OPS(uint32_t n, uint32_t v) { switch (n) { case 0: return DxvkAccessOp::None; case 1: return DxvkAccessOp::Or; case 2: return DxvkAccessOp::Add; default: return DxvkAccessOp(DxvkAccessOp::StoreUi, v); } }
namespace dxvk { Logger Logger::s_instance(""); }
static Counts g_counts;
#include "body.inc"
void case_up(uint64_t seed, Trace& out) { runCase(seed, out, g_counts); }
