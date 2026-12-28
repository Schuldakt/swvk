/// @file ir.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Types, operands and instructions of the shader intermediate representation
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_IR_HXX
#define SWVK_DXBC_SPIRV_IR_IR_HXX

#include <core/config>
#include <core/flags>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <compare>
#include <concepts>
#include <functional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <dxbc-spirv/util/flags.hxx>
#include <dxbc-spirv/util/float16.hxx>
#include <dxbc-spirv/util/hash.hxx>
#include <util/bit.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

using util::Float16;

/// Fundamental scalar data type
enum class ScalarType : uint8t {
  /// Void type, for when an instruction returns nothing.
  kVoid        = 0U,

  /// Unknown type that has not been resolved. If the proper
  /// type cannot be inferred, this will be lowered to U32.
  kUnknown     = 1U,

  /// Unsized boolean. Does not use D3D semantics.
  kBool        = 2U,

  /// Signed integer types.
  kI8          = 3U,
  kI16         = 4U,
  kI32         = 5U,
  kI64         = 6U,

  /// Unsigned integer types.
  kU8          = 7U,
  kU16         = 8U,
  kU32         = 9U,
  kU64         = 10U,

  /// Float types.
  kF16         = 11U,
  kF32         = 12U,
  kF64         = 13U,

  /// Min precision types. These must be lowered to the corresponding
  /// 16-bit or 32-bit types depending on device support.
  kMinI16      = 14U,
  kMinU16      = 15U,
  kMinF16      = 16U,

  kMinF10      = 17U,

  /// Opaque descriptor types. Used for resource access.
  kSampler     = 22U,
  kCbv         = 23U,
  kSrv         = 24U,
  kUav         = 25U,
  kUavCounter  = 26U,
  kInputTarget = 27U,

  /// Number of values, including unused ones in between
  kCount       = 28U,
};

/// Number of bits that hold any scalar type
inline constexpr uint32t kScalarTypeBits = 5U;
static_assert(dakt::to_underlying(ScalarType::kCount) <= (1U << kScalarTypeBits));

/// @returns Size of a scalar type in bytes, or 0 if it has none. Types must be fully resolved for
///          this to be meaningful.
[[nodiscard]] constexpr auto byteSize(ScalarType type) noexcept -> uint32t {
  switch (type) {
    case ScalarType::kI8:
    case ScalarType::kU8     : return sizeof(uint8t);

    case ScalarType::kI16    :
    case ScalarType::kU16    :
    case ScalarType::kF16    : return sizeof(uint16t);

    case ScalarType::kUnknown:
    case ScalarType::kI32    :
    case ScalarType::kU32    :
    case ScalarType::kF32    : return sizeof(uint32t);

    case ScalarType::kI64    :
    case ScalarType::kU64    :
    case ScalarType::kF64    : return sizeof(uint64t);

    default                  : return 0U;
  }
}

/// @returns Size of a scalar type in bits
[[nodiscard]] constexpr auto bitWidth(ScalarType type) noexcept -> uint32t {
  return byteSize(type) * bit::kBitsPerByte;
}

/// @brief C++ types that have a matching scalar type
template <typename T>
concept ScalarValue = dakt::same_as<T, Float16>
                      || dakt::same_as<T, float>
                      || dakt::same_as<T, double>
                      || (dakt::integral<T> && sizeof(T) <= sizeof(uint64t));

namespace detail {

template <dakt::integral T> [[nodiscard]] consteval auto integerTypeOf() noexcept -> ScalarType {
  switch (sizeof(T)) {
    case sizeof(uint8t) : return dakt::signed_integral<T> ? ScalarType::kI8 : ScalarType::kU8;
    case sizeof(uint16t): return dakt::signed_integral<T> ? ScalarType::kI16 : ScalarType::kU16;
    case sizeof(uint32t): return dakt::signed_integral<T> ? ScalarType::kI32 : ScalarType::kU32;
    default             : return dakt::signed_integral<T> ? ScalarType::kI64 : ScalarType::kU64;
  }
}

} // namespace detail

/// @returns The scalar type that matches a C++ type
template <ScalarValue T> [[nodiscard]] consteval auto scalarTypeOf() noexcept -> ScalarType {
  if constexpr (dakt::same_as<T, bool>) {
    return ScalarType::kBool;
  } else if constexpr (dakt::same_as<T, Float16>) {
    return ScalarType::kF16;
  } else if constexpr (dakt::same_as<T, float>) {
    return ScalarType::kF32;
  } else if constexpr (dakt::same_as<T, double>) {
    return ScalarType::kF64;
  } else {
    return detail::integerTypeOf<T>();
  }
}

/// @brief Basic type
///
/// Either a scalar or a vector with two to four components.
class BasicType {
  public:
    constexpr BasicType() noexcept
        : BasicType(ScalarType::kVoid) {}

    constexpr explicit BasicType(ScalarType base) noexcept
        : BasicType(base, 1U) {}

    /// @param base Component type
    /// @param size Number of components. Both 0 and 1 give a scalar.
    constexpr explicit BasicType(ScalarType base, uint32t size) noexcept
        : m_base_type(base)
        , m_components(static_cast<uint8t>(size != 0U ? size - 1U : 0U)) {}

    /// @returns Component type
    [[nodiscard]] constexpr auto getBaseType() const noexcept -> ScalarType { return m_base_type; }

    /// @returns Number of components, which is 0 for void
    [[nodiscard]] constexpr auto getVectorSize() const noexcept -> uint32t {
      return isVoidType() ? 0U : m_components + 1U;
    }

    [[nodiscard]] constexpr auto isScalar() const noexcept -> bool { return m_components == 0U; }

    /// @returns Whether the type is a vector with two or more components
    [[nodiscard]] constexpr auto isVector() const noexcept -> bool { return m_components != 0U; }

    [[nodiscard]] constexpr auto isVoidType() const noexcept -> bool {
      return getBaseType() == ScalarType::kVoid;
    }

    [[nodiscard]] constexpr auto isUnknownType() const noexcept -> bool {
      return getBaseType() == ScalarType::kUnknown;
    }

    [[nodiscard]] constexpr auto isBoolType() const noexcept -> bool {
      return getBaseType() == ScalarType::kBool;
    }

    [[nodiscard]] constexpr auto isSignedIntType() const noexcept -> bool {
      switch (getBaseType()) {
        case ScalarType::kI8:
        case ScalarType::kI16:
        case ScalarType::kI32:
        case ScalarType::kI64:
        case ScalarType::kMinI16: return true;
        default                 : return false;
      }
    }

    [[nodiscard]] constexpr auto isUnsignedIntType() const noexcept -> bool {
      switch (getBaseType()) {
        case ScalarType::kU8:
        case ScalarType::kU16:
        case ScalarType::kU32:
        case ScalarType::kU64:
        case ScalarType::kMinU16: return true;
        default                 : return false;
      }
    }

    [[nodiscard]] constexpr auto isIntType() const noexcept -> bool {
      return isSignedIntType() || isUnsignedIntType();
    }

    [[nodiscard]] constexpr auto isFloatType() const noexcept -> bool {
      switch (getBaseType()) {
        case ScalarType::kF16:
        case ScalarType::kF32:
        case ScalarType::kF64:
        case ScalarType::kMinF16:
        case ScalarType::kMinF10: return true;
        default                 : return false;
      }
    }

    /// @returns Whether the type is a number. Unknown types count, since they become integers.
    [[nodiscard]] constexpr auto isNumericType() const noexcept -> bool {
      return isFloatType() || isIntType() || isUnknownType();
    }

    [[nodiscard]] constexpr auto isMinPrecisionType() const noexcept -> bool {
      switch (getBaseType()) {
        case ScalarType::kMinI16:
        case ScalarType::kMinU16:
        case ScalarType::kMinF16:
        case ScalarType::kMinF10: return true;
        default                 : return false;
      }
    }

    /// @returns Size of the whole vector in bytes
    [[nodiscard]] constexpr auto byteSize() const noexcept -> uint32t {
      return ir::byteSize(getBaseType()) * getVectorSize();
    }

    /// @returns Required alignment, which is the size of one component
    [[nodiscard]] constexpr auto byteAlignment() const noexcept -> uint32t {
      return ir::byteSize(getBaseType());
    }

    [[nodiscard]] constexpr auto operator==(const BasicType& other) const noexcept
      -> bool = default;

    /// @returns Whether this is the scalar type @p other
    [[nodiscard]] constexpr auto operator==(ScalarType other) const noexcept -> bool {
      return *this == BasicType(other);
    }

    /// @returns Type for a C++ type
    template <ScalarValue T>
    [[nodiscard]] static constexpr auto of(uint32t vectorSize = 1U) noexcept -> BasicType {
      return BasicType(scalarTypeOf<T>(), vectorSize);
    }

  private:
    ScalarType m_base_type : kScalarTypeBits;
    /// Number of components after the first
    uint8t m_components    : 2;
};

static_assert(sizeof(BasicType) == sizeof(uint8t));

/// @brief Complete type
///
/// A complete type can be any of the following categories:
/// - A basic type, i.e. a plain scalar or vector, or void.
/// - A struct consisting of multiple basic types.
/// - An array of any of the above, with up to three dimensions.
///
/// Arrays can be unbounded or runtime-sized, in which case the outer-most dimension has a declared
/// size of 0.
///
/// As an example, the type @c vec4<f32>[n][] is a two-dimensional array of float vectors, where
/// @c n is the size of the inner dimension (index 0), and the outer dimension (index 1) has a size
/// not known at runtime.
class Type {
  public:
    static constexpr uint32t kMaxArrayDimensions = 3U;
    static constexpr uint32t kMaxStructMembers   = 512U;

    /// @brief Creates the void type
    Type()                                       = default;

    explicit Type(ScalarType base)
        : Type(BasicType(base)) {}

    explicit Type(BasicType base) {
      if (!base.isVoidType()) {
        addStructMember(base);
      }
    }

    explicit Type(ScalarType base, uint32t vectorSize)
        : Type(BasicType(base, vectorSize)) {}

    /// @returns Type of a struct member, or void if there is no such member. A basic type is its
    ///          own member 0, and arrays have the members of their elements.
    [[nodiscard]] auto getBaseType(uint32t memberIdx) const noexcept -> BasicType {
      return memberIdx < m_members.size() ? m_members[memberIdx] : BasicType();
    }

    [[nodiscard]] auto isVoidType() const noexcept -> bool {
      return !isArrayType() && m_members.empty();
    }

    /// @returns Whether the type is a scalar or vector, or void
    [[nodiscard]] auto isBasicType() const noexcept -> bool {
      return !isArrayType() && m_members.size() <= 1U;
    }

    [[nodiscard]] auto isScalarType() const noexcept -> bool {
      return isBasicType() && getBaseType(0U).isScalar();
    }

    [[nodiscard]] auto isVectorType() const noexcept -> bool {
      return isBasicType() && getBaseType(0U).isVector();
    }

    /// @returns Whether the type is a structure with multiple members, but not an array
    [[nodiscard]] auto isStructType() const noexcept -> bool {
      return !isArrayType() && m_members.size() > 1U;
    }

    [[nodiscard]] auto getStructMemberCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_members.size());
    }

    [[nodiscard]] auto isArrayType() const noexcept -> bool { return m_dimensions != 0U; }

    /// @returns Whether the type is an array where every dimension has a known size
    [[nodiscard]] auto isSizedArray() const noexcept -> bool {
      return isArrayType() && m_sizes[m_dimensions - 1U] != 0U;
    }

    /// @returns Whether the type is an array where the size of the outer-most dimension is not
    ///          known at compile time
    [[nodiscard]] auto isUnboundedArray() const noexcept -> bool {
      return isArrayType() && m_sizes[m_dimensions - 1U] == 0U;
    }

    [[nodiscard]] auto getArrayDimensions() const noexcept -> uint32t { return m_dimensions; }

    /// @returns Array size of a dimension. If 0, and if the dimension is valid, the size is not
    ///          known at compile time.
    [[nodiscard]] auto getArraySize(uint32t dimension) const noexcept -> uint32t {
      return dimension < m_dimensions ? m_sizes[dimension] : 0U;
    }

    /// @brief Overrides the size of an existing array dimension
    void setArraySize(uint32t dimension, uint32t size) noexcept {
      if (dimension < m_dimensions) {
        m_sizes[dimension] = static_cast<uint16t>(size);
      }
    }

    auto addStructMember(BasicType type) -> Type&;

    auto addStructMember(ScalarType type, uint32t count = 1U) -> Type& {
      return addStructMember(BasicType(type, count));
    }

    /// @brief Adds an outer array dimension
    /// @param size Array size. Pass 0 for an unbounded array.
    auto addArrayDimension(uint32t size) -> Type&;

    /// @brief Adds multiple array dimensions, inner-most first
    template <dakt::convertible_to<uint32t>... Args>
    auto addArrayDimensions(Args... sizes) -> Type& {
      (addArrayDimension(sizes), ...);
      return *this;
    }

    /// @returns Type that results from indexing into this type once. The index only matters for
    ///          struct types.
    [[nodiscard]] auto getSubType(uint32t index) const -> Type;

    /// @returns Scalar type at a flattened index. Useful to determine the operand type of a
    ///          constant definition.
    [[nodiscard]] auto resolveFlattenedType(uint32t index) const noexcept -> ScalarType;

    /// @returns Number of scalars in the type
    [[nodiscard]] auto computeFlattenedScalarCount() const noexcept -> uint32t;

    /// @returns Size of the outer-most array for an array type, the member count for a struct, and
    ///          the number of components for a vector
    [[nodiscard]] auto computeTopLevelMemberCount() const noexcept -> uint32t;

    /// @returns Index of the first scalar that belongs to a member. Useful when processing
    ///          constants.
    [[nodiscard]] auto computeScalarIndex(uint32t member) const -> uint32t;

    /// @returns Size of the type in bytes. If the outer-most array dimension is unsized, this is
    ///          the size of its elements.
    [[nodiscard]] auto byteSize() const noexcept -> uint32t;

    /// @returns Required alignment in bytes. This assumes scalar alignment, i.e. vectors are not
    ///          treated in any special way.
    [[nodiscard]] auto byteAlignment() const noexcept -> uint32t;

    /// @returns Offset of a member in bytes
    [[nodiscard]] auto byteOffset(uint32t member) const -> uint32t;

    [[nodiscard]] auto operator==(const Type& other) const noexcept -> bool;

    /// @returns Whether this is the basic type @p other
    [[nodiscard]] auto operator==(BasicType other) const noexcept -> bool {
      return other.isVoidType() ? isVoidType()
                                : !isVoidType() && isBasicType() && getBaseType(0U) == other;
    }

    /// @returns Whether this is the scalar type @p other
    [[nodiscard]] auto operator==(ScalarType other) const noexcept -> bool {
      return *this == BasicType(other);
    }

  private:
    /// Number of members stored in the object itself
    static constexpr uint32t kMaxEmbeddedMembers        = 8U;

    uint16t                  m_dimensions               = 0U;
    /// Array sizes, inner-most first. Entries past the dimension count have no meaning.
    dakt::array<uint16t, kMaxArrayDimensions>   m_sizes = {};
    SmallVector<BasicType, kMaxEmbeddedMembers> m_members;
};

/// Structured construct declaration for a block.
///
/// Set on a label to declare that the block-ending
/// branch is part of an if, switch or loop construct.
enum class Construct : uint8t {
  kNone                = 0U,
  kStructuredSelection = 1U,
  kStructuredLoop      = 2U,
};

/// Resource kind.
enum class ResourceKind : uint8t {
  /// Typed buffer, must be declared with a scalar or vector type.
  kBufferTyped      = 0U,
  /// Structured buffer, must be declared with a struct or sized array type.
  /// The byte size of the type directly maps to the structure stride.
  kBufferStructured = 1U,
  /// Raw buffer, must be declared with a scalar type.
  kBufferRaw        = 2U,
  /// Image types. Like typed buffers, these must be declared
  /// with a scalar or vector type.
  kImage1D          = 3U,
  kImage1DArray     = 4U,
  kImage2D          = 5U,
  kImage2DArray     = 6U,
  kImage2DMS        = 7U,
  kImage2DMSArray   = 8U,
  kImageCube        = 9U,
  kImageCubeArray   = 10U,
  kImage3D          = 11U,
};

/// @returns Number of dimensions of a resource, not counting array layers
[[nodiscard]] constexpr auto resourceDimensions(ResourceKind kind) noexcept -> uint32t {
  switch (kind) {
    case ResourceKind::kBufferTyped:
    case ResourceKind::kBufferRaw:
    case ResourceKind::kBufferStructured:
    case ResourceKind::kImage1D:
    case ResourceKind::kImage1DArray    : return 1U;

    case ResourceKind::kImage2D         :
    case ResourceKind::kImage2DArray    :
    case ResourceKind::kImageCube       :
    case ResourceKind::kImageCubeArray  :
    case ResourceKind::kImage2DMS       :
    case ResourceKind::kImage2DMSArray  : return 2U;

    case ResourceKind::kImage3D         : return 3U;
  }

  assert(false);
  return 0U;
}

/// @returns Number of components of the address vector for a resource kind, not including the
///          array layer index
[[nodiscard]] constexpr auto resourceCoordComponentCount(ResourceKind kind) noexcept -> uint32t {
  switch (kind) {
    case ResourceKind::kBufferTyped:
    case ResourceKind::kBufferRaw:
    case ResourceKind::kImage1D:
    case ResourceKind::kImage1DArray    : return 1U;

    case ResourceKind::kBufferStructured:
    case ResourceKind::kImage2D         :
    case ResourceKind::kImage2DArray    :
    case ResourceKind::kImage2DMS       :
    case ResourceKind::kImage2DMSArray  : return 2U;

    case ResourceKind::kImageCube       :
    case ResourceKind::kImageCubeArray  :
    case ResourceKind::kImage3D         : return 3U;
  }

  assert(false);
  return 0U;
}

/// @returns Whether a resource has array layers
[[nodiscard]] constexpr auto resourceIsLayered(ResourceKind kind) noexcept -> bool {
  return kind
         == ResourceKind::kImage1DArray
         || kind
         == ResourceKind::kImage2DArray
         || kind
         == ResourceKind::kImage2DMSArray
         || kind
         == ResourceKind::kImageCubeArray;
}

[[nodiscard]] constexpr auto resourceIsMultisampled(ResourceKind kind) noexcept -> bool {
  return kind == ResourceKind::kImage2DMS || kind == ResourceKind::kImage2DMSArray;
}

[[nodiscard]] constexpr auto resourceIsBuffer(ResourceKind kind) noexcept -> bool {
  return kind
         == ResourceKind::kBufferTyped
         || kind
         == ResourceKind::kBufferStructured
         || kind
         == ResourceKind::kBufferRaw;
}

[[nodiscard]] constexpr auto resourceIsTyped(ResourceKind kind) noexcept -> bool {
  return kind != ResourceKind::kBufferStructured && kind != ResourceKind::kBufferRaw;
}

/// Primitive type declaration for tessellation and geometry.
enum class PrimitiveType : uint8t {
  /// Points. Legal as GS input, GS output, and tessellation primitives.
  kPoints       = 0U,
  /// Lines. Legal as GS input, GS output, and tessellation
  /// primitives. Also legal as a tessellation domain.
  kLines        = 1U,
  /// Lines with adjacency. Legal as GS input.
  kLinesAdj     = 2U,
  /// Triangles. Legal as GS input, GS output, tessellation
  /// primitives, and tessellation domain.
  kTriangles    = 3U,
  /// Triangles with adjacency. Legal as GS input.
  kTrianglesAdj = 4U,
  /// Quads. Only legal as a tessellation domain.
  kQuads        = 5U,

  /// First patch entry. Individual patch sizes have no declared
  /// enum, instead the integer enum value is used to calculate
  /// it. A patch with one vertex would have the value 7.
  /// Only valid for geometry shader input topologies.
  kPatch        = 6U,
};

/// Largest number of vertices in a patch
inline constexpr uint32t kMaxPatchVertexCount = 32U;

/// @returns Number of vertices of a primitive
[[nodiscard]] constexpr auto primitiveVertexCount(PrimitiveType type) noexcept -> uint32t {
  constexpr uint32t kTrianglesAdjVertices = 6U;

  switch (type) {
    case PrimitiveType::kPoints      : return 1U;
    case PrimitiveType::kLines       : return 2U;
    case PrimitiveType::kLinesAdj    : return 4U;
    case PrimitiveType::kTriangles   : return 3U;
    case PrimitiveType::kTrianglesAdj: return kTrianglesAdjVertices;

    default:
      {
        const uint32t PatchSize =
          uint32t{dakt::to_underlying(type)} - dakt::to_underlying(PrimitiveType::kPatch);

        assert(PatchSize >= 1U && PatchSize <= kMaxPatchVertexCount);
        return PatchSize;
      }
  }
}

/// Triangle winding order for tessellation
enum class TessWindingOrder : uint8t {
  kCcw = 0U,
  kCw  = 1U,
};

/// Tessellation partitioning
enum class TessPartitioning : uint8t {
  kInteger   = 0U,
  kFractOdd  = 1U,
  kFractEven = 2U,
};

/// Built-in input or output declaration
enum class BuiltIn : uint8t {
  /// Vertex position in any geometry stage, or fragment location in
  /// pixel shaders. Uses SPIR-V semantics for the .w coordinate.
  /// Must be declared as a four-component float vector.
  kPosition                = 0U,
  /// Clip distances. Must be declared as a sized float array.
  kClipDistance            = 1U,
  /// Cull distances. Must be declared as a sized float array.
  kCullDistance            = 2U,
  /// Vertex ID, starting at 0. Uses D3D semantics. Must be declared
  /// as a scalar unsigned integer.
  kVertexId                = 3U,
  /// Instance ID, starting at 0. Uses D3D semantics. Must be
  /// declared as a scalar unsigned integer.
  kInstanceId              = 4U,
  /// Primitive ID, starting at 0. Uses D3D semantics. Must be
  /// declared as a scalar unsigned integer. Can be written by
  /// certain shader stages.
  kPrimitiveId             = 5U,
  /// Render target layer. Must be declared as an unsigned integer.
  kLayerIndex              = 6U,
  /// Viewport index. Must be declared as an unsigned integer.
  kViewportIndex           = 7U,
  /// Incoming geometry shader vertex count.
  kGsVertexCountIn         = 8U,
  /// Geometry shader instance ID. Must be declared as an unsigned integer.
  kGsInstanceId            = 9U,
  /// Incoming tessellation control point count. Must be declared as an
  /// unsigned integer.
  kTessControlPointCountIn = 10U,
  /// Tessellation control point ID. Must be declared as an unsigned integer.
  kTessControlPointId      = 11U,
  /// Tessellation coordinates in domain shaders. Must be declared
  /// as a three-component float vector.
  kTessCoord               = 12U,
  /// Inner tesellation factors. Must be declared as a sized float array.
  kTessFactorInner         = 13U,
  /// Outer tesellation factors. Must be declared as a sized float array.
  kTessFactorOuter         = 14U,
  /// Rasterizer sample count. Must be declared as an unsigned integer.
  kSampleCount             = 15U,
  /// Sample ID in fragment shader. Must be declared as a scalar
  /// unsigned integer. Its use will trigger sample rate shading.
  kSampleId                = 16U,
  /// Sample position in fragment shader. Must be declared as a scalar
  /// unsigned integer. Its use will trigger sample rate shading. Note
  /// that this follows D3D semantics, i.e. values are relative to the
  /// pixel center and range from -0.5 to 0.5.
  kSamplePosition          = 17U,
  /// Sample mask in fragment shader. Must be declared as a scalar unsigned
  /// integer to follow D3D semantics. Can be used as input and output.
  kSampleMask              = 18U,
  /// Front-face flag in fragment shader. Must be declared as a boolean.
  kIsFrontFace             = 19U,
  /// Fragment depth in fragment shader. Output only. Must be declared as
  /// a scalar float.
  kDepth                   = 20U,
  /// Stencil reference in fragment shader. Output only. Must be declared
  /// as a scalar unsigned integer.
  kStencilRef              = 21U,
  /// Whether the current fragment is fully covered. Only valid in fragment
  /// shaders. Must be a boolean.
  kIsFullyCovered          = 22U,
  /// Workgroup ID in compute shader. Must be declared as a three-component
  /// unsigned integer vector.
  kWorkgroupId             = 23U,
  /// Global thread ID in compute shader. Must be declared as a
  /// three-component unsigned integer vector.
  kGlobalThreadId          = 24U,
  /// Local thread ID in compute shader. Must be declared as a
  /// three-component unsigned integer vector.
  kLocalThreadId           = 25U,
  /// Flattened local thread ID in compute shader. Must be declared
  /// as a scalar unsigned integer.
  kLocalThreadIndex        = 26U,
  /// Point size, used in pre-raster stages.
  kPointSize               = 27U,
  /// Maximum tessellation factor
  kTessFactorLimit         = 28U,
  /// Coordinate of a fragment within a point
  kPointCoord              = 29U,
  /// Alpha test parameters, laid out as follows:
  /// - Alpha test comparison mode (u32)
  /// - Alpha test precision bits (u32, 4 bits)
  /// - Alpha reference value (u32, 8 bits)
  kLegacyAlphaTest         = 30U,
  /// Fog parameters, laid out as follows:
  /// - Fog enablement (bool)
  /// - Fog mode for the current stage (u32)
  /// - Fog color (vec3<f32>)
  /// - Fog distance scale (f32)
  /// - Fog distance end (f32)
  /// - Fog density (f32)
  kLegacyFog               = 31U,
  /// Clipping planes, laid out as follows:
  /// - Number of enabled planes (u32)
  /// - Actual plane parameters (six vec4<f32>)
  kLegacyClipPlanes        = 32U,
  /// Point size parameters, laid out as follows:
  /// - Point sprite mode enablement (bool)
  /// - Point size render state (f32)
  /// - Minimum point size (f32)
  /// - Maximum point size (f32)
  kLegacyPointArgs         = 33U,
  /// Bound sampler and texture parameters, as
  /// an array of structures laid out as follows:
  /// - Bound texture type (u32)
  /// - Flag indicating whether depth compare should be used (bool)
  /// - Flag indicating whether coordinates should be projected (bool)
  /// - Flag indicating whether the bound texture is null (bool)
  /// - Flag indicating whether gather instructions should be used (bool)
  /// - Depth reference scaling factor (f32), usually 1.0
  kLegacySamplerState      = 34U,
  /// Legacy fixed-function texture stage data required for certain
  /// texture instructions. Array of structures laid out as follows:
  /// - Bump matrix (two vec2<f32>)
  /// - Bump scale (f32)
  /// - Bump offset (f32)
  kLegacyTextureStage      = 35U,
  /// Legacy boolean constants, as an array of bools.
  kLegacyConstBool         = 36U,
  /// Legacy integer constants, as an array of vec4<i32>.
  kLegacyConstInt          = 37U,
  /// Legacy float constants, as an array of vec4<f32>.
  kLegacyConstFloat        = 38U,
};

/// Legacy alpha test struct layout
enum class LegacyAlphaTestLayout : uint8t {
  kAlphaCompareOp = 0U,
  kAlphaPrecision = 1U,
  kAlphaRef       = 2U,
};

/// @returns Type of @c BuiltIn::kLegacyAlphaTest
[[nodiscard]] auto makeLegacyAlphaTestType() -> Type;

/// Legacy fog struct layout
enum class LegacyFogLayout : uint8t {
  kFogEnable  = 0U,
  kFogUseZ    = 1U,
  kFogMode    = 2U,
  kFogColor   = 3U,
  kFogScale   = 4U,
  kFogEnd     = 5U,
  kFogDensity = 6U,
};

/// @returns Type of @c BuiltIn::kLegacyFog
[[nodiscard]] auto makeLegacyFogType() -> Type;

/// Legacy clip plane struct layout
enum class LegacyClipPlaneLayout : uint8t {
  kClipPlaneCount = 0U,
  kClipPlane0     = 1U,
  kClipPlane1     = 2U,
  kClipPlane2     = 3U,
  kClipPlane3     = 4U,
  kClipPlane4     = 5U,
  kClipPlane5     = 6U,
};

/// @returns Type of @c BuiltIn::kLegacyClipPlanes
[[nodiscard]] auto makeLegacyClipPlaneType() -> Type;

/// Legacy point size struct layout
enum class LegacyPointArgsLayout : uint8t {
  kIsPointSprite = 0U,
  kPointSize     = 1U,
  kPointSizeMin  = 2U,
  kPointSizeMax  = 3U,
};

/// @returns Type of @c BuiltIn::kLegacyPointArgs
[[nodiscard]] auto makeLegacyPointArgsType() -> Type;

/// Legacy sampler state layout
enum class LegacySamplerStateLayout : uint8t {
  kTextureType     = 0U,
  kUseDepthCompare = 1U,
  kUseProjection   = 2U,
  kIsNull          = 3U,
  kUseGather       = 4U,
  kDrefClamp       = 5U,
  kDrefScale       = 6U,
};

/// @returns Type of @c BuiltIn::kLegacySamplerState
/// @param count Array size, or 0 for a single structure
[[nodiscard]] auto makeLegacySamplerStateType(uint32t count) -> Type;

/// Legacy texture stage parameters
enum class LegacyTextureStageLayout : uint8t {
  kBumpMat0   = 0U,
  kBumpMat1   = 1U,
  kBumpScale  = 2U,
  kBumpOffset = 3U,
};

/// @returns Type of @c BuiltIn::kLegacyTextureStage
/// @param count Array size, or 0 for a single structure
[[nodiscard]] auto makeLegacyTextureStageType(uint32t count) -> Type;

/// Atomic operation type
enum class AtomicOp : uint8t {
  kLoad            = 0U,
  kStore           = 1U,
  kExchange        = 2U,
  kCompareExchange = 3U,
  kAdd             = 4U,
  kSub             = 5U,
  kSMin            = 6U,
  kSMax            = 7U,
  kUMin            = 8U,
  kUMax            = 9U,
  kAnd             = 10U,
  kOr              = 11U,
  kXor             = 12U,
  kInc             = 13U,
  kDec             = 14U,
};

/// UAV flags
enum class UavFlag : uint8t {
  kNone              = 0U,

  kCoherent          = 1U << 0,
  kReadOnly          = 1U << 1,
  kWriteOnly         = 1U << 2,
  kRasterizerOrdered = 1U << 3,
  kFixedFormat       = 1U << 4,
};

using UavFlags = dakt::Flags<UavFlag>;

/// Interpolation mode flags
enum class InterpolationMode : uint8t {
  kNone          = 0U,

  kFlat          = 1U << 0,
  kCentroid      = 1U << 1,
  kSample        = 1U << 2,
  kNoPerspective = 1U << 3,
};

using InterpolationModes = dakt::Flags<InterpolationMode>;

/// Shader stage flags
enum class ShaderStage : uint8t {
  kNone     = 0U,

  kPixel    = 1U << 0,
  kVertex   = 1U << 1,
  kGeometry = 1U << 2,
  kHull     = 1U << 3,
  kDomain   = 1U << 4,
  kCompute  = 1U << 5,
};

using ShaderStageMask = dakt::Flags<ShaderStage>;

/// Scope
enum class Scope : uint8t {
  kThread    = 0U,
  kQuad      = 1U,
  kSubgroup  = 2U,
  kWorkgroup = 3U,
  kGlobal    = 4U,
};

/// Memory type flags
enum class MemoryType : uint8t {
  kNone = 0U,

  kLds  = 1U << 0,
  kUav  = 1U << 1,
};

using MemoryTypeFlags = dakt::Flags<MemoryType>;

/// Floating point round mode
enum class RoundMode : uint8t {
  kNone        = 0U,

  kZero        = 1U << 0,
  kNearestEven = 1U << 1,
  kNegativeInf = 1U << 2,
  kPositiveInf = 1U << 3,
};

using RoundModes = dakt::Flags<RoundMode>;

/// Floating point denorm mode
enum class DenormMode : uint8t {
  kNone     = 0U,

  kFlush    = 1U << 0,
  kPreserve = 1U << 1,
};

using DenormModes = dakt::Flags<DenormMode>;

/// Derivative mode
enum class DerivativeMode : uint8t {
  kDefault = 0U,
  kCoarse  = 1U,
  kFine    = 2U,
};

/// ROV lock scope
enum class RovScope : uint8t {
  kNone     = 0U,

  kSample   = 1U << 0,
  kPixel    = 1U << 1,
  kVrsBlock = 1U << 2,
};

using RovScopes = dakt::Flags<RovScope>;

/// @brief SSA definition
///
/// Stores a unique ID that refers to an operation. An ID of 0 is a null definition and does not
/// refer to any operation.
class SsaDef {
  public:
    constexpr SsaDef() = default;

    constexpr explicit SsaDef(uint32t id) noexcept
        : m_id(id) {}

    /// @returns The ID. Used primarily for serialization and look-up purposes.
    [[nodiscard]] constexpr auto getId() const noexcept -> uint32t { return m_id; }

    /// @returns Whether the definition is not null
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return m_id != 0U; }

    [[nodiscard]] constexpr auto     operator<=>(const SsaDef& other) const noexcept
      -> dakt::strong_ordering = default;

  private:
    uint32t m_id = 0U;
};

/// Opcodes
enum class OpCode : uint16t {
  kUnknown                = 0U,

  kEntryPoint             = 1U,
  kSemantic               = 2U,
  kDebugName              = 3U,
  kDebugMemberName        = 4U,

  kConstant               = 8U,
  kUndef                  = 9U,

  kSetCsWorkgroupSize     = 16U,
  kSetGsInstances         = 17U,
  kSetGsInputPrimitive    = 18U,
  kSetGsOutputVertices    = 19U,
  kSetGsOutputPrimitive   = 20U,
  kSetPsEarlyFragmentTest = 21U,
  kSetPsDepthGreaterEqual = 22U,
  kSetPsDepthLessEqual    = 23U,
  kSetTessPrimitive       = 24U,
  kSetTessDomain          = 25U,
  kSetTessControlPoints   = 26U,
  kSetFpMode              = 27U,

  kDclInput               = 32U,
  kDclInputBuiltIn        = 33U,
  kDclOutput              = 34U,
  kDclOutputBuiltIn       = 35U,
  kDclSpecConstant        = 36U,
  kDclPushData            = 37U,
  kDclSampler             = 38U,
  kDclCbv                 = 39U,
  kDclSrv                 = 40U,
  kDclUav                 = 41U,
  kDclUavCounter          = 42U,
  kDclLds                 = 43U,
  kDclScratch             = 44U,
  kDclTmp                 = 45U,
  kDclParam               = 46U,
  kDclXfb                 = 47U,
  kDclInputTarget         = 48U,

  /// Last valid opcode for declarative instructions
  kLastDeclarative        = 63U,

  kFunction               = 64U,
  kFunctionEnd            = 65U,
  kFunctionCall           = 66U,

  kLabel                  = 96U,
  kBranch                 = 97U,
  kBranchConditional      = 98U,
  kSwitch                 = 99U,
  kUnreachable            = 100U,
  kReturn                 = 101U,
  kPhi                    = 102U,

  kScopedIf               = 128U,
  kScopedElse             = 129U,
  kScopedEndIf            = 130U,
  kScopedLoop             = 131U,
  kScopedLoopBreak        = 132U,
  kScopedLoopContinue     = 133U,
  kScopedEndLoop          = 134U,
  kScopedSwitch           = 135U,
  kScopedSwitchCase       = 136U,
  kScopedSwitchDefault    = 137U,
  kScopedSwitchBreak      = 138U,
  kScopedEndSwitch        = 139U,

  kBarrier                = 160U,

  kConvertFtoF            = 192U,
  kConvertFtoI            = 193U,
  kConvertItoF            = 194U,
  kConvertItoI            = 195U,
  kConvertF32toPackedF16  = 196U,
  kConvertPackedF16toF32  = 197U,
  kCast                   = 198U,
  kConsumeAs              = 199U,

  /// unused opcode 224
  kCompositeExtract       = 225U,
  kCompositeConstruct     = 226U,

  kCheckSparseAccess      = 256U,

  kParamLoad              = 288U,
  kTmpLoad                = 289U,
  kTmpStore               = 290U,
  kScratchLoad            = 291U,
  kScratchStore           = 292U,
  kLdsLoad                = 293U,
  kLdsStore               = 294U,
  kPushDataLoad           = 295U,
  kInputTargetLoad        = 296U,
  kInputLoad              = 297U,
  kOutputLoad             = 298U,
  kOutputStore            = 299U,
  kDescriptorLoad         = 300U,
  kBufferLoad             = 301U,
  kBufferStore            = 302U,
  kBufferQuerySize        = 303U,
  kMemoryLoad             = 304U,
  kMemoryStore            = 305U,
  kConstantLoad           = 306U,

  kLdsAtomic              = 320U,
  kBufferAtomic           = 321U,
  kImageAtomic            = 322U,
  kCounterAtomic          = 323U,
  kMemoryAtomic           = 324U,

  kImageLoad              = 352U,
  kImageStore             = 353U,
  kImageQuerySize         = 354U,
  kImageQueryMips         = 355U,
  kImageQuerySamples      = 356U,
  kImageSample            = 357U,
  kImageGather            = 358U,
  kImageComputeLod        = 359U,

  kPointer                = 384U,

  kEmitVertex             = 416U,
  kEmitPrimitive          = 417U,

  kDemote                 = 448U,

  kInterpolateAtCentroid  = 480U,
  kInterpolateAtSample    = 481U,
  kInterpolateAtOffset    = 482U,

  kDerivX                 = 512U,
  kDerivY                 = 513U,

  kRovScopedLockBegin     = 544U,
  kRovScopedLockEnd       = 545U,

  kFEq                    = 576U,
  kFNe                    = 577U,
  kFLt                    = 578U,
  kFLe                    = 579U,
  kFGt                    = 580U,
  kFGe                    = 581U,
  kFIsNan                 = 582U,
  kIEq                    = 583U,
  kINe                    = 584U,
  kSLt                    = 585U,
  kSLe                    = 586U,
  kSGt                    = 587U,
  kSGe                    = 588U,
  kULt                    = 589U,
  kULe                    = 590U,
  kUGt                    = 591U,
  kUGe                    = 592U,

  kBAnd                   = 608U,
  kBOr                    = 609U,
  kBEq                    = 610U,
  kBNe                    = 611U,
  kBNot                   = 612U,

  kSelect                 = 640U,

  kFAbs                   = 672U,
  kFNeg                   = 673U,
  kFAdd                   = 674U,
  kFSub                   = 675U,
  kFMul                   = 676U,
  kFMulLegacy             = 677U,
  kFMad                   = 678U,
  kFMadLegacy             = 679U,
  kFDiv                   = 680U,
  kFRcp                   = 681U,
  kFSqrt                  = 682U,
  kFRsq                   = 683U,
  kFExp2                  = 684U,
  kFLog2                  = 685U,
  kFFract                 = 686U,
  kFRound                 = 687U,
  kFMin                   = 688U,
  kFMax                   = 689U,
  kFDot                   = 690U,
  kFDotLegacy             = 691U,
  kFClamp                 = 692U,
  kFSin                   = 693U,
  kFCos                   = 694U,
  kFPow                   = 695U,
  kFPowLegacy             = 696U,
  kFSgn                   = 697U,
  kFDotAdd                = 698U,
  kFDotAddLegacy          = 699U,
  kFLog2Legacy            = 700U,

  kIAnd                   = 704U,
  kIOr                    = 705U,
  kIXor                   = 706U,
  kINot                   = 707U,
  kIBitInsert             = 708U,
  kUBitExtract            = 709U,
  kSBitExtract            = 710U,
  kIShl                   = 711U,
  kSShr                   = 712U,
  kUShr                   = 713U,
  kIBitCount              = 714U,
  kIBitReverse            = 715U,
  kIFindLsb               = 716U,
  kSFindMsb               = 717U,
  kUFindMsb               = 718U,

  kIAdd                   = 736U,
  kIAddCarry              = 737U,
  kISub                   = 738U,
  kISubBorrow             = 739U,
  kIAbs                   = 740U,
  kINeg                   = 741U,
  kIMul                   = 742U,
  kSMulExtended           = 743U,
  kUMulExtended           = 744U,
  kUDiv                   = 745U,
  kUMod                   = 746U,
  kSMin                   = 747U,
  kSMax                   = 748U,
  kSClamp                 = 749U,
  kUMin                   = 750U,
  kUMax                   = 751U,
  kUClamp                 = 752U,
  kUMSad                  = 753U,

  kDrain                  = 992U,

  kEvalIsSame             = 993U,

  /// Number of values, including unused ones in between
  kCount                  = 994U,
};

/// Number of bits that hold any opcode
inline constexpr uint32t kOpCodeBits = 10U;
static_assert(dakt::to_underlying(OpCode::kCount) <= (1U << kOpCodeBits));

/// Operation flags
enum class OpFlag : uint8t {
  kNone           = 0U,

  /// Flag to indicate that the instruction cannot be used
  /// in transforms that would affect the result.
  kPrecise        = 1U << 0,
  /// Flag to indicate that any transforms performed on the given
  /// expression must be invariant, i.e. must be the performed the
  /// same way in all shaders, and must not take usage of similar
  /// expressions within the same shader into account.
  kInvariant      = 1U << 1,
  /// Instruction is explicitly marked as non-uniform.
  /// May be used for descriptor access.
  kNonUniform     = 1U << 2,
  /// Flag to indicate that the operation returns
  /// sparse feedback rather than raw data.
  kSparseFeedback = 1U << 3,
  /// Flag to indicate that a floating point operation
  /// will never have a NaN result.
  kNoNan          = 1U << 4,
  /// Flag to indicate that a floating point operation
  /// will never return a positive or negative infinity.
  kNoInf          = 1U << 5,
  /// Flag to indicate that the sign of a zero result
  /// does not need to be preserved.
  kNoSz           = 1U << 6,
  /// Flag to indicate that an array access is in bounds
  kInBounds       = 1U << 7,
};

using OpFlags = dakt::Flags<OpFlag>;

namespace detail {

template <typename T> inline constexpr bool    kIsFlags                    = false;
template <typename Enum> inline constexpr bool kIsFlags<dakt::Flags<Enum>> = true;

} // namespace detail

/// @brief Types that an operand can store
template <typename T>
concept OperandValue =
  ScalarValue<T> || dakt::same_as<T, SsaDef> || dakt::is_enum_v<T> || detail::kIsFlags<T>;

/// @brief Operand data
///
/// Stores either a reference to another instruction as an SSA definition, or a literal constant.
/// The operand does not know which of the two it is, nor the type of the literal.
class Operand {
  public:
    constexpr Operand() = default;

    /// @brief Stores a value. Signed integers are sign-extended to 64 bits.
    template <OperandValue T>
    constexpr explicit Operand(T value) noexcept
        : m_data(encode(value)) {}

    /// @brief Reads the operand as the given type
    ///
    /// Integers and enums that are smaller than the stored literal get its lower bits.
    template <OperandValue T> [[nodiscard]] constexpr auto as() const noexcept -> T {
      if constexpr (dakt::same_as<T, SsaDef>) {
        return SsaDef(static_cast<uint32t>(m_data));
      } else if constexpr (dakt::same_as<T, bool>) {
        return m_data != 0U;
      } else if constexpr (dakt::same_as<T, Float16>) {
        return Float16::fromRaw(static_cast<uint16t>(m_data));
      } else if constexpr (dakt::same_as<T, float>) {
        return dakt::bit_cast<float>(static_cast<uint32t>(m_data));
      } else if constexpr (dakt::same_as<T, double>) {
        return dakt::bit_cast<double>(m_data);
      } else if constexpr (dakt::is_enum_v<T>) {
        return static_cast<T>(static_cast<dakt::underlying_type_t<T>>(m_data));
      } else if constexpr (detail::kIsFlags<T>) {
        return T(static_cast<T::UnderlyingType>(m_data));
      } else {
        return static_cast<T>(m_data);
      }
    }

    /// @brief Appends the operand to a string, for operands that hold a literal string
    /// @returns Whether the string continues with the next operand, which is the case if there is
    ///          no null character in this one
    auto                         getToString(dakt::string& str) const -> bool;

    [[nodiscard]] constexpr auto operator==(const Operand& other) const noexcept -> bool = default;

  private:
    uint64t                                                   m_data = 0U;

    template <typename T> [[nodiscard]] static constexpr auto encode(T value) noexcept -> uint64t {
      if constexpr (dakt::same_as<T, SsaDef>) {
        return value.getId();
      } else if constexpr (dakt::same_as<T, Float16>) {
        return value.data;
      } else if constexpr (dakt::same_as<T, float>) {
        return dakt::bit_cast<uint32t>(value);
      } else if constexpr (dakt::same_as<T, double>) {
        return dakt::bit_cast<uint64t>(value);
      } else if constexpr (detail::kIsFlags<T>) {
        return static_cast<uint64t>(value.raw());
      } else {
        return static_cast<uint64t>(value);
      }
    }
};

static_assert(sizeof(Operand) == sizeof(uint64t));

/// @brief Types that can be passed as an operand
template <typename T> concept OperandArg = dakt::same_as<T, Operand> || OperandValue<T>;

/// @brief Instruction
class Op {
  public:
    Op() = default;

    /// @brief Creates an instruction with the given operands
    Op(OpCode opCode, OpFlags flags, Type resultType, dakt::span<const Operand> operands)
        : Op(opCode, flags, dakt::move(resultType), static_cast<uint32t>(operands.size())) {
      dakt::ranges::copy(operands, m_operands.begin());
    }

    /// @brief Creates an instruction with a number of zero operands
    Op(OpCode opCode, OpFlags flags, Type resultType, uint32t operandCount)
        : m_op_code(opCode)
        , m_flags(flags)
        , m_result_type(dakt::move(resultType)) {
      m_operands.resize(operandCount);
    }

    Op(OpCode opCode, Type resultType)
        : m_op_code(opCode)
        , m_result_type(dakt::move(resultType)) {}

    explicit Op(OpCode opCode)
        : m_op_code(opCode) {}

    Op(const Op&)                    = default;
    auto operator=(const Op&) -> Op& = default;

    /// @brief Moves an instruction. The source is an invalid instruction afterwards.
    Op(Op&& other) noexcept
        : m_def(dakt::exchange(other.m_def, SsaDef()))
        , m_op_code(dakt::exchange(other.m_op_code, OpCode::kUnknown))
        , m_flags(dakt::exchange(other.m_flags, OpFlags()))
        , m_result_type(dakt::exchange(other.m_result_type, Type()))
        , m_operands(dakt::move(other.m_operands)) {}

    auto operator=(Op&& other) noexcept -> Op& {
      if (this != &other) {
        m_def         = dakt::exchange(other.m_def, SsaDef());
        m_op_code     = dakt::exchange(other.m_op_code, OpCode::kUnknown);
        m_flags       = dakt::exchange(other.m_flags, OpFlags());
        m_result_type = dakt::exchange(other.m_result_type, Type());
        m_operands    = dakt::move(other.m_operands);
      }

      return *this;
    }

    ~Op() = default;

    /// @returns SSA definition of the instruction
    ///
    /// This is valid even if the return type is void, so that all instructions can be referenced.
    /// The definition is assigned when the operation is added to a builder. Before that, it is a
    /// null definition and must not be used.
    [[nodiscard]] auto getDef() const noexcept -> SsaDef { return m_def; }

    [[nodiscard]] auto getOpCode() const noexcept -> OpCode { return m_op_code; }

    [[nodiscard]] auto getFlags() const noexcept -> OpFlags { return m_flags; }

    [[nodiscard]] auto getOperandCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_operands.size());
    }

    /// @returns An operand, or a null operand if there are not that many
    [[nodiscard]] auto getOperand(uint32t operandIdx) const noexcept -> Operand {
      return operandIdx < getOperandCount() ? m_operands[operandIdx] : Operand();
    }

    /// @returns Result type
    [[nodiscard]] auto getType() const noexcept -> const Type& { return m_result_type; }

    /// @brief Changes the opcode, which should be one with the same operands
    auto setOpCode(OpCode opCode) noexcept -> Op& {
      m_op_code = opCode;
      return *this;
    }

    auto setType(Type type) noexcept -> Op& {
      m_result_type = dakt::move(type);
      return *this;
    }

    auto setFlags(OpFlags flags) noexcept -> Op& {
      m_flags = flags;
      return *this;
    }

    /// @brief Appends an operand
    template <OperandArg T> auto addOperand(T arg) -> Op& {
      m_operands.push_back(Operand(arg));
      return *this;
    }

    /// @brief Appends any number of operands
    template <OperandArg... Args> auto addOperands(Args... args) -> Op& {
      (addOperand(args), ...);
      return *this;
    }

    /// @brief Appends a string as literal operands, eight characters each
    auto addLiteralString(dakt::string_view string) -> Op&;

    /// @brief Overrides an existing operand
    template <OperandArg T> auto setOperand(uint32t index, T arg) noexcept -> Op& {
      assert(index < getOperandCount());

      m_operands[index] = Operand(arg);
      return *this;
    }

    /// @brief Assigns the SSA definition. This is normally left to the builder, which does it when
    ///        the instruction is added.
    auto setSsaDef(SsaDef def) noexcept -> Op& {
      m_def = def;
      return *this;
    }

    /// @returns Whether the instruction is declarative
    [[nodiscard]] auto isDeclarative() const noexcept -> bool {
      return m_op_code <= OpCode::kLastDeclarative;
    }

    [[nodiscard]] auto isConstant() const noexcept -> bool {
      return m_op_code == OpCode::kConstant;
    }

    /// @returns Whether the instruction is an undefined value
    [[nodiscard]] auto isUndef() const noexcept -> bool { return m_op_code == OpCode::kUndef; }

    /// @returns Whether the instruction has a valid opcode
    [[nodiscard]] explicit operator bool() const noexcept { return m_op_code != OpCode::kUnknown; }

    /// @returns Index of the first literal operand
    ///
    /// Instructions with literal operands have them all at the end. If there are none, this is the
    /// number of operands.
    [[nodiscard]] auto getFirstLiteralOperandIndex() const noexcept -> uint32t;

    /// @returns The literal string that starts at the given operand
    [[nodiscard]] auto getLiteralString(uint32t index) const -> dakt::string;

    /// @returns Whether opcode, flags, result type and all operands of two instructions are equal
    [[nodiscard]] auto isEquivalent(const Op& other) const noexcept -> bool;

    // Entry points
    [[nodiscard]] static auto makeEntryPoint(SsaDef function, ShaderStage stage) -> Op {
      return create(OpCode::kEntryPoint, Type(), function, stage);
    }

    [[nodiscard]] static auto makeEntryPoint(SsaDef      controlPointFunction,
                                             SsaDef      patchConstantFunction,
                                             ShaderStage stage) -> Op {
      return create(
        OpCode::kEntryPoint, Type(), controlPointFunction, patchConstantFunction, stage);
    }

    // Constants

    /// @brief Creates a scalar or vector constant with up to four components of the same type
    template <ScalarValue T, dakt::same_as<T>... Args>
      requires(sizeof...(Args) < 4U)
    [[nodiscard]] static auto makeConstant(T value, Args... values) -> Op {
      return create(
        OpCode::kConstant, Type(BasicType::of<T>(1U + sizeof...(Args))), value, values...);
    }

    [[nodiscard]] static auto makeUndef(const Type& type) -> Op {
      return create(OpCode::kUndef, type);
    }

    // Names
    [[nodiscard]] static auto makeDebugName(SsaDef def, dakt::string_view name) -> Op {
      Op op = create(OpCode::kDebugName, Type(), def);
      op.addLiteralString(name);
      return op;
    }

    [[nodiscard]] static auto
    makeDebugMemberName(SsaDef def, uint32t member, dakt::string_view name) -> Op {
      Op op = create(OpCode::kDebugMemberName, Type(), def, member);
      op.addLiteralString(name);
      return op;
    }

    [[nodiscard]] static auto makeSemantic(SsaDef def, uint32t index, dakt::string_view name)
      -> Op {
      Op op = create(OpCode::kSemantic, Type(), def, index);
      op.addLiteralString(name);
      return op;
    }

    // Declarations
    [[nodiscard]] static auto
    makeDclInput(const Type& type, SsaDef entryPoint, uint32t location, uint32t component) -> Op {
      return create(OpCode::kDclInput, type, entryPoint, location, component);
    }

    [[nodiscard]] static auto makeDclInput(const Type&        type,
                                           SsaDef             entryPoint,
                                           uint32t            location,
                                           uint32t            component,
                                           InterpolationModes interpolation) -> Op {
      return create(OpCode::kDclInput, type, entryPoint, location, component, interpolation);
    }

    [[nodiscard]] static auto
    makeDclInputBuiltIn(const Type& type, SsaDef entryPoint, BuiltIn builtin) -> Op {
      return create(OpCode::kDclInputBuiltIn, type, entryPoint, builtin);
    }

    [[nodiscard]] static auto makeDclInputBuiltIn(const Type&        type,
                                                  SsaDef             entryPoint,
                                                  BuiltIn            builtin,
                                                  InterpolationModes interpolation) -> Op {
      return create(OpCode::kDclInputBuiltIn, type, entryPoint, builtin, interpolation);
    }

    [[nodiscard]] static auto
    makeDclOutput(const Type& type, SsaDef entryPoint, uint32t location, uint32t component) -> Op {
      return create(OpCode::kDclOutput, type, entryPoint, location, component);
    }

    [[nodiscard]] static auto makeDclOutput(const Type& type,
                                            SsaDef      entryPoint,
                                            uint32t     location,
                                            uint32t     component,
                                            uint32t     gsStream) -> Op {
      return create(OpCode::kDclOutput, type, entryPoint, location, component, gsStream);
    }

    [[nodiscard]] static auto
    makeDclOutputBuiltIn(const Type& type, SsaDef entryPoint, BuiltIn builtin) -> Op {
      return create(OpCode::kDclOutputBuiltIn, type, entryPoint, builtin);
    }

    [[nodiscard]] static auto
    makeDclOutputBuiltIn(const Type& type, SsaDef entryPoint, BuiltIn builtin, uint32t gsStream)
      -> Op {
      return create(OpCode::kDclOutputBuiltIn, type, entryPoint, builtin, gsStream);
    }

    template <OperandArg T>
    [[nodiscard]] static auto
    makeDclSpecConstant(const Type& type, SsaDef entryPoint, uint32t specId, T defaultValue) -> Op {
      return create(OpCode::kDclSpecConstant, type, entryPoint, specId, defaultValue);
    }

    [[nodiscard]] static auto
    makeDclPushData(const Type& type, SsaDef entryPoint, uint32t offset, ShaderStageMask stageMask)
      -> Op {
      return create(OpCode::kDclPushData, type, entryPoint, offset, stageMask);
    }

    [[nodiscard]] static auto
    makeDclSampler(SsaDef entryPoint, uint32t regSpace, uint32t regIdx, uint32t count) -> Op {
      return create(OpCode::kDclSampler, Type(), entryPoint, regSpace, regIdx, count);
    }

    [[nodiscard]] static auto
    makeDclCbv(const Type& type, SsaDef entryPoint, uint32t regSpace, uint32t regIdx, uint32t count)
      -> Op {
      return create(OpCode::kDclCbv, type, entryPoint, regSpace, regIdx, count);
    }

    [[nodiscard]] static auto makeDclSrv(const Type&  type,
                                         SsaDef       entryPoint,
                                         uint32t      regSpace,
                                         uint32t      regIdx,
                                         uint32t      count,
                                         ResourceKind kind) -> Op {
      return create(OpCode::kDclSrv, type, entryPoint, regSpace, regIdx, count, kind);
    }

    [[nodiscard]] static auto makeDclUav(const Type&  type,
                                         SsaDef       entryPoint,
                                         uint32t      regSpace,
                                         uint32t      regIdx,
                                         uint32t      count,
                                         ResourceKind kind,
                                         UavFlags     flags) -> Op {
      return create(OpCode::kDclUav, type, entryPoint, regSpace, regIdx, count, kind, flags);
    }

    [[nodiscard]] static auto makeDclUavCounter(SsaDef entryPoint, SsaDef uav) -> Op {
      return create(OpCode::kDclUavCounter, Type(ScalarType::kU32), entryPoint, uav);
    }

    [[nodiscard]] static auto makeDclLds(const Type& type, SsaDef entryPoint) -> Op {
      return create(OpCode::kDclLds, type, entryPoint);
    }

    [[nodiscard]] static auto makeDclScratch(const Type& type, SsaDef entryPoint) -> Op {
      return create(OpCode::kDclScratch, type, entryPoint);
    }

    [[nodiscard]] static auto makeDclTmp(const Type& type, SsaDef entryPoint) -> Op {
      return create(OpCode::kDclTmp, type, entryPoint);
    }

    [[nodiscard]] static auto makeDclParam(const Type& type) -> Op {
      return create(OpCode::kDclParam, type);
    }

    [[nodiscard]] static auto
    makeDclXfb(SsaDef output, uint32t buffer, uint32t stride, uint32t offset) -> Op {
      return create(OpCode::kDclXfb, Type(), output, buffer, stride, offset);
    }

    [[nodiscard]] static auto makeDclInputTarget(const Type&  type,
                                                 SsaDef       entryPoint,
                                                 uint32t      regSpace,
                                                 uint32t      regIdx,
                                                 uint32t      count,
                                                 ResourceKind kind,
                                                 int32t       rtIndex) -> Op {
      return create(
        OpCode::kDclInputTarget, type, entryPoint, regSpace, regIdx, count, kind, rtIndex);
    }

    // Shader modes
    [[nodiscard]] static auto makeSetCsWorkgroupSize(SsaDef def, uint32t x, uint32t y, uint32t z)
      -> Op {
      return create(OpCode::kSetCsWorkgroupSize, Type(), def, x, y, z);
    }

    [[nodiscard]] static auto makeSetGsInstances(SsaDef def, uint32t n) -> Op {
      return create(OpCode::kSetGsInstances, Type(), def, n);
    }

    [[nodiscard]] static auto makeSetGsInputPrimitive(SsaDef def, PrimitiveType type) -> Op {
      return create(OpCode::kSetGsInputPrimitive, Type(), def, type);
    }

    [[nodiscard]] static auto makeSetGsOutputVertices(SsaDef def, uint32t n) -> Op {
      return create(OpCode::kSetGsOutputVertices, Type(), def, n);
    }

    [[nodiscard]] static auto
    makeSetGsOutputPrimitive(SsaDef def, PrimitiveType type, uint32t streamMask) -> Op {
      return create(OpCode::kSetGsOutputPrimitive, Type(), def, type, streamMask);
    }

    [[nodiscard]] static auto makeSetPsEarlyFragmentTest(SsaDef def) -> Op {
      return create(OpCode::kSetPsEarlyFragmentTest, Type(), def);
    }

    [[nodiscard]] static auto makeSetPsDepthGreaterEqual(SsaDef def) -> Op {
      return create(OpCode::kSetPsDepthGreaterEqual, Type(), def);
    }

    [[nodiscard]] static auto makeSetPsDepthLessEqual(SsaDef def) -> Op {
      return create(OpCode::kSetPsDepthLessEqual, Type(), def);
    }

    [[nodiscard]] static auto makeSetTessPrimitive(SsaDef           def,
                                                   PrimitiveType    type,
                                                   TessWindingOrder winding,
                                                   TessPartitioning partitioning) -> Op {
      return create(OpCode::kSetTessPrimitive, Type(), def, type, winding, partitioning);
    }

    [[nodiscard]] static auto makeSetTessDomain(SsaDef def, PrimitiveType domain) -> Op {
      return create(OpCode::kSetTessDomain, Type(), def, domain);
    }

    [[nodiscard]] static auto
    makeSetTessControlPoints(SsaDef def, uint32t inCount, uint32t outCount) -> Op {
      return create(OpCode::kSetTessControlPoints, Type(), def, inCount, outCount);
    }

    [[nodiscard]] static auto makeSetFpMode(SsaDef     entryPoint,
                                            ScalarType type,
                                            OpFlags    flags,
                                            RoundMode  roundMode,
                                            DenormMode denormMode) -> Op {
      Op op = create(OpCode::kSetFpMode, Type(type), entryPoint, roundMode, denormMode);
      op.setFlags(flags);
      return op;
    }

    // Functions
    [[nodiscard]] static auto makeFunction(const Type& type) -> Op {
      return create(OpCode::kFunction, type);
    }

    [[nodiscard]] static auto makeFunctionEnd() -> Op {
      return create(OpCode::kFunctionEnd, Type());
    }

    [[nodiscard]] static auto makeFunctionCall(const Type& type, SsaDef function) -> Op {
      return create(OpCode::kFunctionCall, type, function);
    }

    auto addParam(SsaDef param) -> Op& { return addOperand(param); }

    // Control flow
    [[nodiscard]] static auto makeLabel() -> Op {
      return create(OpCode::kLabel, Type(), Construct::kNone);
    }

    [[nodiscard]] static auto makeLabelSelection(SsaDef mergeBlock) -> Op {
      return create(OpCode::kLabel, Type(), mergeBlock, Construct::kStructuredSelection);
    }

    [[nodiscard]] static auto makeLabelLoop(SsaDef mergeBlock, SsaDef continueBlock) -> Op {
      return create(OpCode::kLabel, Type(), mergeBlock, continueBlock, Construct::kStructuredLoop);
    }

    [[nodiscard]] static auto makeBranch(SsaDef block) -> Op {
      return create(OpCode::kBranch, Type(), block);
    }

    [[nodiscard]] static auto
    makeBranchConditional(SsaDef cond, SsaDef trueBlock, SsaDef falseBlock) -> Op {
      return create(OpCode::kBranchConditional, Type(), cond, trueBlock, falseBlock);
    }

    [[nodiscard]] static auto makeSwitch(SsaDef value, SsaDef defaultBlock) -> Op {
      return create(OpCode::kSwitch, Type(), value, defaultBlock);
    }

    auto addCase(SsaDef value, SsaDef block) -> Op& { return addOperands(value, block); }

    [[nodiscard]] static auto makeUnreachable() -> Op {
      return create(OpCode::kUnreachable, Type());
    }

    [[nodiscard]] static auto makePhi(const Type& type) -> Op { return create(OpCode::kPhi, type); }

    auto addPhi(SsaDef block, SsaDef value) -> Op& { return addOperands(block, value); }

    [[nodiscard]] static auto makeReturn() -> Op { return create(OpCode::kReturn, Type()); }

    [[nodiscard]] static auto makeReturn(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kReturn, type, value);
    }

    [[nodiscard]] static auto makeScopedIf(SsaDef endRef, SsaDef cond) -> Op {
      return create(OpCode::kScopedIf, Type(), endRef, cond);
    }

    [[nodiscard]] static auto makeScopedElse(SsaDef construct) -> Op {
      return create(OpCode::kScopedElse, Type(), construct);
    }

    [[nodiscard]] static auto makeScopedEndIf(SsaDef construct) -> Op {
      return create(OpCode::kScopedEndIf, Type(), construct);
    }

    [[nodiscard]] static auto makeScopedLoop(SsaDef endRef) -> Op {
      return create(OpCode::kScopedLoop, Type(), endRef);
    }

    [[nodiscard]] static auto makeScopedLoopBreak(SsaDef construct) -> Op {
      return create(OpCode::kScopedLoopBreak, Type(), construct);
    }

    [[nodiscard]] static auto makeScopedLoopContinue(SsaDef construct) -> Op {
      return create(OpCode::kScopedLoopContinue, Type(), construct);
    }

    [[nodiscard]] static auto makeScopedEndLoop(SsaDef construct) -> Op {
      return create(OpCode::kScopedEndLoop, Type(), construct);
    }

    [[nodiscard]] static auto makeScopedSwitch(SsaDef endRef, SsaDef value) -> Op {
      return create(OpCode::kScopedSwitch, Type(), endRef, value);
    }

    template <dakt::integral T>
    [[nodiscard]] static auto makeScopedSwitchCase(SsaDef construct, T literal) -> Op {
      return create(OpCode::kScopedSwitchCase, Type(), construct, literal);
    }

    [[nodiscard]] static auto makeScopedSwitchDefault(SsaDef construct) -> Op {
      return create(OpCode::kScopedSwitchDefault, Type(), construct);
    }

    [[nodiscard]] static auto makeScopedSwitchBreak(SsaDef construct) -> Op {
      return create(OpCode::kScopedSwitchBreak, Type(), construct);
    }

    [[nodiscard]] static auto makeScopedEndSwitch(SsaDef construct) -> Op {
      return create(OpCode::kScopedEndSwitch, Type(), construct);
    }

    [[nodiscard]] static auto makeBarrier(Scope execScope, Scope memScope, MemoryTypeFlags memTypes)
      -> Op {
      return create(OpCode::kBarrier, Type(), execScope, memScope, memTypes);
    }

    // Conversions and composites
    [[nodiscard]] static auto makeConvertFtoF(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kConvertFtoF, type, value);
    }

    [[nodiscard]] static auto makeConvertFtoI(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kConvertFtoI, type, value);
    }

    [[nodiscard]] static auto makeConvertItoF(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kConvertItoF, type, value);
    }

    [[nodiscard]] static auto makeConvertItoI(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kConvertItoI, type, value);
    }

    [[nodiscard]] static auto makeConvertF32toPackedF16(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kConvertF32toPackedF16, type, value);
    }

    [[nodiscard]] static auto makeConvertPackedF16toF32(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kConvertPackedF16toF32, type, value);
    }

    [[nodiscard]] static auto makeCast(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kCast, type, value);
    }

    [[nodiscard]] static auto makeConsumeAs(const Type& type, SsaDef value) -> Op {
      return create(OpCode::kConsumeAs, type, value);
    }

    [[nodiscard]] static auto
    makeCompositeExtract(const Type& type, SsaDef composite, SsaDef address) -> Op {
      return create(OpCode::kCompositeExtract, type, composite, address);
    }

    template <dakt::same_as<SsaDef>... Args>
    [[nodiscard]] static auto makeCompositeConstruct(const Type& type, Args... members) -> Op {
      return create(OpCode::kCompositeConstruct, type, members...);
    }

    [[nodiscard]] static auto makeCheckSparseAccess(SsaDef feedback) -> Op {
      return create(OpCode::kCheckSparseAccess, Type(ScalarType::kBool), feedback);
    }

    // Loads, stores and atomics
    [[nodiscard]] static auto makeParamLoad(const Type& type, SsaDef function, SsaDef decl) -> Op {
      return create(OpCode::kParamLoad, type, function, decl);
    }

    [[nodiscard]] static auto makeTmpLoad(const Type& type, SsaDef decl) -> Op {
      return create(OpCode::kTmpLoad, type, decl);
    }

    [[nodiscard]] static auto makeTmpStore(SsaDef decl, SsaDef value) -> Op {
      return create(OpCode::kTmpStore, Type(), decl, value);
    }

    [[nodiscard]] static auto makeScratchLoad(const Type& type, SsaDef decl, SsaDef address) -> Op {
      return create(OpCode::kScratchLoad, type, decl, address);
    }

    [[nodiscard]] static auto makeScratchStore(SsaDef decl, SsaDef address, SsaDef value) -> Op {
      return create(OpCode::kScratchStore, Type(), decl, address, value);
    }

    [[nodiscard]] static auto makeLdsLoad(const Type& type, SsaDef decl, SsaDef address) -> Op {
      return create(OpCode::kLdsLoad, type, decl, address);
    }

    [[nodiscard]] static auto makeLdsStore(SsaDef decl, SsaDef address, SsaDef value) -> Op {
      return create(OpCode::kLdsStore, Type(), decl, address, value);
    }

    [[nodiscard]] static auto makePushDataLoad(const Type& type, SsaDef decl, SsaDef address)
      -> Op {
      return create(OpCode::kPushDataLoad, type, decl, address);
    }

    [[nodiscard]] static auto
    makeInputTargetLoad(const Type& type, SsaDef descriptor, SsaDef sample) -> Op {
      return create(OpCode::kInputTargetLoad, type, descriptor, sample);
    }

    [[nodiscard]] static auto makeInputLoad(const Type& type, SsaDef decl, SsaDef address) -> Op {
      return create(OpCode::kInputLoad, type, decl, address);
    }

    [[nodiscard]] static auto makeOutputLoad(const Type& type, SsaDef decl, SsaDef address) -> Op {
      return create(OpCode::kOutputLoad, type, decl, address);
    }

    [[nodiscard]] static auto makeOutputStore(SsaDef decl, SsaDef address, SsaDef value) -> Op {
      return create(OpCode::kOutputStore, Type(), decl, address, value);
    }

    [[nodiscard]] static auto makeDescriptorLoad(const Type& type, SsaDef decl, SsaDef index)
      -> Op {
      return create(OpCode::kDescriptorLoad, type, decl, index);
    }

    [[nodiscard]] static auto
    makeBufferLoad(const Type& type, SsaDef descriptor, SsaDef address, uint32t alignment) -> Op {
      return create(OpCode::kBufferLoad, type, descriptor, address, alignment);
    }

    [[nodiscard]] static auto
    makeBufferStore(SsaDef descriptor, SsaDef address, SsaDef value, uint32t alignment) -> Op {
      return create(OpCode::kBufferStore, Type(), descriptor, address, value, alignment);
    }

    [[nodiscard]] static auto makeBufferQuerySize(SsaDef descriptor) -> Op {
      return create(OpCode::kBufferQuerySize, Type(ScalarType::kU32), descriptor);
    }

    [[nodiscard]] static auto
    makeMemoryLoad(const Type& type, SsaDef pointer, SsaDef address, uint32t alignment) -> Op {
      return create(OpCode::kMemoryLoad, type, pointer, address, alignment);
    }

    [[nodiscard]] static auto
    makeMemoryStore(SsaDef pointer, SsaDef address, SsaDef value, uint32t alignment) -> Op {
      return create(OpCode::kMemoryStore, Type(), pointer, address, value, alignment);
    }

    [[nodiscard]] static auto makeConstantLoad(const Type& type, SsaDef constant, SsaDef address)
      -> Op {
      return create(OpCode::kConstantLoad, type, constant, address);
    }

    [[nodiscard]] static auto
    makeLdsAtomic(AtomicOp op, const Type& type, SsaDef decl, SsaDef address, SsaDef operands)
      -> Op {
      return create(OpCode::kLdsAtomic, type, decl, address, operands, op);
    }

    [[nodiscard]] static auto makeBufferAtomic(
      AtomicOp op, const Type& type, SsaDef descriptor, SsaDef address, SsaDef operands) -> Op {
      return create(OpCode::kBufferAtomic, type, descriptor, address, operands, op);
    }

    [[nodiscard]] static auto makeImageAtomic(
      AtomicOp op, const Type& type, SsaDef descriptor, SsaDef layer, SsaDef coord, SsaDef operands)
      -> Op {
      return create(OpCode::kImageAtomic, type, descriptor, layer, coord, operands, op);
    }

    [[nodiscard]] static auto makeCounterAtomic(AtomicOp op, const Type& type, SsaDef descriptor)
      -> Op {
      return create(OpCode::kCounterAtomic, type, descriptor, op);
    }

    [[nodiscard]] static auto
    makeMemoryAtomic(AtomicOp op, const Type& type, SsaDef pointer, SsaDef address, SsaDef operands)
      -> Op {
      return create(OpCode::kMemoryAtomic, type, pointer, address, operands, op);
    }

    // Images
    [[nodiscard]] static auto makeImageLoad(const Type& type,
                                            SsaDef      descriptor,
                                            SsaDef      mip,
                                            SsaDef      layer,
                                            SsaDef      coord,
                                            SsaDef      sample,
                                            SsaDef      offset) -> Op {
      return create(OpCode::kImageLoad, type, descriptor, mip, layer, coord, sample, offset);
    }

    [[nodiscard]] static auto
    makeImageStore(SsaDef descriptor, SsaDef layer, SsaDef coord, SsaDef value) -> Op {
      return create(OpCode::kImageStore, Type(), descriptor, layer, coord, value);
    }

    [[nodiscard]] static auto makeImageQuerySize(const Type& type, SsaDef descriptor, SsaDef mip)
      -> Op {
      return create(OpCode::kImageQuerySize, type, descriptor, mip);
    }

    [[nodiscard]] static auto makeImageQueryMips(const Type& type, SsaDef descriptor) -> Op {
      return create(OpCode::kImageQueryMips, type, descriptor);
    }

    [[nodiscard]] static auto makeImageQuerySamples(const Type& type, SsaDef descriptor) -> Op {
      return create(OpCode::kImageQuerySamples, type, descriptor);
    }

    [[nodiscard]] static auto makeImageSample(const Type& type,
                                              SsaDef      descriptor,
                                              SsaDef      sampler,
                                              SsaDef      layer,
                                              SsaDef      coord,
                                              SsaDef      offset,
                                              SsaDef      lodIndex,
                                              SsaDef      lodBias,
                                              SsaDef      lodClamp,
                                              SsaDef      derivX,
                                              SsaDef      derivY,
                                              SsaDef      depthValue) -> Op {
      return create(OpCode::kImageSample,
                    type,
                    descriptor,
                    sampler,
                    layer,
                    coord,
                    offset,
                    lodIndex,
                    lodBias,
                    lodClamp,
                    derivX,
                    derivY,
                    depthValue);
    }

    [[nodiscard]] static auto makeImageGather(const Type& type,
                                              SsaDef      descriptor,
                                              SsaDef      sampler,
                                              SsaDef      layer,
                                              SsaDef      coord,
                                              SsaDef      offset,
                                              SsaDef      depthValue,
                                              uint32t     component) -> Op {
      return create(OpCode::kImageGather,
                    type,
                    descriptor,
                    sampler,
                    layer,
                    coord,
                    offset,
                    depthValue,
                    component);
    }

    [[nodiscard]] static auto
    makeImageComputeLod(const Type& type, SsaDef descriptor, SsaDef sampler, SsaDef coord) -> Op {
      return create(OpCode::kImageComputeLod, type, descriptor, sampler, coord);
    }

    // Other instructions with side effects or special inputs
    [[nodiscard]] static auto makePointer(const Type& type, SsaDef address, UavFlags flags) -> Op {
      return create(OpCode::kPointer, type, address, flags);
    }

    [[nodiscard]] static auto makeEmitVertex(uint32t stream) -> Op {
      return create(OpCode::kEmitVertex, Type(), stream);
    }

    [[nodiscard]] static auto makeEmitPrimitive(uint32t stream) -> Op {
      return create(OpCode::kEmitPrimitive, Type(), stream);
    }

    [[nodiscard]] static auto makeDemote() -> Op { return create(OpCode::kDemote, Type()); }

    [[nodiscard]] static auto
    makeInterpolateAtCentroid(const Type& type, SsaDef input, SsaDef address) -> Op {
      return create(OpCode::kInterpolateAtCentroid, type, input, address);
    }

    [[nodiscard]] static auto
    makeInterpolateAtSample(const Type& type, SsaDef input, SsaDef address, SsaDef sample) -> Op {
      return create(OpCode::kInterpolateAtSample, type, input, address, sample);
    }

    [[nodiscard]] static auto
    makeInterpolateAtOffset(const Type& type, SsaDef input, SsaDef address, SsaDef offset) -> Op {
      return create(OpCode::kInterpolateAtOffset, type, input, address, offset);
    }

    [[nodiscard]] static auto makeDerivX(const Type& type, SsaDef value, DerivativeMode mode)
      -> Op {
      return create(OpCode::kDerivX, type, value, mode);
    }

    [[nodiscard]] static auto makeDerivY(const Type& type, SsaDef value, DerivativeMode mode)
      -> Op {
      return create(OpCode::kDerivY, type, value, mode);
    }

    [[nodiscard]] static auto makeRovScopedLockBegin(MemoryTypeFlags memoryTypes, RovScope scope)
      -> Op {
      return create(OpCode::kRovScopedLockBegin, Type(), memoryTypes, scope);
    }

    [[nodiscard]] static auto makeRovScopedLockEnd(MemoryTypeFlags memoryTypes) -> Op {
      return create(OpCode::kRovScopedLockEnd, Type(), memoryTypes);
    }

    // Arithmetic
    [[nodiscard]] static auto makeFEq(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFEq, type, a, b);
    }

    [[nodiscard]] static auto makeFNe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFNe, type, a, b);
    }

    [[nodiscard]] static auto makeFLt(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFLt, type, a, b);
    }

    [[nodiscard]] static auto makeFLe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFLe, type, a, b);
    }

    [[nodiscard]] static auto makeFGt(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFGt, type, a, b);
    }

    [[nodiscard]] static auto makeFGe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFGe, type, a, b);
    }

    [[nodiscard]] static auto makeFIsNan(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFIsNan, type, a);
    }

    [[nodiscard]] static auto makeIEq(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kIEq, type, a, b);
    }

    [[nodiscard]] static auto makeINe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kINe, type, a, b);
    }

    [[nodiscard]] static auto makeSLt(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kSLt, type, a, b);
    }

    [[nodiscard]] static auto makeSLe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kSLe, type, a, b);
    }

    [[nodiscard]] static auto makeSGt(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kSGt, type, a, b);
    }

    [[nodiscard]] static auto makeSGe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kSGe, type, a, b);
    }

    [[nodiscard]] static auto makeULt(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kULt, type, a, b);
    }

    [[nodiscard]] static auto makeULe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kULe, type, a, b);
    }

    [[nodiscard]] static auto makeUGt(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kUGt, type, a, b);
    }

    [[nodiscard]] static auto makeUGe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kUGe, type, a, b);
    }

    [[nodiscard]] static auto makeBAnd(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kBAnd, type, a, b);
    }

    [[nodiscard]] static auto makeBOr(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kBOr, type, a, b);
    }

    [[nodiscard]] static auto makeBEq(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kBEq, type, a, b);
    }

    [[nodiscard]] static auto makeBNe(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kBNe, type, a, b);
    }

    [[nodiscard]] static auto makeBNot(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kBNot, type, a);
    }

    [[nodiscard]] static auto makeSelect(const Type& type, SsaDef cond, SsaDef t, SsaDef f) -> Op {
      return create(OpCode::kSelect, type, cond, t, f);
    }

    [[nodiscard]] static auto makeFAbs(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFAbs, type, a);
    }

    [[nodiscard]] static auto makeFNeg(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFNeg, type, a);
    }

    [[nodiscard]] static auto makeFAdd(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFAdd, type, a, b);
    }

    [[nodiscard]] static auto makeFSub(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFSub, type, a, b);
    }

    [[nodiscard]] static auto makeFMul(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFMul, type, a, b);
    }

    [[nodiscard]] static auto makeFMulLegacy(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFMulLegacy, type, a, b);
    }

    [[nodiscard]] static auto makeFMad(const Type& type, SsaDef a, SsaDef b, SsaDef c) -> Op {
      return create(OpCode::kFMad, type, a, b, c);
    }

    [[nodiscard]] static auto makeFMadLegacy(const Type& type, SsaDef a, SsaDef b, SsaDef c) -> Op {
      return create(OpCode::kFMadLegacy, type, a, b, c);
    }

    [[nodiscard]] static auto makeFDiv(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFDiv, type, a, b);
    }

    [[nodiscard]] static auto makeFRcp(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFRcp, type, a);
    }

    [[nodiscard]] static auto makeFSqrt(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFSqrt, type, a);
    }

    [[nodiscard]] static auto makeFRsq(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFRsq, type, a);
    }

    [[nodiscard]] static auto makeFExp2(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFExp2, type, a);
    }

    [[nodiscard]] static auto makeFLog2(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFLog2, type, a);
    }

    [[nodiscard]] static auto makeFLog2Legacy(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFLog2Legacy, type, a);
    }

    [[nodiscard]] static auto makeFFract(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFFract, type, a);
    }

    [[nodiscard]] static auto makeFRound(const Type& type, SsaDef a, RoundMode mode) -> Op {
      return create(OpCode::kFRound, type, a, mode);
    }

    [[nodiscard]] static auto makeFMin(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFMin, type, a, b);
    }

    [[nodiscard]] static auto makeFMax(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFMax, type, a, b);
    }

    [[nodiscard]] static auto makeFDot(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFDot, type, a, b);
    }

    [[nodiscard]] static auto makeFDotLegacy(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kFDotLegacy, type, a, b);
    }

    [[nodiscard]] static auto makeFDotAdd(const Type& type, SsaDef a, SsaDef b, SsaDef c) -> Op {
      return create(OpCode::kFDotAdd, type, a, b, c);
    }

    [[nodiscard]] static auto makeFDotAddLegacy(const Type& type, SsaDef a, SsaDef b, SsaDef c)
      -> Op {
      return create(OpCode::kFDotAddLegacy, type, a, b, c);
    }

    [[nodiscard]] static auto makeFClamp(const Type& type, SsaDef a, SsaDef lo, SsaDef hi) -> Op {
      return create(OpCode::kFClamp, type, a, lo, hi);
    }

    [[nodiscard]] static auto makeFSin(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFSin, type, a);
    }

    [[nodiscard]] static auto makeFCos(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFCos, type, a);
    }

    [[nodiscard]] static auto makeFPow(const Type& type, SsaDef base, SsaDef exp) -> Op {
      return create(OpCode::kFPow, type, base, exp);
    }

    [[nodiscard]] static auto makeFPowLegacy(const Type& type, SsaDef base, SsaDef exp) -> Op {
      return create(OpCode::kFPowLegacy, type, base, exp);
    }

    [[nodiscard]] static auto makeFSgn(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kFSgn, type, a);
    }

    [[nodiscard]] static auto makeIAnd(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kIAnd, type, a, b);
    }

    [[nodiscard]] static auto makeIOr(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kIOr, type, a, b);
    }

    [[nodiscard]] static auto makeIXor(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kIXor, type, a, b);
    }

    [[nodiscard]] static auto makeINot(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kINot, type, a);
    }

    [[nodiscard]] static auto
    makeIBitInsert(const Type& type, SsaDef base, SsaDef insert, SsaDef offset, SsaDef count)
      -> Op {
      return create(OpCode::kIBitInsert, type, base, insert, offset, count);
    }

    [[nodiscard]] static auto
    makeUBitExtract(const Type& type, SsaDef base, SsaDef offset, SsaDef count) -> Op {
      return create(OpCode::kUBitExtract, type, base, offset, count);
    }

    [[nodiscard]] static auto
    makeSBitExtract(const Type& type, SsaDef base, SsaDef offset, SsaDef count) -> Op {
      return create(OpCode::kSBitExtract, type, base, offset, count);
    }

    [[nodiscard]] static auto makeIShl(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kIShl, type, a, b);
    }

    [[nodiscard]] static auto makeSShr(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kSShr, type, a, b);
    }

    [[nodiscard]] static auto makeUShr(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kUShr, type, a, b);
    }

    [[nodiscard]] static auto makeIBitCount(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kIBitCount, type, a);
    }

    [[nodiscard]] static auto makeIBitReverse(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kIBitReverse, type, a);
    }

    [[nodiscard]] static auto makeIFindLsb(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kIFindLsb, type, a);
    }

    [[nodiscard]] static auto makeSFindMsb(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kSFindMsb, type, a);
    }

    [[nodiscard]] static auto makeUFindMsb(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kUFindMsb, type, a);
    }

    [[nodiscard]] static auto makeIAdd(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kIAdd, type, a, b);
    }

    [[nodiscard]] static auto makeIAddCarry(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kIAddCarry, type, a, b);
    }

    [[nodiscard]] static auto makeISub(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kISub, type, a, b);
    }

    [[nodiscard]] static auto makeISubBorrow(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kISubBorrow, type, a, b);
    }

    [[nodiscard]] static auto makeIAbs(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kIAbs, type, a);
    }

    [[nodiscard]] static auto makeINeg(const Type& type, SsaDef a) -> Op {
      return create(OpCode::kINeg, type, a);
    }

    [[nodiscard]] static auto makeIMul(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kIMul, type, a, b);
    }

    [[nodiscard]] static auto makeSMulExtended(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kSMulExtended, type, a, b);
    }

    [[nodiscard]] static auto makeUMulExtended(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kUMulExtended, type, a, b);
    }

    [[nodiscard]] static auto makeUDiv(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kUDiv, type, a, b);
    }

    [[nodiscard]] static auto makeUMod(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kUMod, type, a, b);
    }

    [[nodiscard]] static auto makeSMin(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kSMin, type, a, b);
    }

    [[nodiscard]] static auto makeSMax(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kSMax, type, a, b);
    }

    [[nodiscard]] static auto makeSClamp(const Type& type, SsaDef a, SsaDef lo, SsaDef hi) -> Op {
      return create(OpCode::kSClamp, type, a, lo, hi);
    }

    [[nodiscard]] static auto makeUMin(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kUMin, type, a, b);
    }

    [[nodiscard]] static auto makeUMax(const Type& type, SsaDef a, SsaDef b) -> Op {
      return create(OpCode::kUMax, type, a, b);
    }

    [[nodiscard]] static auto makeUClamp(const Type& type, SsaDef a, SsaDef lo, SsaDef hi) -> Op {
      return create(OpCode::kUClamp, type, a, lo, hi);
    }

    [[nodiscard]] static auto makeUMSad(const Type& type, SsaDef ref, SsaDef src, SsaDef accum)
      -> Op {
      return create(OpCode::kUMSad, type, ref, src, accum);
    }

    template <OperandArg T, OperandArg... Args>
    [[nodiscard]] static auto makeDrain(const Type& type, T arg, Args... args) -> Op {
      return create(OpCode::kDrain, type, arg, args...);
    }

    template <OperandArg... Args>
    [[nodiscard]] static auto makeEvalIsSame(const Type& type, Args... args) -> Op {
      return create(OpCode::kEvalIsSame, type, args...);
    }

  private:
    /// Number of operands stored in the object itself, enough for an image sample instruction
    static constexpr uint32t                   kMaxEmbeddedOperands = 11U;

    SsaDef                                     m_def;
    OpCode                                     m_op_code = OpCode::kUnknown;
    OpFlags                                    m_flags;
    Type                                       m_result_type;
    SmallVector<Operand, kMaxEmbeddedOperands> m_operands;

    template <OperandArg... Args>
    [[nodiscard]] static auto create(OpCode opCode, const Type& type, Args... args) -> Op {
      Op op(opCode, type);
      op.addOperands(args...);
      return op;
    }
};

auto operator<<(dakt::ostream& os, ScalarType value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, BasicType type) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, const Type& type) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, Construct value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, ResourceKind value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, PrimitiveType value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, TessWindingOrder value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, TessPartitioning value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, BuiltIn value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, AtomicOp value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, UavFlag value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, InterpolationMode value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, ShaderStage value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, Scope value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, MemoryType value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, DerivativeMode value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, RovScope value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, RoundMode value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, DenormMode value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, SsaDef def) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, OpFlag value) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, OpCode value) -> dakt::ostream&;

/// @brief Prints the names of all flags in a set, separated by '|', or "None"
template <typename Enum>
auto operator<<(dakt::ostream& os, dakt::Flags<Enum> flags) -> dakt::ostream& {
  return util::printFlags(os, flags);
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

template <> struct std::hash<dakt::swvk::dxbc_spv::ir::SsaDef> {
    [[nodiscard]] auto operator()(dakt::swvk::dxbc_spv::ir::SsaDef def) const noexcept -> usize {
      return def.getId();
    }
};

template <> struct std::hash<dakt::swvk::dxbc_spv::ir::BasicType> {
    [[nodiscard]] auto operator()(dakt::swvk::dxbc_spv::ir::BasicType type) const noexcept
      -> usize {
      return std::to_underlying(type.getBaseType())
             | ((type.getVectorSize() - 1U) << dakt::swvk::dxbc_spv::ir::kScalarTypeBits);
    }
};

template <> struct std::hash<dakt::swvk::dxbc_spv::ir::Type> {
    [[nodiscard]] auto operator()(const dakt::swvk::dxbc_spv::ir::Type& type) const noexcept
      -> usize {
      using dakt::swvk::dxbc_spv::util::hashCombine;

      usize value = hashCombine(type.getArrayDimensions(), type.getStructMemberCount());

      for (uint32t i = 0U; i < type.getArrayDimensions(); i++) {
        value = hashCombine(value, type.getArraySize(i));
      }

      for (uint32t i = 0U; i < type.getStructMemberCount(); i++) {
        value =
          hashCombine(value, std::hash<dakt::swvk::dxbc_spv::ir::BasicType>()(type.getBaseType(i)));
      }

      return value;
    }
};

#endif // SWVK_DXBC_SPIRV_IR_IR_HXX
