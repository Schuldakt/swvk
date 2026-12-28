// Stands in for upstream's image: writes the views that are created to the trace.
#pragma once
#include <unordered_map>
#include <vector>
#include "dxvk_hash.h"
#include "dxvk_memory.h"
#include "dxvk_sparse.h"
#include "dxvk_pipelayout.h"
#include "../util/util_small_vector.h"
#include "trace.inc"
namespace dxvk {
#define IMAGE DxvkImage
#define VIEW DxvkImageView
#define KEY DxvkImageViewKey
#include "image.inc"
}
