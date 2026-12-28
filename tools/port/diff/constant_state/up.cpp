#include "dxvk_constant_state.h"
#include "common.inc"
using namespace dxvk;
#define N(x) Dxvk##x
#include "body.inc"
const Api& api_up() { return g_api; }
