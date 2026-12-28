/// @file shader_validator.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Validator for shader bytecode that games can ask for
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <format>
#include <limits>
#include <span>
#include <string>
#include <utility>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_validator.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

namespace sm3                     = dxbc_spv::sm3;

// Values of the callback's unknown parameter. Microsoft's runtime passes the same ones.
constexpr DWORD kInstructionError = 0x2U;
constexpr DWORD kTokenError       = 0x6U;

/// Number of input registers of a pixel shader 3.0
constexpr uint32t kMaxInputsPs    = 10U;

auto              makeReader(dakt::span<const DWORD> tokens) -> dxbc_spv::util::ByteReader {
  const void* pData = tokens.data();
  return dxbc_spv::util::ByteReader({static_cast<const uint8t*>(pData), tokens.size_bytes()});
}

auto isBadInput(const sm3::Operand& operand) -> bool {
  return operand.getRegisterType()
         == sm3::RegisterType::kInput
         && operand.getIndex()
         >= kMaxInputsPs;
}

/// @brief Writes the instruction that caused an error to the log
void logTokens(dakt::span<const DWORD> tokens) {
  if (Logger::logLevel() > LogLevel::kDebug || tokens.empty()) {
    return;
  }

  dakt::string text;

  for (const DWORD dwToken : tokens) {
    text += dakt::format("{}{:08x}", text.empty() ? " [" : ",", dwToken);
  }

  Logger::debug(text + "]");
}

} // namespace

auto STDMETHODCALLTYPE D3D9ShaderValidator::QueryInterface(REFIID /*riid*/, void** ppvObject)
  -> HRESULT {
  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject = ref(this);
  return S_OK;
}

auto STDMETHODCALLTYPE D3D9ShaderValidator::begin(D3D9ShaderValidatorCallback callback,
                                                  void*                       userData,
                                                  DWORD /*unknown*/) -> HRESULT {
  if (m_state != State::kBegin) [[unlikely]] {
    constexpr UINT kNoLine = dakt::numeric_limits<UINT>::max();

    return reportError(
      {.file = nullptr, .line = kNoLine, .tokens = {}},
      0U,
      D3D9ShaderValidatorMessage::kBeginOutOfOrder,
      "IDirect3DShaderValidator9::Begin called out of order. ::End must be called first.");
  }

  m_callback  = callback;
  m_user_data = userData;
  m_state     = State::kValidatingHeader;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9ShaderValidator::instruction(const char*  file,
                                                        UINT         line,
                                                        const DWORD* tokens,
                                                        DWORD        tokenCount) -> HRESULT {
  if (tokens == nullptr || tokenCount == 0U) [[unlikely]] {
    return reportError(
      {.file = file, .line = line, .tokens = {}},
      0U,
      D3D9ShaderValidatorMessage::kInstructionNullArgs,
      "IDirect3DShaderValidator9::Instruction called with NULL == pdwInst or 0 == cdw.");
  }

  const Source Arguments = {
   .file = file, .line = line, .tokens = {tokens, tokenCount}
  };

  switch (m_state) {
    case State::kBegin:
      return reportError(Arguments,
                         0U,
                         D3D9ShaderValidatorMessage::kInstructionOutOfOrder,
                         "IDirect3DShaderValidator9::Instruction called out of order. ::Begin must "
                         "be called first.");

    case State::kEndOfShader:
      return reportError(Arguments,
                         0U,
                         D3D9ShaderValidatorMessage::kInstructionEndOfShader,
                         "IDirect3DShaderValidator9::Instruction called out of order. After end "
                         "token there should be no more instructions. Call ::End next.");

    case State::kValidatingHeader      : return validateHeader(Arguments);
    case State::kValidatingInstructions: return validateInstruction(Arguments);
    case State::kError                 : break;
  }

  return E_FAIL;
}

auto STDMETHODCALLTYPE D3D9ShaderValidator::end() -> HRESULT {
  switch (m_state) {
    case State::kError: return E_FAIL;

    case State::kBegin:
      return reportError({},
                         0U,
                         D3D9ShaderValidatorMessage::kEndOutOfOrder,
                         "IDirect3DShaderValidator9::End called out of order. Call to ::Begin, "
                         "followed by calls to ::Instruction must occur first.");

    case State::kValidatingHeader:
    case State::kValidatingInstructions:
      return reportError({},
                         0U,
                         D3D9ShaderValidatorMessage::kMissingEndToken,
                         "IDirect3DShaderValidator9::End: Shader missing end token.");

    case State::kEndOfShader: break;
  }

  m_state     = State::kBegin;
  m_header    = {};
  m_callback  = nullptr;
  m_user_data = nullptr;

  return D3D_OK;
}

auto D3D9ShaderValidator::validateHeader(const Source& source) -> HRESULT {
  if (source.tokens.size() != 1U) [[unlikely]] {
    return reportError(source,
                       kTokenError,
                       D3D9ShaderValidatorMessage::kBadVersionTokenLength,
                       "IDirect3DShaderValidator9::Instruction: Bad version token. DWORD count > 1 "
                       "given. Expected DWORD count to be 1 for version token.");
  }

  dxbc_spv::util::ByteReader reader = makeReader(source.tokens);
  m_header                          = sm3::ShaderInfo(reader);

  if (!m_header) [[unlikely]] {
    return reportError(source,
                       kTokenError,
                       D3D9ShaderValidatorMessage::kBadVersionTokenType,
                       "IDirect3DShaderValidator9::Instruction: Bad version token. It indicates "
                       "neither a pixel shader nor a vertex shader.");
  }

  m_state = State::kValidatingInstructions;

  Logger::debug(str::format("IDirect3DShaderValidator9::Instruction: Validating ",
                            m_header.getType(),
                            " version ",
                            m_header.getVersion().major,
                            ".",
                            m_header.getVersion().minor));

  return D3D_OK;
}

auto D3D9ShaderValidator::validateInstruction(const Source& source) -> HRESULT {
  dxbc_spv::util::ByteReader reader = makeReader(source.tokens);
  const sm3::Instruction     Op(reader, m_header);

  if (!Op) {
    return reportError(source,
                       kInstructionError,
                       D3D9ShaderValidatorMessage::kMissingEndToken,
                       "IDirect3DShaderValidator9::Instruction: Failed to parse instruction.");
  }

  if (Op.getOpCode() == sm3::OpCode::kEnd) {
    return validateEndToken(source);
  }

  // The Void relies on validating that there are at most 10 PS inputs
  constexpr uint32t kPsVersion = 3U;

  if (m_header.getType() == sm3::ShaderType::kPixel && m_header.getVersion().major == kPsVersion) {
    return validateInputs(source, Op);
  }

  return D3D_OK;
}

auto D3D9ShaderValidator::validateInputs(const Source& source, const sm3::Instruction& op)
  -> HRESULT {
  // The register of a declaration is a destination operand
  if (op.hasDcl() && isBadInput(op.getDst())) {
    return reportError(source,
                       kInstructionError,
                       D3D9ShaderValidatorMessage::kBadInputRegisterDeclaration,
                       str::format("IDirect3DShaderValidator9::Instruction: PS input registers "
                                   "index #",
                                   op.getDst().getIndex(),
                                   " not valid for declaration."));
  }

  // Comments and definitions have no source operands
  for (uint32t i = 0U; i < op.getSrcCount(); i++) {
    if (isBadInput(op.getSrc(i))) {
      return reportError(source,
                         kInstructionError,
                         D3D9ShaderValidatorMessage::kBadInputRegister,
                         str::format("IDirect3DShaderValidator9::Instruction: PS input registers "
                                     "index #",
                                     op.getSrc(i).getIndex(),
                                     " not valid for source operand #",
                                     i,
                                     "."));
    }
  }

  return D3D_OK;
}

auto D3D9ShaderValidator::validateEndToken(const Source& source) -> HRESULT {
  if (source.tokens.size() != 1U) [[unlikely]] {
    return reportError(source,
                       kTokenError,
                       D3D9ShaderValidatorMessage::kBadEndToken,
                       "IDirect3DShaderValidator9::Instruction: Bad end token. DWORD count > 1 "
                       "given. Expected DWORD count to be 1 for end token.");
  }

  m_state = State::kEndOfShader;
  return D3D_OK;
}

auto D3D9ShaderValidator::reportError(const Source&              source,
                                      DWORD                      unknown,
                                      D3D9ShaderValidatorMessage messageId,
                                      const dakt::string&        message) -> HRESULT {
  if (m_callback != nullptr) {
    m_callback(source.file,
               source.line,
               unknown,
               dakt::to_underlying(messageId),
               message.c_str(),
               m_user_data);
  }

  // TODO: Consider switching this to debug, once we're
  // confident the implementation doesn't cause any issues
  Logger::warn(message);
  logTokens(source.tokens);

  m_state = State::kError;
  return E_FAIL;
}

DAKTLIB_END_NAMESPACE_SWVK
