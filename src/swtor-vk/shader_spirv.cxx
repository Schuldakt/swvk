/// @file shader_spirv.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shader object that holds a SPIR-V module and patches it for each pipeline
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <spirv/code_buffer.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shader_spirv.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Shift of the dual-source blending index within the location of an I/O variable
constexpr uint32t kIndexShift    = 5U;
/// Number of components of a color, and of a component mapping
constexpr usize kColorComponents = 4U;

/// An iterator that points behind the code that a pass has just changed, or nothing if the pass
/// left the current instruction where it is
using NextInstruction            = dakt::optional<SpirvInstructionIterator>;

/// @returns A mask with one bit set, or 0 if there is no such bit
constexpr auto bitAt(uint32t index) noexcept -> uint32t {
  return index < bit::kBitsPerDword ? 1U << index : 0U;
}

/// @returns The instruction at a word index
auto instructionAt(SpirvCodeBuffer& code, uint32t offset) noexcept -> SpirvInstruction {
  return {
   {code.data(), code.dwords()},
   offset
  };
}

/// @returns An iterator that starts at a word index
auto iteratorAt(SpirvCodeBuffer& code, usize offset) noexcept -> SpirvInstructionIterator {
  return {
   {code.data(), code.dwords()},
   static_cast<uint32t>(offset)
  };
}

auto decorationAt(const SpirvInstruction& ins, uint32t arg) noexcept -> spv::Decoration {
  return static_cast<spv::Decoration>(ins.arg(arg));
}

auto storageClassAt(const SpirvInstruction& ins, uint32t arg) noexcept -> spv::StorageClass {
  return static_cast<spv::StorageClass>(ins.arg(arg));
}

/// @brief Inserts an instruction at the insertion pointer
/// @param code The code
/// @param op Op code
/// @param args First arguments
/// @param moreArgs Arguments after those
void putInstruction(SpirvCodeBuffer&                code,
                    spv::Op                         op,
                    dakt::initializer_list<uint32t> args,
                    dakt::span<const uint32t>       moreArgs = {}) {
  code.putIns(op, static_cast<uint16t>(1U + args.size() + moreArgs.size()));

  for (const uint32t Word : args) {
    code.putWord(Word);
  }

  for (const uint32t Word : moreArgs) {
    code.putWord(Word);
  }
}

/// @brief Removes an instruction. Every instruction object and iterator becomes invalid.
/// @returns An iterator to the instruction after it
auto eraseInstruction(SpirvCodeBuffer& code, const SpirvInstruction& ins)
  -> SpirvInstructionIterator {
  code.beginInsertion(ins.offset());
  code.erase(ins.length());
  return iteratorAt(code, code.endInsertion());
}

/// @brief Calls @p fn for every instruction. It may change the code around the instruction.
/// @param code The code
/// @param fn Takes an instruction and returns a @ref NextInstruction
template <typename Fn> void rewriteInstructions(SpirvCodeBuffer& code, const Fn& fn) {
  SpirvInstructionIterator iter = code.begin();

  while (iter != SpirvCodeBuffer::end()) {
    if (const NextInstruction Next = fn(*iter); Next.has_value()) {
      iter = *Next;
    } else {
      ++iter;
    }
  }
}

/// @brief Finds the declarations of types, constants, global variables and strings
/// @returns Word index of the declaration for each ID
auto gatherIdOffsets(SpirvCodeBuffer& code) -> dakt::unordered_map<uint32t, uint32t> {
  dakt::unordered_map<uint32t, uint32t> result;

  for (const SpirvInstruction Ins : code) {
    switch (Ins.opCode()) {
      case spv::OpString:
      case spv::OpTypeVoid:
      case spv::OpTypeInt:
      case spv::OpTypeFloat:
      case spv::OpTypeBool:
      case spv::OpTypeVector:
      case spv::OpTypeMatrix:
      case spv::OpTypeImage:
      case spv::OpTypeSampler:
      case spv::OpTypeSampledImage:
      case spv::OpTypeArray:
      case spv::OpTypeRuntimeArray:
      case spv::OpTypeStruct:
      case spv::OpTypeOpaque:
      case spv::OpTypePointer:
      case spv::OpTypeFunction    : result.emplace(Ins.arg(1U), Ins.offset()); break;

      case spv::OpConstant        :
      case spv::OpVariable        : result.emplace(Ins.arg(2U), Ins.offset()); break;

      case spv::OpFunction        : return result;

      default                     : break;
    }
  }

  return result;
}

auto getShaderStage(SpirvCodeBuffer& code) -> VkShaderStageFlagBits {
  for (const SpirvInstruction Ins : code) {
    if (Ins.opCode() != spv::OpEntryPoint) {
      continue;
    }

    const auto Model = static_cast<spv::ExecutionModel>(Ins.arg(1U));

    switch (Model) {
      case spv::ExecutionModelVertex             : return VK_SHADER_STAGE_VERTEX_BIT;
      case spv::ExecutionModelTessellationControl: return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
      case spv::ExecutionModelTessellationEvaluation:
        return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
      case spv::ExecutionModelGeometry : return VK_SHADER_STAGE_GEOMETRY_BIT;
      case spv::ExecutionModelFragment : return VK_SHADER_STAGE_FRAGMENT_BIT;
      case spv::ExecutionModelGLCompute: return VK_SHADER_STAGE_COMPUTE_BIT;

      default:
        throw SwvkError(str::format("Invalid execution model: ", static_cast<uint32t>(Model)));
    }
  }

  throw SwvkError("No OpEntryPoint found in SPIR-V shader");
}

/// @brief Size of an input or output variable
struct IoSize {
    uint32t components = 0U;
    uint32t locations  = 0U;
};

/// @returns Whether an array with this built-in counts as a single location
auto isBuiltInArray(spv::BuiltIn builtIn) noexcept -> bool {
  switch (builtIn) {
    case spv::BuiltInClipDistance:
    case spv::BuiltInCullDistance:
    case spv::BuiltInTessLevelInner:
    case spv::BuiltInTessLevelOuter:
    case spv::BuiltInSampleMask    : return true;
    default                        : return false;
  }
}

auto getIoSize(SpirvCodeBuffer&                             code,
               const dakt::unordered_map<uint32t, uint32t>& idOffsets,
               const SpirvInstruction&                      type,
               spv::BuiltIn                                 builtIn) -> IoSize {
  switch (type.opCode()) {
    case spv::OpTypeVoid:
    case spv::OpTypeBool:
    case spv::OpTypeInt:
    case spv::OpTypeFloat : return {.components = 1U, .locations = 1U};

    case spv::OpTypeVector: return {.components = type.arg(3U), .locations = 1U};

    case spv::OpTypeArray:
      {
        const uint32t Length = instructionAt(code, idOffsets.at(type.arg(3U))).arg(3U);

        // Treat built-in arrays as a single 'location' of sorts
        if (isBuiltInArray(builtIn)) {
          return {.components = Length, .locations = 1U};
        }

        const SpirvInstruction Element = instructionAt(code, idOffsets.at(type.arg(2U)));
        return {
         .components = getIoSize(code, idOffsets, Element, builtIn).components,
         .locations  = Length,
        };
      }

    default:
      throw SwvkError(str::format("Unexpected I/O type: ", static_cast<uint32t>(type.opCode())));
  }
}

/// @brief Removes a variable from the interface of an entry point
/// @returns Whether the variable was found. If so, every instruction object and iterator is
///          invalid.
auto removeVariableFromEntryPoint(SpirvCodeBuffer&        code,
                                  const SpirvInstruction& entryPoint,
                                  uint32t                 varId) -> bool {
  const char*             szName = entryPoint.chr(3U);
  const dakt::string_view Name   = szName != nullptr ? dakt::string_view(szName) : "";

  for (uint32t i = 3U + SpirvCodeBuffer::strLen(Name); i < entryPoint.length(); i++) {
    if (entryPoint.arg(i) == varId) {
      entryPoint.setArg(0U,
                        spv::OpEntryPoint | ((entryPoint.length() - 1U) << spv::WordCountShift));

      code.beginInsertion(usize{entryPoint.offset()} + i);
      code.erase(1U);
      code.endInsertion();
      return true;
    }
  }

  return false;
}

/// @brief Replaces the spec data buffer with specialization constants
///
/// Each member of the buffer becomes a constant whose ID is the index of the member.
class SpecDataLowering {

  public:
    explicit SpecDataLowering(uint32t bufferId)
        : m_buffer_id(bufferId) {}

    void run(SpirvCodeBuffer& code) {
      const auto             IdOffsets = gatherIdOffsets(code);

      const SpirvInstruction Variable  = instructionAt(code, IdOffsets.at(m_buffer_id));
      const SpirvInstruction Pointer   = instructionAt(code, IdOffsets.at(Variable.arg(1U)));
      const SpirvInstruction Struct    = instructionAt(code, IdOffsets.at(Pointer.arg(3U)));

      // Assume that the types are not otherwise used
      m_pointer_type_id                = Pointer.arg(1U);
      m_struct_type_id                 = Struct.arg(1U);

      if (Struct.opCode() != spv::OpTypeStruct) {
        Logger::error(str::format("SWVK: Unexpected type for spec data buffer type: ",
                                  static_cast<uint32t>(Struct.opCode())));
        return;
      }

      // Allocate IDs for spec constants
      for (uint32t i = 2U; i < Struct.length(); i++) {
        m_members.push_back({.typeId = Struct.arg(i), .constantId = code.allocId()});
      }

      rewriteInstructions(
        code, [&](const SpirvInstruction& ins) -> NextInstruction { return lower(code, ins); });
    }

  private:
    /// Specialization constant for a member of the buffer
    struct Member {
        uint32t typeId     = 0U;
        uint32t constantId = 0U;
    };

    uint32t              m_buffer_id       = 0U;
    uint32t              m_pointer_type_id = 0U;
    uint32t              m_struct_type_id  = 0U;

    dakt::vector<Member> m_members;
    bool                 m_declared_spec_ids = false;

    /// Values of all constants
    dakt::unordered_map<uint32t, uint32t> m_constants;
    /// Member index for each access chain into the buffer
    dakt::unordered_map<uint32t, uint32t> m_access_chains;

    [[nodiscard]] auto                    lower(SpirvCodeBuffer& code, const SpirvInstruction& ins)
      -> NextInstruction {
      switch (ins.opCode()) {
        case spv::OpEntryPoint:
          if (removeVariableFromEntryPoint(code, ins, m_buffer_id)) {
            return iteratorAt(code, ins.offset());
          }

          return {};

        case spv::OpConstant: m_constants.emplace(ins.arg(2U), ins.arg(3U)); return {};

        case spv::OpDecorate:
          // If we haven't already, emit spec ID decorations for the new specialization constants.
          // We are guaranteed to encounter this at least once for the set/binding decorations.
          if (!dakt::exchange(m_declared_spec_ids, true)) {
            return declareSpecIds(code, ins);
          }

          return removeDeclaration(code, ins);

        case spv::OpName:
        case spv::OpMemberDecorate     : return removeDeclaration(code, ins);
        case spv::OpMemberName         : return renameMember(code, ins);
        case spv::OpAccessChain        :
        case spv::OpInBoundsAccessChain: return removeAccessChain(code, ins);
        case spv::OpVariable           : return replaceVariable(code, ins);
        case spv::OpLoad               : return replaceLoad(code, ins);
        default                        : return {};
      }
    }

    [[nodiscard]] auto declareSpecIds(SpirvCodeBuffer& code, const SpirvInstruction& ins) const
      -> NextInstruction {
      uint32t specId = 0U;
      code.beginInsertion(ins.offset());

      for (const Member& member : m_members) {
        putInstruction(code, spv::OpDecorate, {member.constantId, spv::DecorationSpecId, specId});
        specId += 1U;
      }

      return iteratorAt(code, code.endInsertion());
    }

    /// Removes all names and decorations of the buffer and its types
    [[nodiscard]] auto removeDeclaration(SpirvCodeBuffer& code, const SpirvInstruction& ins) const
      -> NextInstruction {
      const uint32t Id = ins.arg(1U);

      if (Id != m_buffer_id && Id != m_struct_type_id && Id != m_pointer_type_id) {
        return {};
      }

      return eraseInstruction(code, ins);
    }

    /// Repurposes member names to become debug names for the corresponding spec constant
    [[nodiscard]] auto renameMember(SpirvCodeBuffer& code, const SpirvInstruction& ins) const
      -> NextInstruction {
      if (ins.arg(1U) != m_struct_type_id) {
        return {};
      }

      // Need to create a full copy of everything relevant here since the code moves
      const uint32t         ConstantId = m_members.at(ins.arg(2U)).constantId;
      dakt::vector<uint32t> words;

      for (uint32t i = 3U; i < ins.length(); i++) {
        words.push_back(ins.arg(i));
      }

      code.beginInsertion(ins.offset());
      code.erase(ins.length());
      putInstruction(code, spv::OpName, {ConstantId}, words);
      return iteratorAt(code, code.endInsertion());
    }

    /// Removes the access chain, but remembers which spec constant this loads so that we can
    /// replace any load using the access chain
    [[nodiscard]] auto removeAccessChain(SpirvCodeBuffer& code, const SpirvInstruction& ins)
      -> NextInstruction {
      if (ins.arg(3U) != m_buffer_id) {
        return {};
      }

      m_access_chains.emplace(ins.arg(2U), m_constants.at(ins.arg(4U)));
      return eraseInstruction(code, ins);
    }

    /// Replaces the buffer variable with the actual spec constant declarations
    [[nodiscard]] auto replaceVariable(SpirvCodeBuffer& code, const SpirvInstruction& ins) const
      -> NextInstruction {
      if (ins.arg(2U) != m_buffer_id) {
        return {};
      }

      code.beginInsertion(ins.offset());
      code.erase(ins.length());

      for (const Member& member : m_members) {
        putInstruction(code, spv::OpSpecConstant, {member.typeId, member.constantId, 0U});
      }

      return iteratorAt(code, code.endInsertion());
    }

    /// Replaces loads from the buffer with a copy of the respective spec constant
    [[nodiscard]] auto replaceLoad(SpirvCodeBuffer& code, const SpirvInstruction& ins) const
      -> NextInstruction {
      const auto Entry = m_access_chains.find(ins.arg(3U));

      if (Entry == m_access_chains.end()) {
        return {};
      }

      const uint32t TypeId   = ins.arg(1U);
      const uint32t ResultId = ins.arg(2U);

      code.beginInsertion(ins.offset());
      code.erase(ins.length());
      putInstruction(
        code, spv::OpCopyObject, {TypeId, ResultId, m_members.at(Entry->second).constantId});
      return iteratorAt(code, code.endInsertion());
    }
};

/// @brief Turns an input variable into a private variable with the value zero
///
/// Used for inputs that the previous stage does not write.
class InputEliminator {

  public:
    explicit InputEliminator(uint32t location)
        : m_location(location) {}

    void run(SpirvCodeBuffer& code) {
      findVariable(code);

      if (m_variable_id == 0U) {
        return;
      }

      findPrivateTypes();

      if (m_private_types.empty()) {
        return;
      }

      redeclareVariable(code);
      removeFromInterface(code);
      removeDecorations(code);
      patchAccessChains(code);
    }

  private:
    struct TypeInfo {
        /// Type of the elements or components, or 0
        uint32t baseTypeId    = 0U;
        /// Number of elements or components
        uint32t compositeSize = 0U;
    };

    /// A type that is nested in the type of the variable
    struct PrivateType {
        uint32t typeId        = 0U;
        /// Type of private pointers to it
        uint32t pointerTypeId = 0U;
        uint32t compositeSize = 0U;
    };

    uint32t m_location                                      = 0U;

    /// Word index of the variable declaration
    uint32t m_variable_offset                               = 0U;
    uint32t m_variable_id                                   = 0U;
    /// Type that the variable points to
    uint32t                                m_object_type_id = 0U;

    dakt::unordered_map<uint32t, TypeInfo> m_types;
    /// From the type of the variable to its scalar type
    dakt::vector<PrivateType> m_private_types;

    void                      findVariable(SpirvCodeBuffer& code) {
      dakt::unordered_map<uint32t, uint32t> constants;
      dakt::unordered_map<uint32t, uint32t> pointers;
      dakt::unordered_set<uint32t>          candidates;

      for (const SpirvInstruction Ins : code) {
        switch (Ins.opCode()) {
          case spv::OpDecorate:
            if (decorationAt(Ins, 2U) == spv::DecorationLocation && Ins.arg(3U) == m_location) {
              candidates.insert(Ins.arg(1U));
            }
            break;

          case spv::OpConstant : constants.emplace(Ins.arg(2U), Ins.arg(3U)); break;

          case spv::OpTypeInt  :
          case spv::OpTypeFloat: m_types.emplace(Ins.arg(1U), TypeInfo()); break;

          case spv::OpTypeVector:
            m_types.emplace(Ins.arg(1U),
                            TypeInfo{.baseTypeId = Ins.arg(2U), .compositeSize = Ins.arg(3U)});
            break;

          case spv::OpTypeArray:
            if (const auto Length = constants.find(Ins.arg(3U)); Length != constants.end()) {
              m_types.emplace(Ins.arg(1U),
                              TypeInfo{.baseTypeId = Ins.arg(2U), .compositeSize = Length->second});
            }
            break;

          case spv::OpTypePointer: pointers.emplace(Ins.arg(1U), Ins.arg(3U)); break;

          case spv::OpVariable:
            if (storageClassAt(Ins, 3U)
                == spv::StorageClassInput
                && candidates.contains(Ins.arg(2U))) {
              m_variable_offset = Ins.offset();
              m_variable_id     = Ins.arg(2U);
              m_object_type_id  = pointers.at(Ins.arg(1U));
              return;
            }
            break;

          case spv::OpFunction: return;

          default             : break;
        }
      }
    }

    void findPrivateTypes() {
      for (auto iter = m_types.find(m_object_type_id); iter != m_types.end();
           iter      = m_types.find(iter->second.baseTypeId)) {
        m_private_types.push_back({
         .typeId        = iter->first,
         .compositeSize = iter->second.compositeSize,
        });
      }
    }

    void redeclareVariable(SpirvCodeBuffer& code) {
      code.beginInsertion(m_variable_offset);

      // Declare private pointer types
      for (PrivateType& type : m_private_types) {
        type.pointerTypeId = code.allocId();
        putInstruction(
          code, spv::OpTypePointer, {type.pointerTypeId, spv::StorageClassPrivate, type.typeId});
      }

      // Define zero constants, from the scalar type to the type of the variable
      uint32t constantId = 0U;

      for (const PrivateType& type : dakt::views::reverse(m_private_types)) {
        const uint32t Id = code.allocId();

        if (constantId == 0U) {
          putInstruction(code, spv::OpConstant, {type.typeId, Id, 0U});
        } else {
          putInstruction(code,
                         spv::OpConstantComposite,
                         {type.typeId, Id},
                         dakt::vector<uint32t>(type.compositeSize, constantId));
        }

        constantId = Id;
      }

      // Erase and re-declare variable
      code.erase(4U);
      putInstruction(code,
                     spv::OpVariable,
                     {
                      m_private_types.front().pointerTypeId,
                      m_variable_id,
                      spv::StorageClassPrivate,
                      constantId,
                     });
      code.endInsertion();
    }

    void removeFromInterface(SpirvCodeBuffer& code) const {
      // From SPIR-V 1.4 on, the interface lists all global variables
      if (instructionAt(code, 0U).arg(1U) >= spvVersion(1U, 4U)) {
        return;
      }

      for (const SpirvInstruction Ins : code) {
        if (Ins.opCode() == spv::OpEntryPoint) {
          removeVariableFromEntryPoint(code, Ins, m_variable_id);
          return;
        }
      }
    }

    /// @returns Whether a decoration is only valid for inputs and outputs
    [[nodiscard]] static auto isInputDecoration(spv::Decoration decoration) noexcept -> bool {
      switch (decoration) {
        case spv::DecorationLocation:
        case spv::DecorationFlat:
        case spv::DecorationNoPerspective:
        case spv::DecorationCentroid:
        case spv::DecorationPatch:
        case spv::DecorationSample       : return true;
        default                          : return false;
      }
    }

    void removeDecorations(SpirvCodeBuffer& code) const {
      rewriteInstructions(code, [&](const SpirvInstruction& ins) -> NextInstruction {
        if (ins.opCode() == spv::OpFunction) {
          return SpirvCodeBuffer::end();
        }

        if (ins.opCode()
            == spv::OpDecorate
            && ins.arg(1U)
            == m_variable_id
            && isInputDecoration(decorationAt(ins, 2U))) {
          return eraseInstruction(code, ins);
        }

        return {};
      });
    }

    /// Fixes up pointer types used in access chain instructions
    void patchAccessChains(SpirvCodeBuffer& code) const {
      // Nesting depth of the object that an access chain points to
      dakt::unordered_map<uint32t, uint32t> chainDepths = {
       {m_variable_id, 0U},
      };

      for (const SpirvInstruction Ins : code) {
        if (Ins.opCode() != spv::OpAccessChain && Ins.opCode() != spv::OpInBoundsAccessChain) {
          continue;
        }

        if (const auto Base = chainDepths.find(Ins.arg(3U)); Base != chainDepths.end()) {
          const uint32t Depth = Base->second + Ins.length() - 4U;
          Ins.setArg(1U, m_private_types.at(Depth).pointerTypeId);
          chainDepths.emplace(Ins.arg(2U), Depth);
        }
      }
    }
};

/// @brief Swizzles the color outputs of a fragment shader at the end of its main function
class OutputSwizzler {

  public:
    using Swizzles = dakt::array<VkComponentMapping, kMaxNumRenderTargets>;

    explicit OutputSwizzler(const Swizzles& swizzles)
        : m_swizzles(swizzles) {}

    /// @param code The code
    /// @param outputMask Locations that the shader writes
    void run(SpirvCodeBuffer& code, uint32t outputMask) {
      // Skip this step entirely if all relevant outputs use the identity swizzle
      if (!needsEpilogue(outputMask)) {
        return;
      }

      findOutputs(code);

      // Oops, this shouldn't happen
      if (m_epilogue_offset == 0U) {
        return;
      }

      code.beginInsertion(m_epilogue_offset);

      for (const Output& output : m_outputs) {
        const uint32t ValueId =
          output.componentCount == 1U ? emitScalar(code, output) : emitVector(code, output);

        if (ValueId != 0U) {
          putInstruction(code, spv::OpStore, {output.variableId, ValueId});
        }
      }

      code.endInsertion();

      // If necessary, insert constants
      code.beginInsertion(m_variable_offset);

      for (const ZeroConstant& constant : m_constants) {
        putInstruction(code, spv::OpConstant, {constant.typeId, constant.id, 0U});
      }

      code.endInsertion();
    }

  private:
    using Components = dakt::array<uint32t, kColorComponents>;

    struct Output {
        uint32t variableId      = 0U;
        uint32t typeId          = 0U;
        uint32t location        = 0U;
        uint32t componentCount  = 0U;
        uint32t componentTypeId = 0U;
    };

    struct TypeInfo {
        uint32t componentCount  = 0U;
        uint32t componentTypeId = 0U;
    };

    struct ZeroConstant {
        uint32t id     = 0U;
        uint32t typeId = 0U;
    };

    Swizzles m_swizzles                                     = {};

    /// Word index of the last instruction of the main function
    uint32t m_epilogue_offset                               = 0U;
    /// Word index of the first variable
    uint32t                               m_variable_offset = 0U;

    dakt::unordered_map<uint32t, uint32t> m_locations;
    /// Scalar and vector types
    dakt::unordered_map<uint32t, TypeInfo> m_types;
    /// Object type for each type of a pointer to an output
    dakt::unordered_map<uint32t, uint32t> m_pointers;

    dakt::vector<Output>                  m_outputs;
    dakt::vector<ZeroConstant>            m_constants;

    [[nodiscard]] auto getSwizzle(uint32t location) const noexcept -> VkComponentMapping {
      return location < m_swizzles.size() ? m_swizzles[location] : VkComponentMapping{};
    }

    [[nodiscard]] auto needsEpilogue(uint32t outputMask) const noexcept -> bool {
      bool result = false;

      for (const uint32t Location : bit::BitMask(outputMask)) {
        result = result || !util::isIdentityMapping(getSwizzle(Location));
      }

      return result;
    }

    /// Gathers the output variables, and finds out where to insert code
    void findOutputs(SpirvCodeBuffer& code) {
      uint32t entryPointId = 0U;
      uint32t functionId   = 0U;
      uint32t lastOffset   = 0U;

      for (const SpirvInstruction Ins : code) {
        switch (Ins.opCode()) {
          case spv::OpEntryPoint: entryPointId = Ins.arg(2U); break;
          case spv::OpFunction  : functionId = Ins.arg(2U); break;

          case spv::OpFunctionEnd:
            if (functionId == entryPointId) {
              m_epilogue_offset = lastOffset;
              return;
            }
            break;

          default:
            handleDeclaration(Ins);
            lastOffset = Ins.offset();
            break;
        }
      }
    }

    void handleDeclaration(const SpirvInstruction& ins) {
      switch (ins.opCode()) {
        case spv::OpDecorate:
          if (decorationAt(ins, 2U) == spv::DecorationLocation) {
            m_locations.emplace(ins.arg(1U), ins.arg(3U));
          }
          break;

        case spv::OpTypeInt:
        case spv::OpTypeFloat:
          m_types.emplace(ins.arg(1U),
                          TypeInfo{.componentCount = 1U, .componentTypeId = ins.arg(1U)});
          break;

        case spv::OpTypeVector:
          m_types.emplace(ins.arg(1U),
                          TypeInfo{.componentCount = ins.arg(3U), .componentTypeId = ins.arg(2U)});
          break;

        case spv::OpTypePointer:
          if (storageClassAt(ins, 2U) == spv::StorageClassOutput) {
            m_pointers.emplace(ins.arg(1U), ins.arg(3U));
          }
          break;

        case spv::OpVariable: handleVariable(ins); break;

        default             : break;
      }
    }

    void handleVariable(const SpirvInstruction& ins) {
      if (m_variable_offset == 0U) {
        m_variable_offset = ins.offset();
      }

      if (storageClassAt(ins, 3U) != spv::StorageClassOutput) {
        return;
      }

      const auto Location = m_locations.find(ins.arg(2U));
      const auto Pointer  = m_pointers.find(ins.arg(1U));

      if (Location == m_locations.end() || Pointer == m_pointers.end()) {
        return;
      }

      const auto Type = m_types.find(Pointer->second);

      if (Type == m_types.end()) {
        return;
      }

      m_outputs.push_back({
       .variableId      = ins.arg(2U),
       .typeId          = Type->first,
       .location        = Location->second,
       .componentCount  = Type->second.componentCount,
       .componentTypeId = Type->second.componentTypeId,
      });
    }

    /// Allocates a zero constant with the component type of an output
    auto addZero(SpirvCodeBuffer& code, const Output& output) -> uint32t {
      const uint32t Id = code.allocId();
      m_constants.push_back({.id = Id, .typeId = output.componentTypeId});
      return Id;
    }

    /// @returns ID of the new value of an output with one component, or 0 to keep the value
    [[nodiscard]] auto emitScalar(SpirvCodeBuffer& code, const Output& output) -> uint32t {
      const bool bKeep = util::getComponentIndex(getSwizzle(output.location).r, 0U) == 0U;
      return bKeep ? 0U : addZero(code, output);
    }

    /// @returns ID of the new value of an output, or 0 to keep the value
    [[nodiscard]] auto emitVector(SpirvCodeBuffer& code, const Output& output) -> uint32t {
      const VkComponentMapping Swizzle = getSwizzle(output.location);
      const Components         Indices = {
       util::getComponentIndex(Swizzle.r, 0U),
       util::getComponentIndex(Swizzle.g, 1U),
       util::getComponentIndex(Swizzle.b, 2U),
       util::getComponentIndex(Swizzle.a, 3U),
      };

      bool needsSwizzle = false;
      bool needsZero    = false;

      for (uint32t i = 0U; i < output.componentCount; i++) {
        needsSwizzle = needsSwizzle || Indices[i] != i;
        needsZero    = needsZero || Indices[i] >= output.componentCount;
      }

      if (!needsSwizzle) {
        return 0U;
      }

      // Components that the output does not have read as zero
      const uint32t ZeroId = needsZero ? addZero(code, output) : 0U;
      const uint32t LoadId = code.allocId();
      putInstruction(code, spv::OpLoad, {output.typeId, LoadId, output.variableId});

      if (!needsZero) {
        const uint32t ShuffleId = code.allocId();
        putInstruction(code,
                       spv::OpVectorShuffle,
                       {output.typeId, ShuffleId, LoadId, LoadId},
                       dakt::span(Indices).first(output.componentCount));
        return ShuffleId;
      }

      Components ids = {};

      for (uint32t i = 0U; i < output.componentCount; i++) {
        ids[i] = ZeroId;

        if (Indices[i] < output.componentCount) {
          ids[i] = code.allocId();
          putInstruction(
            code, spv::OpCompositeExtract, {output.componentTypeId, ids[i], LoadId, Indices[i]});
        }
      }

      const uint32t ConstructId = code.allocId();
      putInstruction(code,
                     spv::OpCompositeConstruct,
                     {output.typeId, ConstructId},
                     dakt::span(ids).first(output.componentCount));
      return ConstructId;
    }
};

/// @brief Disables interpolation of input variables
/// @param code The code
/// @param inputMask Locations of the inputs to change
void emitFlatShadingDeclarations(SpirvCodeBuffer& code, uint32t inputMask) {
  if (inputMask == 0U) {
    return;
  }

  dakt::unordered_set<uint32t> candidates;
  /// First interpolation decoration of each variable
  dakt::unordered_map<uint32t, SpirvInstruction> interpolation;
  dakt::vector<uint32t>                          undecorated;

  usize                                          decorationsEnd = 0U;

  for (const SpirvInstruction Ins : code) {
    if (Ins.opCode() == spv::OpDecorate) {
      decorationsEnd = usize{Ins.offset()} + Ins.length();

      switch (decorationAt(Ins, 2U)) {
        case spv::DecorationLocation:
          if ((inputMask & bitAt(Ins.arg(3U))) != 0U) {
            candidates.insert(Ins.arg(1U));
          }
          break;

        case spv::DecorationFlat:
        case spv::DecorationCentroid:
        case spv::DecorationSample:
        case spv::DecorationNoPerspective: interpolation.emplace(Ins.arg(1U), Ins); break;

        default                          : break;
      }
    } else if (Ins.opCode()
               == spv::OpVariable
               && storageClassAt(Ins, 3U)
               == spv::StorageClassInput
               && candidates.contains(Ins.arg(2U))) {
      // Change the existing decoration if there is one. All decorations precede the variables.
      if (const auto Entry = interpolation.find(Ins.arg(2U)); Entry != interpolation.end()) {
        Entry->second.setArg(2U, spv::DecorationFlat);
      } else {
        undecorated.push_back(Ins.arg(2U));
      }
    }
  }

  // Insert new decorations for remaining variables
  code.beginInsertion(decorationsEnd);

  for (const uint32t Id : undecorated) {
    putInstruction(code, spv::OpDecorate, {Id, spv::DecorationFlat});
  }

  code.endInsertion();
}

/// @brief Primitive topology, as seen by a geometry shader
struct InputTopology {
    VkPrimitiveTopology topology    = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    spv::ExecutionMode  mode        = spv::ExecutionModeMax;
    uint32t             vertexCount = 0U;
};

constexpr auto kInputTopologies = dakt::to_array<InputTopology>({
 {                  .topology    = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
  .mode        = spv::ExecutionModeInputPoints,
  .vertexCount = 1U},
 {                   .topology    = VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
  .mode        = spv::ExecutionModeInputLines,
  .vertexCount = 2U},
 {    .topology    = VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY,
  .mode        = spv::ExecutionModeInputLinesAdjacency,
  .vertexCount = 4U},
 {               .topology    = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
  .mode        = spv::ExecutionModeTriangles,
  .vertexCount = 3U},
 {.topology    = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY,
  .mode        = spv::ExecutionModeInputTrianglesAdjacency,
  .vertexCount = 6U},
});

/// @brief Changes the input primitive topology of a geometry shader
///
/// Vertices that the new topology does not have read as zero.
class InputTopologyPatcher {

  public:
    explicit InputTopologyPatcher(const InputTopology& topology)
        : m_topology(topology) {}

    void run(SpirvCodeBuffer& code) {
      rewriteInstructions(
        code, [&](const SpirvInstruction& ins) -> NextInstruction { return patch(code, ins); });

      insertNullVariables(code);
      extendInterface(code);
    }

  private:
    /// A private variable with the value zero
    struct NullVariable {
        uint32t id     = 0U;
        uint32t typeId = 0U;
    };

    struct ArrayType {
        uint32t elementTypeId     = 0U;
        /// Array type with the new vertex count, or 0
        uint32t replacementTypeId = 0U;
    };

    InputTopology m_topology;

    uint32t       m_uint_type_id = 0U;
    uint32t       m_sint_type_id = 0U;

    /// Word index of the first function
    uint32t m_function_offset    = 0U;

    /// Values of 32-bit integer constants, and IDs of the constants by value
    dakt::unordered_map<uint32t, uint32t> m_constant_values;
    dakt::unordered_map<uint32t, uint32t> m_constant_ids;
    /// Null constants by type
    dakt::unordered_map<uint32t, uint32t>   m_null_constants;

    dakt::unordered_map<uint32t, ArrayType> m_array_types;
    dakt::unordered_set<uint32t>            m_input_variables;

    /// Access chains to vertices that do not exist
    dakt::unordered_set<uint32t> m_null_chains;
    /// Null variables by type, and in the order they are declared in
    dakt::unordered_map<uint32t, uint32t> m_null_variable_ids;
    dakt::vector<NullVariable>            m_null_variables;

    [[nodiscard]] auto                    patch(SpirvCodeBuffer& code, const SpirvInstruction& ins)
      -> NextInstruction {
      switch (ins.opCode()) {
        case spv::OpExecutionMode: patchExecutionMode(ins); return {};

        case spv::OpConstant:
          if (ins.arg(1U) == m_uint_type_id || ins.arg(1U) == m_sint_type_id) {
            m_constant_values.emplace(ins.arg(2U), ins.arg(3U));
            m_constant_ids.emplace(ins.arg(3U), ins.arg(2U));
          }
          return {};

        case spv::OpConstantNull: m_null_constants.emplace(ins.arg(1U), ins.arg(2U)); return {};

        case spv::OpTypeInt:
          if (ins.arg(2U) == bit::kBitsPerDword) {
            (ins.arg(3U) != 0U ? m_sint_type_id : m_uint_type_id) = ins.arg(1U);
          }
          return {};

        case spv::OpTypeArray:
          m_array_types.emplace(ins.arg(1U), ArrayType{.elementTypeId = ins.arg(2U)});
          return {};

        case spv::OpTypePointer: return patchPointerType(code, ins);

        case spv::OpVariable:
          if (storageClassAt(ins, 3U) == spv::StorageClassInput) {
            m_input_variables.insert(ins.arg(2U));
          }
          return {};

        case spv::OpFunction:
          if (m_function_offset == 0U) {
            m_function_offset = ins.offset();
          }
          return {};

        case spv::OpAccessChain:
        case spv::OpInBoundsAccessChain:
          if (!isNullChain(ins)) {
            return {};
          }

          m_null_chains.insert(ins.arg(2U));
          return eraseInstruction(code, ins);

        case spv::OpLoad: patchLoad(code, ins); return {};

        default         : return {};
      }
    }

    void patchExecutionMode(const SpirvInstruction& ins) const noexcept {
      const auto Mode = static_cast<spv::ExecutionMode>(ins.arg(2U));

      if (dakt::ranges::contains(kInputTopologies, Mode, &InputTopology::mode)) {
        ins.setArg(2U, m_topology.mode);
      }
    }

    /// We know that all input arrays use the vertex count as their outer array size, so it is safe
    /// for us to simply replace the array type of any pointer type declaration with an
    /// appropriately sized array.
    [[nodiscard]] auto patchPointerType(SpirvCodeBuffer& code, const SpirvInstruction& ins)
      -> NextInstruction {
      if (storageClassAt(ins, 2U) != spv::StorageClassInput) {
        return {};
      }

      const auto Array = m_array_types.find(ins.arg(3U));

      if (Array == m_array_types.end()) {
        return {};
      }

      ArrayType& type = Array->second;

      if (type.replacementTypeId != 0U) {
        ins.setArg(3U, type.replacementTypeId);
        return {};
      }

      const uint32t Length   = ins.length();
      type.replacementTypeId = code.allocId();
      ins.setArg(3U, type.replacementTypeId);

      // Emit the new array type before the pointer type. It is legal to declare identical array
      // types multiple times.
      code.beginInsertion(ins.offset());

      const uint32t LengthId = getVertexCountConstant(code);
      putInstruction(
        code, spv::OpTypeArray, {type.replacementTypeId, type.elementTypeId, LengthId});

      return iteratorAt(code, code.endInsertion() + Length);
    }

    /// @returns ID of a constant with the vertex count, which is declared if necessary
    [[nodiscard]] auto getVertexCountConstant(SpirvCodeBuffer& code) -> uint32t {
      if (const auto Entry = m_constant_ids.find(m_topology.vertexCount);
          Entry != m_constant_ids.end()) {
        return Entry->second;
      }

      if (m_uint_type_id == 0U) {
        m_uint_type_id = code.allocId();
        putInstruction(code, spv::OpTypeInt, {m_uint_type_id, bit::kBitsPerDword, 0U});
      }

      const uint32t Id = code.allocId();
      putInstruction(code, spv::OpConstant, {m_uint_type_id, Id, m_topology.vertexCount});

      m_constant_ids.emplace(m_topology.vertexCount, Id);
      m_constant_values.emplace(Id, m_topology.vertexCount);
      return Id;
    }

    /// @returns Whether an access chain is based on a vertex that does not exist
    [[nodiscard]] auto isNullChain(const SpirvInstruction& ins) const -> bool {
      if (!m_input_variables.contains(ins.arg(3U))) {
        return m_null_chains.contains(ins.arg(3U));
      }

      const auto Index = m_constant_values.find(ins.arg(4U));
      return Index != m_constant_values.end() && Index->second >= m_topology.vertexCount;
    }

    /// Loads from a null variable instead of a null access chain. We should never load the entire
    /// array at once, so ignore that case.
    void patchLoad(SpirvCodeBuffer& code, const SpirvInstruction& ins) {
      if (!m_null_chains.contains(ins.arg(3U))) {
        return;
      }

      const uint32t TypeId   = ins.arg(1U);
      auto          variable = m_null_variable_ids.find(TypeId);

      if (variable == m_null_variable_ids.end()) {
        variable = m_null_variable_ids.emplace(TypeId, code.allocId()).first;
        m_null_variables.push_back({.id = variable->second, .typeId = TypeId});
      }

      ins.setArg(3U, variable->second);
    }

    void insertNullVariables(SpirvCodeBuffer& code) {
      code.beginInsertion(m_function_offset);

      for (const NullVariable& variable : m_null_variables) {
        auto constant = m_null_constants.find(variable.typeId);

        if (constant == m_null_constants.end()) {
          constant = m_null_constants.emplace(variable.typeId, code.allocId()).first;
          putInstruction(code, spv::OpConstantNull, {variable.typeId, constant->second});
        }

        const uint32t PointerTypeId = code.allocId();
        putInstruction(
          code, spv::OpTypePointer, {PointerTypeId, spv::StorageClassPrivate, variable.typeId});
        putInstruction(code,
                       spv::OpVariable,
                       {PointerTypeId, variable.id, spv::StorageClassPrivate, constant->second});
      }

      code.endInsertion();
    }

    /// Adds newly declared null variables to the entry point
    void extendInterface(SpirvCodeBuffer& code) const {
      for (const SpirvInstruction Ins : code) {
        if (Ins.opCode() != spv::OpEntryPoint) {
          continue;
        }

        const uint32t Length = Ins.length();
        const auto    Count  = static_cast<uint32t>(m_null_variables.size());
        Ins.setArg(0U, spv::OpEntryPoint | ((Length + Count) << spv::WordCountShift));

        code.beginInsertion(usize{Ins.offset()} + Length);

        for (const NullVariable& variable : m_null_variables) {
          code.putWord(variable.id);
        }

        code.endInsertion();
        return;
      }
    }
};

/// @brief Changes the input primitive topology of a geometry shader, if it is a list topology
void patchInputTopology(SpirvCodeBuffer& code, VkPrimitiveTopology topology) {
  const auto Entry = dakt::ranges::find(kInputTopologies, topology, &InputTopology::topology);

  if (Entry != kInputTopologies.end()) {
    InputTopologyPatcher(*Entry).run(code);
  }
}

} // namespace

SwvkSpirvShader::SwvkSpirvShader(const SwvkSpirvShaderCreateInfo& info, SpirvCodeBuffer&& code)
    : m_info(info)
    , m_code(dakt::move(code))
    , m_layout(getShaderStage(m_code))
    , m_debug_name(info.debugName) {
  // The bindings do not have to outlive the constructor
  m_info.bindings                   = {};

  const auto Stage                  = static_cast<VkShaderStageFlagBits>(m_layout.getStageMask());

  m_code_metadata.stage             = Stage;
  m_code_metadata.flatShadingInputs = info.flatShadingInputs;
  m_code_metadata.patchVertexCount  = info.patchVertexCount;

  // Copy resource binding slot infos
  for (const SwvkBindingInfo& binding : info.bindings) {
    m_layout.addBindings(dakt::array{SwvkShaderDescriptor(binding, Stage)});
  }

  // Run an analysis pass over the SPIR-V code to gather some info that we may need during
  // pipeline compilation.
  gatherMetadata();

  if ((info.samplerHeap.getStageMask() & Stage) != 0U) {
    m_layout.addSamplerHeap(
      SwvkShaderBinding(Stage, info.samplerHeap.getSet(), info.samplerHeap.getBinding()));
  }

  if (usesSpecDataBuffer()) {
    m_layout.addSpecDataBuffer(
      SwvkShaderBinding(Stage, info.specDataBuffer.getSet(), info.specDataBuffer.getBinding()));
  }

  if (m_debug_name.empty()) {
    m_debug_name = dakt::to_string(getCookie());
  }
}

auto SwvkSpirvShader::getLayout() -> SwvkPipelineLayoutBuilder {
  return m_layout;
}

auto SwvkSpirvShader::getShaderMetadata() -> SwvkShaderMetadata {
  return m_code_metadata;
}

void SwvkSpirvShader::compile() {
  // No-op since SPIR-V is already compiled
}

auto SwvkSpirvShader::getCode(const SwvkShaderBindingMap* bindings,
                              const SwvkShaderLinkage*    linkage) -> SpirvCodeBuffer {
  const VkShaderStageFlagBits Stage = m_code_metadata.stage;
  SpirvCodeBuffer             code  = m_code;

  if (linkage != nullptr && usesSpecDataBuffer()) {
    lowerSpecDataBufferToConstants(code);
  }

  patchResourceBindingsAndIoLocations(code, *bindings, linkage);

  if (linkage == nullptr) {
    return code;
  }

  // Undefined I/O handling is coarse, and not supported for tessellation shaders.
  if (Stage != VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT) {
    const uint32t ProducedMask = linkage->prevStageOutputs.computeMask();
    const uint32t ConsumedMask = m_code_metadata.inputs.computeMask();

    // Replace undefined input variables with zero
    for (const uint32t Location : bit::BitMask(ConsumedMask & ~ProducedMask)) {
      InputEliminator(Location).run(code);
    }
  }

  // Patch primitive topology as necessary
  if (Stage
      == VK_SHADER_STAGE_GEOMETRY_BIT
      && linkage->inputTopology
      != m_code_metadata.inputTopology
      && linkage->inputTopology
      != VK_PRIMITIVE_TOPOLOGY_MAX_ENUM) {
    patchInputTopology(code, linkage->inputTopology);
  }

  if (Stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
    // Emit fragment shader swizzles as necessary
    OutputSwizzler(linkage->rtSwizzles).run(code, m_code_metadata.outputs.computeMask());

    // Emit input decorations for flat shading as necessary
    if (linkage->fsFlatShading) {
      emitFlatShadingDeclarations(code, m_info.flatShadingInputs);
    }
  }

  return code;
}

void SwvkSpirvShader::dump(dakt::ostream& outputStream) {
  m_code.store(outputStream);
}

auto SwvkSpirvShader::debugName() -> dakt::string {
  return m_debug_name;
}

void SwvkSpirvShader::gatherMetadata() {
  const IdOffsets Offsets          = gatherIdOffsets(m_code);
  uint32t         specDataBufferId = 0U;

  for (const SpirvInstruction Ins : m_code) {
    switch (Ins.opCode()) {
      case spv::OpCapability: handleCapability(static_cast<spv::Capability>(Ins.arg(1U))); break;

      case spv::OpExecutionMode:
        handleExecutionMode(static_cast<spv::ExecutionMode>(Ins.arg(2U)));
        break;

      case spv::OpDecorate: handleDecoration(Ins, kNoMember, 2U); break;

      case spv::OpMemberDecorate:
        handleDecoration(Ins, static_cast<int32t>(Ins.arg(2U)), 3U);
        break;

      case spv::OpSource:
        if (Ins.length() > 3U && m_info.debugName.empty()) {
          handleDebugName(Offsets, Ins.arg(3U));
        }
        break;

      case spv::OpVariable:
        handleVariable(Offsets, Ins);

        // Memorize the ID of the spec data buffer so we can inspect access chains for any
        // accessed spec constant
        if (isSpecDataBuffer(Ins)) {
          specDataBufferId = Ins.arg(2U);
        }
        break;

      case spv::OpAccessChain:
      case spv::OpInBoundsAccessChain:
        if (Ins.arg(3U) == specDataBufferId) {
          handleSpecDataAccess(Offsets, Ins);
        }
        break;

      default: break;
    }
  }
}

void SwvkSpirvShader::handleCapability(spv::Capability capability) noexcept {
  const bool bFragment = m_code_metadata.stage == VK_SHADER_STAGE_FRAGMENT_BIT;

  switch (capability) {
    case spv::CapabilitySampleRateShading:
      m_code_metadata.flags.set(SwvkShaderFlag::kHasSampleRateShading);
      break;

    case spv::CapabilityShaderLayer:
      if (!bFragment) {
        m_code_metadata.flags.set(SwvkShaderFlag::kExportsLayer);
      }
      break;

    case spv::CapabilityShaderViewportIndex:
      if (!bFragment) {
        m_code_metadata.flags.set(SwvkShaderFlag::kExportsViewport);
      }
      break;

    case spv::CapabilitySparseResidency:
      m_code_metadata.flags.set(SwvkShaderFlag::kUsesSparseResidency);
      break;

    case spv::CapabilityFragmentFullyCoveredEXT:
      m_code_metadata.flags.set(SwvkShaderFlag::kUsesFragmentCoverage);
      break;

    default: break;
  }
}

void SwvkSpirvShader::handleExecutionMode(spv::ExecutionMode mode) noexcept {
  switch (mode) {
    case spv::ExecutionModeStencilRefReplacingEXT:
      m_code_metadata.flags.set(SwvkShaderFlag::kExportsStencilRef);
      break;

    case spv::ExecutionModePointMode:
      m_code_metadata.flags.set(SwvkShaderFlag::kTessellationPoints);
      break;

    case spv::ExecutionModeInputPoints:
      m_code_metadata.inputTopology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
      break;

    case spv::ExecutionModeInputLines:
      m_code_metadata.inputTopology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
      break;

    case spv::ExecutionModeInputLinesAdjacency:
      m_code_metadata.inputTopology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
      break;

    case spv::ExecutionModeInputTrianglesAdjacency:
      m_code_metadata.inputTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
      break;

    case spv::ExecutionModeTriangles:
      // Input of geometry shaders, but the domain of tessellation shaders
      if (m_code_metadata.stage == VK_SHADER_STAGE_GEOMETRY_BIT) {
        m_code_metadata.inputTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      } else if (m_code_metadata.stage
                 == VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT
                 || m_code_metadata.stage
                 == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT) {
        m_code_metadata.outputTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      }
      break;

    case spv::ExecutionModeOutputPoints:
      m_code_metadata.outputTopology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
      break;

    // For metadata purposes we use list topologies everywhere
    case spv::ExecutionModeIsolines:
    case spv::ExecutionModeOutputLineStrip:
      m_code_metadata.outputTopology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
      break;

    // Quads are a tessellation domain only, this will produce triangles
    case spv::ExecutionModeQuads:
    case spv::ExecutionModeOutputTriangleStrip:
      m_code_metadata.outputTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      break;

    default: break;
  }
}

void SwvkSpirvShader::handleDecoration(const SpirvInstruction& ins,
                                       int32t                  member,
                                       uint32t                 baseArg) {
  const uint32t Id         = ins.arg(1U);
  const uint32t Value      = ins.arg(baseArg + 1U);

  const auto [First, Last] = m_decorations.equal_range(Id);
  auto entry               = dakt::find_if(First, Last, [member](const auto& decoration) -> bool {
    return decoration.second.memberIndex == member;
  });

  if (entry == Last) {
    entry                     = m_decorations.emplace(Id, Decorations());
    entry->second.memberIndex = member;
  }

  Decorations& decorations = entry->second;

  switch (decorationAt(ins, baseArg)) {
    case spv::DecorationLocation     : decorations.location = Value; break;
    case spv::DecorationIndex        : decorations.index = Value; break;
    case spv::DecorationComponent    : decorations.component = Value; break;
    case spv::DecorationDescriptorSet: decorations.set = Value; break;
    case spv::DecorationBinding      : decorations.binding = Value; break;
    case spv::DecorationStream       : decorations.stream = Value; break;
    case spv::DecorationPatch        : decorations.patch = true; break;
    case spv::DecorationBuiltIn      : decorations.builtIn = static_cast<spv::BuiltIn>(Value); break;
    case spv::DecorationSpecId       : m_code_metadata.specConstantMask |= bitAt(Value); break;
    default                          : break;
  }
}

void SwvkSpirvShader::handleDebugName(const IdOffsets& idOffsets, uint32t stringId) {
  const auto Entry = idOffsets.find(stringId);

  if (Entry == idOffsets.end()) {
    return;
  }

  if (const char* szName = instructionAt(m_code, Entry->second).chr(2U); szName != nullptr) {
    m_debug_name += szName;
  }
}

void SwvkSpirvShader::handleVariable(const IdOffsets& idOffsets, const SpirvInstruction& ins) {
  const uint32t          Id      = ins.arg(2U);
  const auto             Storage = storageClassAt(ins, 3U);

  const SpirvInstruction Pointer = instructionAt(m_code, idOffsets.at(ins.arg(1U)));
  SpirvInstruction       type    = instructionAt(m_code, idOffsets.at(Pointer.arg(3U)));

  if (Storage == spv::StorageClassPushConstant) {
    m_push_data_struct_id = type.arg(1U);
    addPushData();
    return;
  }

  if (Storage != spv::StorageClassInput && Storage != spv::StorageClassOutput) {
    return;
  }

  // Tess control outputs as well as inputs, tess eval inputs and geometry inputs must use array
  // types for non-patch constant variables. Unwrap the outer array.
  if (type.opCode()
      == spv::OpTypeArray
      && isPerVertexArray(Storage)
      && !getDecorations(Id, kNoMember).patch) {
    type = instructionAt(m_code, idOffsets.at(type.arg(2U)));
  }

  if (type.opCode() != spv::OpTypeStruct) {
    handleIoVariable(idOffsets, type, Storage, Id, kNoMember);
    return;
  }

  for (uint32t i = 2U; i < type.length(); i++) {
    handleIoVariable(idOffsets,
                     instructionAt(m_code, idOffsets.at(type.arg(i))),
                     Storage,
                     type.arg(1U),
                     static_cast<int32t>(i - 2U));
  }
}

void SwvkSpirvShader::handleIoVariable(const IdOffsets&        idOffsets,
                                       const SpirvInstruction& type,
                                       spv::StorageClass       storage,
                                       uint32t                 id,
                                       int32t                  member) {
  const Decorations& decorations = getDecorations(id, member);

  if (storage == spv::StorageClassOutput) {
    // Only the first vertex stream is rasterized
    if (m_code_metadata.stage
        == VK_SHADER_STAGE_GEOMETRY_BIT
        && decorations.stream.value_or(0U)
        != 0U) {
      return;
    }

    if (decorations.builtIn == spv::BuiltInPosition) {
      m_code_metadata.flags.set(SwvkShaderFlag::kExportsPosition);
    }

    if (decorations.builtIn == spv::BuiltInSampleMask) {
      m_code_metadata.flags.set(SwvkShaderFlag::kExportsSampleMask);
    }
  }

  SwvkShaderIoVar var;
  var.builtIn         = decorations.builtIn.value_or(spv::BuiltInMax);
  var.location        = static_cast<uint8t>(decorations.location.value_or(0U)
                                            | (decorations.index.value_or(0U) << kIndexShift));

  const IoSize Size   = getIoSize(m_code, idOffsets, type, var.builtIn);
  var.componentIndex  = static_cast<uint8t>(decorations.component.value_or(0U));
  var.componentCount  = static_cast<uint8t>(Size.components);
  var.isPatchConstant = decorations.patch;

  SwvkShaderIo& io =
    storage == spv::StorageClassOutput ? m_code_metadata.outputs : m_code_metadata.inputs;

  for (uint32t i = 0U; i < Size.locations; i++) {
    io.add(var);
    var.location += 1U;
  }
}

void SwvkSpirvShader::addPushData() {
  const VkShaderStageFlagBits Stage     = m_code_metadata.stage;
  const VkShaderStageFlags    AllStages = (Stage & VK_SHADER_STAGE_ALL_GRAPHICS) != 0U
                                            ? VK_SHADER_STAGE_ALL_GRAPHICS
                                            : VK_SHADER_STAGE_COMPUTE_BIT;

  const auto Add = [this](const SwvkPushDataBlock& block, VkShaderStageFlags stages) -> void {
    if (!block.isEmpty()) {
      m_layout.addPushData(SwvkPushDataBlock(stages,
                                             block.getOffset(),
                                             block.getSize(),
                                             block.getAlignment(),
                                             block.getResourceDwordMask()));
    }
  };

  Add(m_info.sharedPushData, AllStages);
  Add(m_info.localPushData, Stage);
}

void SwvkSpirvShader::handleSpecDataAccess(const IdOffsets&        idOffsets,
                                           const SpirvInstruction& ins) {
  const auto Entry = idOffsets.find(ins.arg(4U));

  if (Entry != idOffsets.end()) {
    if (const SpirvInstruction Index = instructionAt(m_code, Entry->second);
        Index.opCode() == spv::OpConstant) {
      m_code_metadata.specConstantMask |= bitAt(Index.arg(3U));
      return;
    }
  }

  Logger::error("SWVK: Expected constant index into spec data buffer");
}

auto SwvkSpirvShader::isSpecDataBuffer(const SpirvInstruction& variable) const -> bool {
  if (storageClassAt(variable, 3U) != spv::StorageClassUniform || !usesSpecDataBuffer()) {
    return false;
  }

  const Decorations& decorations = getDecorations(variable.arg(2U), kNoMember);
  return decorations.set
         == m_info.specDataBuffer.getSet()
         && decorations.binding
         == m_info.specDataBuffer.getBinding();
}

auto SwvkSpirvShader::isPerVertexArray(spv::StorageClass storage) const noexcept -> bool {
  switch (m_code_metadata.stage) {
    case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT   : return true;
    case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT:
    case VK_SHADER_STAGE_GEOMETRY_BIT               : return storage == spv::StorageClassInput;
    default                                         : return false;
  }
}

auto SwvkSpirvShader::usesSpecDataBuffer() const noexcept -> bool {
  return (m_info.specDataBuffer.getStageMask() & m_code_metadata.stage) != 0U;
}

auto SwvkSpirvShader::getDecorations(uint32t id, int32t member) const -> const Decorations& {
  static constexpr Decorations kDefault = {};

  const auto [First, Last]              = m_decorations.equal_range(id);
  const auto Entry = dakt::find_if(First, Last, [member](const auto& decoration) -> bool {
    return decoration.second.memberIndex == member;
  });

  return Entry != Last ? Entry->second : kDefault;
}

void SwvkSpirvShader::patchResourceBindingsAndIoLocations(SpirvCodeBuffer&            code,
                                                          const SwvkShaderBindingMap& bindings,
                                                          const SwvkShaderLinkage* linkage) const {
  const bool      bDualSource = linkage != nullptr && linkage->fsDualSrcBlend;
  const IdOffsets Offsets     = gatherIdOffsets(code);

  for (const SpirvInstruction Ins : code) {
    switch (Ins.opCode()) {
      case spv::OpDecorate:
        patchDecoration(Ins, bindings);

        if (bDualSource) {
          patchDualSourceBlending(code, Offsets, Ins);
        }
        break;

      case spv::OpMemberDecorate:
        // Offsets of push data members
        if (decorationAt(Ins, 3U)
            == spv::DecorationOffset
            && Ins.arg(1U)
            == m_push_data_struct_id) {
          const uint32t Offset = bindings.mapPushData(m_code_metadata.stage, Ins.arg(4U));

          if (Offset < kMaxTotalPushDataSize) {
            Ins.setArg(4U, Offset);
          }
        }
        break;

      case spv::OpFunction: return;

      default             : break;
    }
  }
}

void SwvkSpirvShader::patchDecoration(const SpirvInstruction&     ins,
                                      const SwvkShaderBindingMap& bindings) const {
  const spv::Decoration Decoration = decorationAt(ins, 2U);

  if (Decoration != spv::DecorationDescriptorSet && Decoration != spv::DecorationBinding) {
    return;
  }

  const Decorations&       decorations = getDecorations(ins.arg(1U), kNoMember);
  const SwvkShaderBinding* pMapped     = bindings.mapBinding(SwvkShaderBinding(
    m_code_metadata.stage, decorations.set.value_or(0U), decorations.binding.value_or(0U)));

  if (pMapped != nullptr) {
    ins.setArg(
      3U, Decoration == spv::DecorationDescriptorSet ? pMapped->getSet() : pMapped->getBinding());
  }
}

void SwvkSpirvShader::patchDualSourceBlending(SpirvCodeBuffer&        code,
                                              const IdOffsets&        idOffsets,
                                              const SpirvInstruction& ins) const {
  const uint32t         Id         = ins.arg(1U);
  const spv::Decoration Decoration = decorationAt(ins, 2U);

  if ((Decoration != spv::DecorationLocation && Decoration != spv::DecorationIndex)
      || getDecorations(Id, kNoMember).location
      != 1U) {
    return;
  }

  // Ensure that what we're patching is actually an output variable
  if (storageClassAt(instructionAt(code, idOffsets.at(Id)), 3U) == spv::StorageClassOutput) {
    ins.setArg(3U, Decoration == spv::DecorationIndex ? 1U : 0U);
  }
}

void SwvkSpirvShader::lowerSpecDataBufferToConstants(SpirvCodeBuffer& code) const {
  // Find actual buffer variable to replace
  const auto Entry = dakt::ranges::find_if(m_decorations, [this](const auto& entry) -> bool {
    return entry.second.set
           == m_info.specDataBuffer.getSet()
           && entry.second.binding
           == m_info.specDataBuffer.getBinding();
  });

  if (Entry != m_decorations.end()) {
    SpecDataLowering(Entry->first).run(code);
  }
}

DAKTLIB_END_NAMESPACE_SWVK
