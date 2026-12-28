/// @file shader_cases.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief C interface between the upstream wrappers and the driver that compares shader validation,
///        shader analysis, the fixed-function shaders and the adapter. Plain types only: the two
///        sides are compiled against different headers.
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TOOLS_PORT_D3D9_DIFF_SHADER_CASES_HXX
#define SWVK_TOOLS_PORT_D3D9_DIFF_SHADER_CASES_HXX

#include <cstddef>
#include <cstdint>

/// Constants that are looked up in each layout
constexpr std::size_t kLookups = 600;

struct RawLayout {
    std::uint32_t minCount, maxCount, halfCount, dynamic, definedCount;
    std::uint32_t defined[32][4];
    std::uint32_t found[kLookups];
};

struct RawAnalysis {
    std::uint32_t valid, shaderType, major, minor, length;
    std::uint32_t floats, ints, bools, boolMask, dynamic;
    std::uint32_t definedFloats, definedInts, definedBools;
    std::uint32_t renderTargets, samplers, flatShading;
    std::uint32_t inputs;
    std::uint32_t semantics[32];
    /// Input for every semantic, or ~0
    std::uint32_t found[256];
    RawLayout     layouts[3];
    std::uint32_t sizes[3];
    /// Identity of the layout. Only comparable on the same side.
    const void*   layout;
};

/// A call of the validator
struct RawCall {
    /// 0 begin, 1 instruction, 2 end
    std::uint32_t        kind, line, count;
    const char*          file;
    const std::uint32_t* tokens;
};

struct RawReport {
    std::uint32_t call, line, unknown, id;
    const char*   file;
    char          message[256];
};

struct RawValidation {
    std::uint32_t results[1024];
    std::uint32_t reportCount;
    RawReport     reports[8];
};

struct RawBinding {
    std::uint32_t v[12];
};

struct RawModule {
    std::uint32_t stage, specMask, inputs, outputs, flat, sampleRate, bindingCount, pushMask;
    std::uint32_t heapCount, heap[3];
    std::uint32_t push[6][4];
    RawBinding    bindings[16];
    char          name[32];
};

/// What the driver and the options say about an adapter
struct RawAdapter {
    std::uint32_t vendorId, deviceId, driverId, colorCounts, depthCounts, depthBounds, feedbackLoop;
    std::uint32_t luidValid, extended, ordinal;
    std::uint8_t  uuid[16], luid[8];
    float         pointSize;
    const char*   name;
    std::int32_t  customVendorId, customDeviceId;
    const char*   customDesc;
    const char*   ratio;
    std::uint32_t refreshRate, shaderModel;
    bool          hideNvidia, hideNvk, hideAmd, hideIntel, disableA8, cubeDepth, df, x4r4g4b4, d32, modeCount;
};

/// Everything about an adapter that takes no format
struct RawAdapterInfo {
    std::uint32_t vendorId, results[6];
    std::uint8_t  identifier[1104], caps[304], luid[8], mode[24];
    std::uint32_t modeCount, modeResult;
    std::uint8_t  modes[1024][24];
};

extern "C" {
void upAnalyze(const std::uint32_t* words, std::size_t size, bool swvp, RawAnalysis* out);
void upValidate(const RawCall* calls, std::uint32_t count, RawValidation* out);
/// Whether every call succeeds. For any number of calls.
bool upAccepts(const RawCall* calls, std::uint32_t count);
void upFixedFunction(int kind, RawModule* out);
/// Semantics of the inputs of the fixed-function vertex shader
std::uint32_t upFixedFunctionInputs(std::uint32_t* out);
void          upCreateAdapter(const RawAdapter* in);
void          upAdapterInfo(std::uint32_t format, std::uint32_t scanline, RawAdapterInfo* out);
std::uint32_t upCheckFormat(std::uint32_t adapterFormat, std::uint32_t usage, std::uint32_t type, std::uint32_t format);
std::uint32_t upCheckMultiSample(std::uint32_t format, std::uint32_t type, std::uint32_t* quality);
void upCheckFormatPair(std::uint32_t a, std::uint32_t b, std::uint32_t* out);

/// The driver, implemented once for both sides
std::uint64_t fakeFormatFeatures(std::uint32_t format, bool linear);
std::uint32_t fakeSampleCounts(std::uint32_t format, std::uint32_t type, std::uint32_t tiling,
                               std::uint32_t usage, std::uint32_t flags);
}

#endif // SWVK_TOOLS_PORT_D3D9_DIFF_SHADER_CASES_HXX
