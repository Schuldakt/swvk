/// @file shader_validator_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks which shaders the validator accepts and which errors it reports
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_validator.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace sm3 = dxbc_spv::sm3;

using sm3::OpCode;
using sm3::RegisterType;
using sm3::ShaderType;
using sm3::test::makeDst;
using sm3::test::makeSemantic;
using sm3::test::makeSrc;
using Tokens                      = dakt::vector<DWORD>;

constexpr UINT  kLine             = 42U;
constexpr UINT  kNoLine           = 0xFFFF'FFFFU;
constexpr DWORD kVersionMajor3    = 3U;
/// Values of the callback's unknown parameter
constexpr DWORD kInstructionError = 2U;
constexpr DWORD kTokenError       = 6U;
/// First input register that a pixel shader 3.0 does not have
constexpr uint32t kBadInput       = 10U;

/// @brief An error that the validator has reported
struct Report {
    const char*  file      = nullptr;
    UINT         line      = 0U;
    DWORD        unknown   = 0U;
    DWORD        messageId = 0U;
    dakt::string message;
};

auto STDMETHODCALLTYPE record(
  const char* file, UINT line, DWORD unknown, DWORD messageId, const char* message, void* userData)
  -> HRESULT {
  static_cast<dakt::vector<Report>*>(userData)->push_back(
    {.file = file, .line = line, .unknown = unknown, .messageId = messageId, .message = message});
  // The result is ignored
  return D3D_OK;
}

auto versionToken(ShaderType type, uint32t major, uint32t minor) -> DWORD {
  namespace token = sm3::token;

  uint32t version = token::kVersionMarker.set(0U, token::kVersionMarkerValue);
  version         = token::kShaderType.set(version, type == ShaderType::kPixel ? 1U : 0U);
  return token::kMinorVersion.set(token::kMajorVersion.set(version, major), minor);
}

/// @returns An instruction of shader model 2 or 3, which store the length
auto makeInstruction(OpCode opCode, dakt::initializer_list<uint32t> operands) -> Tokens {
  Tokens result = {
   sm3::token::kOpLength.set(sm3::test::makeOp(opCode), static_cast<uint32t>(operands.size())),
  };
  result.insert(result.end(), operands.begin(), operands.end());
  return result;
}

/// @brief A validator with everything it has reported
class Session {

  public:
    auto begin() -> HRESULT { return m_validator->begin(&record, &m_reports, 0U); }

    auto add(dakt::span<const DWORD> tokens) -> HRESULT {
      return m_validator->instruction(
        kFile, kLine, tokens.data(), static_cast<DWORD>(tokens.size()));
    }

    auto addToken(DWORD token) -> HRESULT { return add(dakt::span(&token, 1U)); }

    /// @brief Begins a shader and passes the version token
    auto start(ShaderType type, uint32t major, uint32t minor) -> bool {
      return begin() == D3D_OK && addToken(versionToken(type, major, minor)) == D3D_OK;
    }

    auto               addEndToken() -> HRESULT { return addToken(kEndToken); }

    auto               end() -> HRESULT { return m_validator->end(); }

    [[nodiscard]] auto validator() const -> D3D9ShaderValidator& { return *m_validator.ptr(); }

    [[nodiscard]] auto reports() const -> const dakt::vector<Report>& { return m_reports; }

    /// @returns Whether there is exactly one report, for the instruction that was added last
    [[nodiscard]] auto hasReport(D3D9ShaderValidatorMessage messageId,
                                 DWORD                      unknown,
                                 dakt::string_view          message) const -> bool {
      return hasReport(messageId, unknown, message, kFile, kLine);
    }

    [[nodiscard]] auto hasReport(D3D9ShaderValidatorMessage messageId,
                                 DWORD                      unknown,
                                 dakt::string_view          message,
                                 const char*                file,
                                 UINT                       line) const -> bool {
      return m_reports.size()
             == 1U
             && m_reports.front().messageId
             == static_cast<DWORD>(messageId)
             && m_reports.front().unknown
             == unknown
             && m_reports.front().message
             == message
             && m_reports.front().file
             == file
             && m_reports.front().line
             == line;
    }

    static constexpr DWORD kEndToken = 0xFFFFU;

  private:
    static constexpr const char* kFile       = "shader.vsh";

    Com<D3D9ShaderValidator>     m_validator = makeCom<D3D9ShaderValidator>();
    dakt::vector<Report>         m_reports;
};

void checkVersions(test::Checker& checker) {
  constexpr uint32t kMaxVersion = 5U;

  for (const ShaderType Type : {ShaderType::kVertex, ShaderType::kPixel}) {
    for (uint32t major = 0U; major <= kMaxVersion; major++) {
      for (uint32t minor = 0U; minor <= kMaxVersion; minor++) {
        const uint32t MaxMinor1 = Type == ShaderType::kPixel ? 4U : 1U;
        const bool    bValid    = (major == 1U && minor <= MaxMinor1)
                                  || major
                                  == 2U
                                  || (major == kVersionMajor3 && minor == 0U);

        Session       session;
        checker.check(session.start(Type, major, minor) == bValid, "shader model");
        checker.check(bValid ? session.reports().empty()
                             : session.hasReport(
                                 D3D9ShaderValidatorMessage::kBadVersionTokenType,
                                 kTokenError,
                                 "IDirect3DShaderValidator9::Instruction: Bad version token. It "
                                 "indicates neither a pixel shader nor a vertex shader."),
                      "report for the version token");

        // The end token has the same format in every shader model
        checker.check((session.addEndToken() == D3D_OK) == bValid, "end token");
        checker.check((session.end() == D3D_OK) == bValid, "end of the shader");
      }
    }
  }
}

void checkTokenLengths(test::Checker& checker) {
  Session      version;
  const Tokens TwoTokens = {versionToken(ShaderType::kPixel, 2U, 0U), Session::kEndToken};
  checker.check(version.begin()
                  == D3D_OK
                  && version.add(TwoTokens)
                  == E_FAIL
                  && version.hasReport(D3D9ShaderValidatorMessage::kBadVersionTokenLength,
                                       kTokenError,
                                       "IDirect3DShaderValidator9::Instruction: Bad version token. "
                                       "DWORD count > 1 given. Expected DWORD count to be 1 for "
                                       "version token."),
                "version token with something after it");

  Session      end;
  const Tokens TwoEnds = {Session::kEndToken, Session::kEndToken};
  checker.check(end.start(ShaderType::kPixel, 2U, 0U)
                  && end.add(TwoEnds)
                  == E_FAIL
                  && end.hasReport(D3D9ShaderValidatorMessage::kBadEndToken,
                                   kTokenError,
                                   "IDirect3DShaderValidator9::Instruction: Bad end token. DWORD "
                                   "count > 1 given. Expected DWORD count to be 1 for end token."),
                "end token with something after it");
}

void checkOrder(test::Checker& checker) {
  Session begin;
  checker.check(begin.begin()
                  == D3D_OK
                  && begin.begin()
                  == E_FAIL
                  && begin.hasReport(D3D9ShaderValidatorMessage::kBeginOutOfOrder,
                                     0U,
                                     "IDirect3DShaderValidator9::Begin called out of order. ::End "
                                     "must be called first.",
                                     nullptr,
                                     kNoLine),
                "two begins");

  // Without begin(), there is no callback yet
  Session instruction;
  checker.check(instruction.addEndToken() == E_FAIL && instruction.reports().empty(),
                "instruction before begin");
  checker.check(instruction.begin() == E_FAIL && instruction.end() == E_FAIL,
                "the validator does not recover from an error");

  Session end;
  checker.check(end.end() == E_FAIL && end.reports().empty(), "end before begin");

  constexpr dakt::string_view kMissingEnd =
    "IDirect3DShaderValidator9::End: Shader missing end token.";

  Session header;
  checker.check(header.begin()
                  == D3D_OK
                  && header.end()
                  == E_FAIL
                  && header.hasReport(
                    D3D9ShaderValidatorMessage::kMissingEndToken, 0U, kMissingEnd, nullptr, 0U),
                "empty shader");

  Session missing;
  checker.check(missing.start(ShaderType::kVertex, 2U, 0U)
                  && missing.end()
                  == E_FAIL
                  && missing.hasReport(
                    D3D9ShaderValidatorMessage::kMissingEndToken, 0U, kMissingEnd, nullptr, 0U),
                "no end token");

  Session after;
  checker.check(after.start(ShaderType::kVertex, 2U, 0U)
                  && after.addEndToken()
                  == D3D_OK
                  && after.addEndToken()
                  == E_FAIL
                  && after.hasReport(D3D9ShaderValidatorMessage::kInstructionEndOfShader,
                                     0U,
                                     "IDirect3DShaderValidator9::Instruction called out of order. "
                                     "After end token there should be no more instructions. Call "
                                     "::End next."),
                "instruction after the end token");
  checker.check(
    after.addEndToken() == E_FAIL && after.end() == E_FAIL && after.reports().size() == 1U,
    "an error is reported once");
}

void checkArguments(test::Checker& checker) {
  constexpr dakt::string_view kMessage =
    "IDirect3DShaderValidator9::Instruction called with NULL == pdwInst or 0 == cdw.";

  Session null;
  checker.check(null.begin()
                  == D3D_OK
                  && null.validator().instruction(nullptr, kLine, nullptr, 1U)
                  == E_FAIL
                  && null.hasReport(
                    D3D9ShaderValidatorMessage::kInstructionNullArgs, 0U, kMessage, nullptr, kLine),
                "no tokens");

  Session     empty;
  const DWORD dwToken = Session::kEndToken;
  checker.check(empty.begin()
                  == D3D_OK
                  && empty.validator().instruction(nullptr, kLine, &dwToken, 0U)
                  == E_FAIL
                  && empty.hasReport(
                    D3D9ShaderValidatorMessage::kInstructionNullArgs, 0U, kMessage, nullptr, kLine),
                "zero tokens");

  // The callback is optional
  const Com<D3D9ShaderValidator> Validator = makeCom<D3D9ShaderValidator>();
  checker.check(Validator->begin(nullptr, nullptr, 0U)
                  == D3D_OK
                  && Validator->instruction(nullptr, 0U, nullptr, 0U)
                  == E_FAIL,
                "error without a callback");

  void* pObject = nullptr;
  checker.check(Validator->QueryInterface(__uuidof(IUnknown), nullptr) == E_POINTER,
                "query without a pointer");
  checker.check(Validator->QueryInterface(__uuidof(IDirect3D9), &pObject)
                  == S_OK
                  && pObject
                  == static_cast<IDirect3DShaderValidator9*>(Validator.ptr()),
                "every interface is the validator");
  Validator->Release();
}

void checkInstructions(test::Checker& checker) {
  const Tokens Move = makeInstruction(
    OpCode::kMov, {makeDst(RegisterType::kTemp, 0U), makeSrc(RegisterType::kConst, 1U)});

  Session valid;
  checker.check(valid.start(ShaderType::kVertex, 2U, 0U)
                  && valid.add(Move)
                  == D3D_OK
                  && valid.addEndToken()
                  == D3D_OK
                  && valid.end()
                  == D3D_OK,
                "valid shader");
  checker.check(valid.start(ShaderType::kPixel, kVersionMajor3, 0U)
                  && valid.addEndToken()
                  == D3D_OK
                  && valid.end()
                  == D3D_OK
                  && valid.reports().empty(),
                "a second shader with the same validator");

  constexpr dakt::string_view kParseError =
    "IDirect3DShaderValidator9::Instruction: Failed to parse instruction.";

  Session truncated;
  checker.check(truncated.start(ShaderType::kVertex, 2U, 0U)
                  && truncated.add(dakt::span(Move).first(2U))
                  == E_FAIL
                  && truncated.hasReport(
                    D3D9ShaderValidatorMessage::kMissingEndToken, kInstructionError, kParseError),
                "instruction without its last operand");

  Session operand;
  checker.check(
    operand.start(ShaderType::kVertex, 2U, 0U)
      && operand.add(makeInstruction(OpCode::kMov, {makeDst(RegisterType::kTemp, 0U), 0U}))
      == E_FAIL
      && operand.hasReport(
        D3D9ShaderValidatorMessage::kMissingEndToken, kInstructionError, kParseError),
    "operand that is not a register");
}

/// @returns Whether an instruction is valid in a shader
auto isValid(ShaderType type, uint32t major, const Tokens& tokens) -> bool {
  Session session;
  return session.start(type, major, 0U) && session.add(tokens) == D3D_OK;
}

void checkInputs(test::Checker& checker) {
  const auto Move = [](uint32t index) -> Tokens {
    return makeInstruction(
      OpCode::kMov, {makeDst(RegisterType::kTemp, 0U), makeSrc(RegisterType::kInput, index)});
  };
  const auto Declare = [](RegisterType type, uint32t index) -> Tokens {
    return makeInstruction(OpCode::kDcl,
                           {makeSemantic(sm3::SemanticUsage::kTexCoord, 0U), makeDst(type, index)});
  };

  constexpr uint32t kLastInput = kBadInput - 1U;

  checker.check(
    isValid(ShaderType::kPixel, kVersionMajor3, Move(kLastInput))
      && isValid(ShaderType::kPixel, kVersionMajor3, Declare(RegisterType::kInput, kLastInput)),
    "last input of a pixel shader");
  checker.check(
    isValid(ShaderType::kPixel, 2U, Move(kBadInput))
      && isValid(ShaderType::kVertex, kVersionMajor3, Move(kBadInput))
      && isValid(ShaderType::kVertex, kVersionMajor3, Declare(RegisterType::kInput, kBadInput)),
    "other shader models are not checked");
  checker.check(
    isValid(ShaderType::kPixel, kVersionMajor3, Declare(RegisterType::kSampler, kBadInput)),
    "samplers are not inputs");

  Session source;
  checker.check(source.start(ShaderType::kPixel, kVersionMajor3, 0U)
                  && source.add(makeInstruction(OpCode::kAdd,
                                                {makeDst(RegisterType::kTemp, 0U),
                                                 makeSrc(RegisterType::kTemp, kBadInput),
                                                 makeSrc(RegisterType::kInput, kBadInput)}))
                  == E_FAIL
                  && source.hasReport(D3D9ShaderValidatorMessage::kBadInputRegister,
                                      kInstructionError,
                                      "IDirect3DShaderValidator9::Instruction: PS input registers "
                                      "index #10 not valid for source operand #1."),
                "input that does not exist");

  Session declaration;
  checker.check(declaration.start(ShaderType::kPixel, kVersionMajor3, 0U)
                  && declaration.add(Declare(RegisterType::kInput, kBadInput))
                  == E_FAIL
                  && declaration.hasReport(
                    D3D9ShaderValidatorMessage::kBadInputRegisterDeclaration,
                    kInstructionError,
                    "IDirect3DShaderValidator9::Instruction: PS input registers index #10 not "
                    "valid for declaration."),
                "declaration of an input that does not exist");
}

auto run() -> int {
  test::Checker checker;

  checkVersions(checker);
  checkTokenLengths(checker);
  checkOrder(checker);
  checkArguments(checker);
  checkInstructions(checker);
  checkInputs(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
