/// @file spirv_module_test.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Builds small shaders for the tests of the SPIR-V back end, and looks at the modules
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_DXBC_SPIRV_SPIRV_MODULE_TEST_HXX
#define SWVK_TESTS_DXBC_SPIRV_SPIRV_MODULE_TEST_HXX

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <string_view>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test {

/// @brief Shader with an entry point and an open block, to which a test adds instructions
struct SpirvShader {
    dxbc_spv::ir::Builder builder;
    dxbc_spv::ir::SsaDef  function;
    dxbc_spv::ir::SsaDef  entryPoint;
    dxbc_spv::ir::SsaDef  label;

    /// @param stage Any stage but the hull shader, which has two functions
    explicit SpirvShader(dxbc_spv::ir::ShaderStage stage) {
      using dxbc_spv::ir::Op;

      function   = builder.add(Op::makeFunction(dxbc_spv::ir::Type()));
      entryPoint = builder.add(Op::makeEntryPoint(function, stage));
      label      = builder.add(Op::makeLabel());
    }

    auto add(const dxbc_spv::ir::Op& op) -> dxbc_spv::ir::SsaDef { return builder.add(op); }

    /// @brief Ends the block and the function
    void finish() {
      builder.add(dxbc_spv::ir::Op::makeReturn());
      builder.add(dxbc_spv::ir::Op::makeFunctionEnd());
    }
};

/// @brief SPIR-V module that the back end emitted
class SpirvModule {
  public:
    using Options                      = dxbc_spv::spirv::SpirvBuilder::Options;

    /// Number of words before the first instruction
    static constexpr usize kHeaderSize = 5U;

    explicit SpirvModule(const dxbc_spv::ir::Builder& builder, const Options& options = {}) {
      dxbc_spv::spirv::BasicResourceMapping mapping;
      build(builder, mapping, options);
    }

    SpirvModule(const dxbc_spv::ir::Builder&      builder,
                dxbc_spv::spirv::ResourceMapping& mapping,
                const Options&                    options = {}) {
      build(builder, mapping, options);
    }

    ~SpirvModule()                                                   = default;

    // The instructions refer to the words
    SpirvModule(const SpirvModule&)                                  = delete;
    SpirvModule(SpirvModule&&)                                       = delete;
    auto               operator=(const SpirvModule&) -> SpirvModule& = delete;
    auto               operator=(SpirvModule&&) -> SpirvModule&      = delete;

    [[nodiscard]] auto words() const -> const dakt::vector<uint32t>& { return m_words; }

    /// @returns All instructions with an opcode, in order
    [[nodiscard]] auto findAll(spv::Op op) const -> dakt::vector<SpirvInstruction> {
      dakt::vector<SpirvInstruction> found;
      dakt::ranges::copy_if(
        m_instructions,
        dakt::back_inserter(found),
        [op](const SpirvInstruction& instruction) -> bool { return instruction.opCode() == op; });
      return found;
    }

    [[nodiscard]] auto count(spv::Op op) const -> usize { return findAll(op).size(); }

    /// @returns The first instruction with an opcode, or one without any words
    [[nodiscard]] auto find(spv::Op op) const -> SpirvInstruction {
      const auto Found = findAll(op);
      return Found.empty() ? SpirvInstruction() : Found.front();
    }

    /// @returns Whether there is an instruction that has these words, starting at an argument
    [[nodiscard]] auto has(spv::Op op, uint32t firstArg, dakt::initializer_list<uint32t> args) const
      -> bool {
      return dakt::ranges::any_of(
        findAll(op), [firstArg, args](const SpirvInstruction& instruction) -> bool {
          uint32t index = firstArg;

          return dakt::ranges::all_of(args, [&instruction, &index](uint32t arg) -> bool {
            return instruction.arg(index++) == arg;
          });
        });
    }

    [[nodiscard]] auto hasCapability(spv::Capability capability) const -> bool {
      return has(spv::OpCapability, 1U, {static_cast<uint32t>(capability)});
    }

    /// @returns Whether an execution mode is set, with these arguments
    [[nodiscard]] auto hasMode(spv::ExecutionMode mode) const -> bool {
      return has(spv::OpExecutionMode, 2U, {static_cast<uint32t>(mode)});
    }

    /// @returns Whether an ID has a decoration
    [[nodiscard]] auto isDecorated(uint32t id, spv::Decoration decoration) const -> bool {
      return has(spv::OpDecorate, 1U, {id, static_cast<uint32t>(decoration)});
    }

    /// @returns Whether the ID has this name
    [[nodiscard]] auto isNamed(uint32t id, dakt::string_view name) const -> bool {
      return dakt::ranges::any_of(findAll(spv::OpName),
                                  [id, name](const SpirvInstruction& instruction) -> bool {
                                    return instruction.arg(1U) == id && instruction.chr(2U) == name;
                                  });
    }

    /// @returns Whether an extension is enabled
    [[nodiscard]] auto hasExtension(dakt::string_view name) const -> bool {
      return dakt::ranges::any_of(findAll(spv::OpExtension),
                                  [name](const SpirvInstruction& instruction) -> bool {
                                    return instruction.chr(1U) == name;
                                  });
    }

    /// @returns ID of the constant with a single word, or 0 if there is none
    [[nodiscard]] auto constantId(uint32t value) const -> uint32t {
      const auto Constants = findAll(spv::OpConstant);
      const auto Iter      = dakt::ranges::find_if(
        Constants, [this, value](const SpirvInstruction& instruction) -> bool {
          return instruction.length()
                 == 4U
                 && instruction.arg(3U)
                 == value
                 && has(spv::OpTypeInt, 1U, {instruction.arg(1U)});
        });

      return Iter != Constants.end() ? Iter->arg(2U) : 0U;
    }

    /// @returns Whether the header is right, the instructions fill the module, and the sections of
    ///          the module start in the order that SPIR-V asks for
    [[nodiscard]] auto isWellFormed() const -> bool {
      constexpr uint32t kVersion = 0x10600U;

      if (m_words.size()
          < kHeaderSize
          || m_words[0U]
          != spv::MagicNumber
          || m_words[1U]
          != kVersion
          || m_words[4U]
          != 0U) {
        return false;
      }

      usize size = kHeaderSize;

      for (const SpirvInstruction& instruction : m_instructions) {
        if (instruction.offset() != size || instruction.length() == 0U) {
          return false;
        }

        size += instruction.length();
      }

      return size
             == m_words.size()
             && count(spv::OpMemoryModel)
             == 1U
             && count(spv::OpEntryPoint)
             == 1U
             && count(spv::OpFunction)
             == count(spv::OpFunctionEnd)
             && find(spv::OpCapability).offset()
             == kHeaderSize
             && find(spv::OpMemoryModel).offset()
             < find(spv::OpEntryPoint).offset()
             && find(spv::OpEntryPoint).offset()
             < find(spv::OpTypeVoid).offset()
             && find(spv::OpTypeVoid).offset()
             < find(spv::OpFunction).offset();
    }

  private:
    dakt::vector<uint32t>          m_words;
    dakt::vector<SpirvInstruction> m_instructions;

    void                           build(const dxbc_spv::ir::Builder&      builder,
                                         dxbc_spv::spirv::ResourceMapping& mapping,
                                         const Options&                    options) {
      dxbc_spv::spirv::SpirvBuilder spirvBuilder(builder, mapping, options);
      spirvBuilder.buildSpirvBinary();
      m_words = spirvBuilder.getSpirvBinary();

      for (SpirvInstructionIterator iter(m_words, 0U); iter != SpirvInstructionIterator(); ++iter) {
        m_instructions.push_back(*iter);
      }
    }
};

/// @brief Runs a test. A test program calls this from main.
/// @param run Function that does the checks
/// @returns Exit code of the program
template <typename Run> auto runSpirvTest(const Run& run) noexcept -> int {
  try {
    Checker checker;
    run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}

} // namespace test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_DXBC_SPIRV_SPIRV_MODULE_TEST_HXX
