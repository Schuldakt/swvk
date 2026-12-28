/// @file constant_copy.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Packs the shader constants a shader uses into constant buffers
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_CONSTANT_COPY_HXX
#define SWVK_D3D9_CONSTANT_COPY_HXX

#include <core/config>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>

#include <util/small_vector.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Constant type
enum class D3D9ConstantType : uint8t {
  kFloat,
  kInt,
  kBool,
};

/// @brief A float constant that a shader defines itself
struct D3D9ImmediateFloatConstant {
    uint32t index = 0U;
    Vector4 value;
};

/// @brief Constant range
///
/// Used to set up the exact layout of a constant buffer. Constant indices for booleans must
/// actually be given in units of dwords rather than bits.
struct D3D9ConstantRange {
    /// Constant index in buffer
    uint16t dstIndex                   = 0U;
    /// Constant index in API state
    uint16t srcIndex                   = 0U;
    /// Number of constants to copy
    uint16t count                      = 0U;
    /// Whether this constant range is dynamically indexed (float only)
    bool isDynamicallyIndexed          = false;
    /// Whether this constant range is sourced from shader defined data rather than API state.
    /// Only useful with dynamic indexing.
    bool               isShaderDefined = false;

    [[nodiscard]] auto eq(const D3D9ConstantRange& other) const noexcept -> bool;
    [[nodiscard]] auto hash() const noexcept -> usize;
};

/// @brief Constant layout builder
class D3D9ConstantBufferLayout {

  public:
    /// @brief Creates a layout without any constants
    D3D9ConstantBufferLayout() = default;

    /// @brief Builds trivial constant layout containing a set number of constants
    ///
    /// Assumes static indexing, and will not try to pack any gaps.
    /// @param maxCount Maximum available constant count
    explicit D3D9ConstantBufferLayout(uint32t maxCount);

    /// @brief Builds constant layout for static indexing
    /// @param useMask Bit mask of constants accessed by the shader
    explicit D3D9ConstantBufferLayout(dakt::span<const uint32t> useMask);

    /// @brief Builds constant layout for dynamic indexing
    /// @param maxCount Maximum available constant count
    /// @param useMask Bit mask of statically indexed constants
    /// @param defData Actual shader-defined constant data
    D3D9ConstantBufferLayout(uint32t                                      maxCount,
                             dakt::span<const uint32t>                    useMask,
                             dakt::span<const D3D9ImmediateFloatConstant> defData);

    /// @returns The constant ranges, ordered by their index in the buffer
    [[nodiscard]] auto getRanges() const noexcept -> dakt::span<const D3D9ConstantRange> {
      return {m_ranges.data(), m_ranges.size()};
    }

    /// @brief Computes required constant count in buffer
    ///
    /// Multiply by constant size to get required buffer allocation size in bytes.
    /// @param valueCount Number of API constants with a non-default value. Useful to reduce the
    ///                   amount of memory used and copied for dynamic indexing if we can rely on
    ///                   robustness, but may be ignored or overridden if we do need to copy more
    ///                   data.
    /// @returns Number of constants required
    [[nodiscard]] auto computeConstantCount(uint32t valueCount) const noexcept -> uint32t {
      return dakt::clamp(valueCount, m_min_count, m_max_count);
    }

    /// @returns Whether the layout is dynamically indexed
    [[nodiscard]] auto isDynamicallyIndexed() const noexcept -> bool { return m_dynamic_indexing; }

    /// @brief Looks up remapped constant index by source index
    ///
    /// Only useful for statically indexed constant ranges.
    /// @param srcIndex Source constant index
    /// @returns Constant index in buffer, if found
    [[nodiscard]] auto findConstant(uint32t srcIndex) const noexcept -> dakt::optional<uint32t>;

    /// @returns Shader-defined constants, if any
    [[nodiscard]] auto getShaderDefinedConstants() const noexcept -> dakt::span<const Vector4> {
      return {m_constant_data.data(), m_constant_data.size()};
    }

    /// @brief Checks whether two layouts fully match
    ///
    /// Two identical layouts can use the same constant buffers.
    [[nodiscard]] auto eq(const D3D9ConstantBufferLayout& other) const noexcept -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;

  private:
    /// Number of ranges and shader-defined constants that need no memory allocation
    static constexpr usize                         kEmbeddedCount = 16U;

    SmallVector<D3D9ConstantRange, kEmbeddedCount> m_ranges;
    SmallVector<Vector4, kEmbeddedCount>           m_constant_data;

    uint32t                                        m_min_count        = 0U;
    uint32t                                        m_max_count        = 0U;
    bool                                           m_dynamic_indexing = false;

    /// @brief Adds a range, or extends the last one if the new one continues it
    void addRange(const D3D9ConstantRange& range);

    /// @brief Stores the values of a range of shader-defined constants
    void addConstantData(const D3D9ConstantRange&                     range,
                         dakt::span<const D3D9ImmediateFloatConstant> defData);
};

/// @brief Required constant buffer sizes, in bytes
struct D3D9ConstantBufferSizes {
    uint32t floatBufferSize = 0U;
    uint32t intBufferSize   = 0U;
    uint32t boolBufferSize  = 0U;
};

/// @brief Constant buffer copy arguments
///
/// Points to buffer storage and source constants. The buffers must be aligned to 16 bytes. What
/// is left of a buffer after its constants is filled with zeroes; an empty buffer is skipped.
struct D3D9ConstantBufferCopyArgs {
    dakt::span<dakt::byte> floatBuffer;
    dakt::span<dakt::byte> intBuffer;
    /// For HWVP shaders, this should be ignored and left empty
    dakt::span<dakt::byte> boolBuffer;

    /// API-defined constants
    dakt::span<const Vector4>  constFloatApi;
    dakt::span<const Vector4i> constIntApi;
    dakt::span<const uint32t>  constBoolApi;

    /// Number of non-default API float constants
    uint32t floatConstantCount = 0U;
    /// Whether to replace NaN floats with 0.0
    bool flushNan              = false;
};

/// @brief Per-shader constant copy helper
///
/// Allows efficiently copying shader constants to a constant buffer.
class D3D9ConstantBufferCopy {

  public:
    D3D9ConstantBufferCopy() = default;

    D3D9ConstantBufferCopy(D3D9ConstantBufferLayout floats,
                           D3D9ConstantBufferLayout ints,
                           D3D9ConstantBufferLayout bools) noexcept;

    /// @brief Retrieves constant layouts of a given type
    [[nodiscard]] auto getLayout(D3D9ConstantType type) const noexcept
      -> const D3D9ConstantBufferLayout&;

    /// @brief Computes amount of data to allocate and write
    /// @param floatCount Float count for dynamic indexing
    /// @returns Required constant buffer sizes for each type, in bytes
    [[nodiscard]] auto getAllocationSizes(uint32t floatCount) const noexcept
      -> D3D9ConstantBufferSizes;

    /// @brief Copies constant data to allocated buffers
    /// @param args Constant pointers and copy parameters
    void copyConstantData(const D3D9ConstantBufferCopyArgs& args) const noexcept;

    /// @brief Checks whether two layouts fully match
    [[nodiscard]] auto eq(const D3D9ConstantBufferCopy& other) const noexcept -> bool;

    [[nodiscard]] auto hash() const noexcept -> usize;

    /// @brief Retrieves globally unique constant buffer layout
    ///
    /// The returned pointer will never be invalidated, and this function will return the same
    /// pointer for compatible constant layouts. Thread-safe.
    /// @param floats Float constant layout
    /// @param ints Integer constant layout
    /// @param bools Boolean constant layout
    /// @returns Pointer to unique layout
    [[nodiscard]] static auto getOrCreate(D3D9ConstantBufferLayout floats,
                                          D3D9ConstantBufferLayout ints,
                                          D3D9ConstantBufferLayout bools)
      -> const D3D9ConstantBufferCopy*;

  private:
    D3D9ConstantBufferLayout m_float_layout;
    D3D9ConstantBufferLayout m_int_layout;
    D3D9ConstantBufferLayout m_bool_layout;

    template <bool FlushNan>
    void writeFloatBuffer(const D3D9ConstantBufferCopyArgs& args) const noexcept;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_CONSTANT_COPY_HXX
