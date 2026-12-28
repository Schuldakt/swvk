/// @file serialize.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compact binary form of a shader
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_SERIALIZE_HXX
#define SWVK_DXBC_SPIRV_IR_SERIALIZE_HXX

#include <core/config>

#include <span>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Shader serializer
///
/// Only the order of instructions is stored, not their SSA IDs. The builder must not change while
/// the serializer is in use.
class Serializer {
  public:
    explicit Serializer(const Builder& builder DAKTLIB_LIFETIMEBOUND);

    /// @returns Size of the serialized shader in bytes
    [[nodiscard]] auto computeSerializedSize() const -> usize;

    /// @brief Serializes the shader into a byte array
    /// @returns Whether the array was large enough
    [[nodiscard]] auto serialize(dakt::span<uint8t> data) const -> bool;

  private:
    const Builder* m_builder  = nullptr;
    uint32t        m_op_count = 0U;

    /// Index of each instruction in the serialized shader, by SSA ID
    dakt::vector<uint32t>                  m_def_map;

    template <typename Writer> auto        writeShader(Writer& writer) const -> bool;
    template <typename Writer> auto        writeOp(Writer& writer, const Op& op) const -> bool;
    template <typename Writer> static auto writeType(Writer& writer, const Type& type) -> bool;

    /// @returns Distance to the instruction that an operand refers to. Positive for instructions
    ///          that come first, and 0 for a null definition.
    [[nodiscard]] auto computeRelativeDef(uint32t opIndex, SsaDef argDef) const -> int64t;
};

/// @brief Shader deserializer
///
/// Can only be used to deserialize a shader once.
class Deserializer {
  public:
    /// @param data The serialized shader, which must outlive the object
    explicit Deserializer(dakt::span<const uint8t> data) noexcept
        : m_data(data) {}

    /// @brief Replaces the contents of a builder with the shader. The instructions get their index
    ///        plus one as SSA ID.
    /// @returns Whether the data is valid
    [[nodiscard]] auto deserialize(Builder& builder) -> bool;

  private:
    /// Data that has not been read yet
    dakt::span<const uint8t> m_data;

    auto                     readVle(uint64t& sym) -> bool;

    /// @brief Reads an instruction
    /// @param def Definition that the instruction will have, which operands are relative to
    auto readOp(Op& op, SsaDef def) -> bool;
    auto readType(Type& type) -> bool;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_SERIALIZE_HXX
