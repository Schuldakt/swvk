/// @file cases.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief C interface between the upstream wrapper and the driver of the Direct3D 9 differential
///        test. Plain types only: the two sides are compiled against different headers.
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TOOLS_PORT_D3D9_DIFF_CASES_HXX
#define SWVK_TOOLS_PORT_D3D9_DIFF_CASES_HXX

#include <cstddef>
#include <cstdint>

/// Number of results a format case writes
constexpr std::size_t kFormatResults = 24;
/// Number of results a state case writes
constexpr std::size_t kStateResults  = 40;

/// Same layout as D3DVERTEXELEMENT9
struct RawElement {
    std::uint16_t stream, offset;
    std::uint8_t  type, method, usage, usageIndex;
};

/// Everything a vertex declaration tells about itself
struct RawDeclaration {
    std::uint32_t fvf, flags, texcoordMask, streamMask, count;
    std::uint32_t sizes[16];
    RawElement    elements[64];
};

struct RawConstant {
    std::uint32_t index;
    float         value[4];
};

struct RawCopy {
    // Layout: 0 all constants, 1 static, 2 dynamic
    int                  kind;
    std::uint32_t        maxCount, maskLength, defCount, floatCount, boolCount;
    const std::uint32_t* mask;
    const RawConstant*   defs;
    const float*         floats;
    const int*           ints;
    const std::uint32_t* bools;
    bool                 flushNan;
    std::uint32_t        padding;
    // Results
    void*                floatOut;
    void*                intOut;
    void*                boolOut;
    std::uint32_t        sizes[3];
    std::uint64_t        hash;
    std::uint32_t        found[256];
};

/// Random parameters of the specialization constant setters
struct RawSpec {
    std::uint32_t v[24];
};

extern "C" {
void upSpecReset();
/// Applies every setter, writes the data and then what each setter returned
void upSpec(const RawSpec* in, void* data, std::uint32_t* changed);
void upLight(const float* light, const float* matrix, void* out);
bool upPlanesEqual(const void* a, const void* b);
bool upConstants(int kind, std::uint32_t* state, std::uint32_t start, const std::uint32_t* src, std::uint32_t count);
void upFormat(std::uint32_t format, std::uint32_t* out);
void upFormatPair(std::uint32_t a, std::uint32_t b, std::uint32_t* out);
void upState(std::uint32_t value, std::uint32_t extra, std::uint32_t* out);
void upDeclarationFvf(std::uint32_t fvf, RawDeclaration* out);
void upDeclarationElements(const RawElement* elements, std::uint32_t count, RawDeclaration* out);
void upCopy(RawCopy* copy);
void upName(int kind, std::uint32_t value, char* out, std::size_t size);
}

#endif // SWVK_TOOLS_PORT_D3D9_DIFF_CASES_HXX
