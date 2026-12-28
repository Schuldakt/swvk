// Stands in for upstream's device: only what dxvk_shader_builtin uses.
#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#include "dxvk_format.h"
#include "dxvk_shader.h"
namespace dxvk {
class DxvkDevice { public: DxvkShaderOptions getShaderCompileOptions() const { return { }; } };
}
