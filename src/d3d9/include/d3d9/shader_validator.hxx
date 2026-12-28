/// @file shader_validator.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Validator for shader bytecode that games can ask for
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_SHADER_VALIDATOR_HXX
#define SWVK_D3D9_SHADER_VALIDATOR_HXX

#include <core/config>

#include <span>
#include <string>

#include <com/include.hxx>
#include <com/object.hxx>
#include <d3d9/include.hxx>
#include <dxbc-spirv/sm3/parser.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Errors that the validator reports, with the numbers that Microsoft's runtime uses
enum class D3D9ShaderValidatorMessage : uint16t {
  kBeginOutOfOrder             = 0xEBU,
  kInstructionOutOfOrder       = 0xECU,
  kInstructionEndOfShader      = 0xEDU,
  kInstructionNullArgs         = 0xEEU,
  kBadVersionTokenLength       = 0xEFU,
  kBadVersionTokenType         = 0xF0U,
  kBadEndToken                 = 0xF1U,
  kEndOutOfOrder               = 0xF2U,
  kMissingEndToken             = 0xF3U,
  kBadInputRegisterDeclaration = 0x12CU,
  kBadInputRegister            = 0x167U,
  kBadInstructionLength        = 0x21EU,
};

/// @brief Function of the application that gets the errors
///
/// The message ID is a @ref D3D9ShaderValidatorMessage. It is passed as a @c DWORD, because the
/// application reads all 32 bits.
using D3D9ShaderValidatorCallback = HRESULT(STDMETHODCALLTYPE*)(
  const char* file, UINT line, DWORD unknown, DWORD messageId, const char* message, void* userData);

/// @brief The validator's COM interface
///
/// It is not part of the Windows SDK. The order of the methods is what applications rely on.
class IDirect3DShaderValidator9 : public IUnknown {

  public:
    IDirect3DShaderValidator9(const IDirect3DShaderValidator9&)                          = delete;
    IDirect3DShaderValidator9(IDirect3DShaderValidator9&&)                               = delete;
    auto operator=(const IDirect3DShaderValidator9&) -> IDirect3DShaderValidator9&       = delete;
    auto operator=(IDirect3DShaderValidator9&&) -> IDirect3DShaderValidator9&            = delete;

    /// @brief Starts the validation of a shader
    /// @param callback Gets the errors, may be null
    /// @param userData Passed on to the callback
    /// @param unknown Not used
    virtual auto STDMETHODCALLTYPE begin(D3D9ShaderValidatorCallback callback,
                                         void*                       userData,
                                         DWORD                       unknown) -> HRESULT = 0;

    /// @brief Validates the next instruction. The first one is the version token, and the last one
    ///        the end token.
    /// @param file Name of the source file, may be null. Passed on to the callback.
    /// @param line Line in the source file. Passed on to the callback.
    /// @param tokens The instruction
    /// @param tokenCount Number of tokens of the instruction
    virtual auto STDMETHODCALLTYPE instruction(const char*  file,
                                               UINT         line,
                                               const DWORD* tokens,
                                               DWORD        tokenCount) -> HRESULT       = 0;

    /// @brief Ends the validation of a shader. The next one can begin if there was no error.
    virtual auto STDMETHODCALLTYPE end() -> HRESULT                                      = 0;

  protected:
    // Not virtual, since that would add an entry to the table of methods
    IDirect3DShaderValidator9()  = default;
    ~IDirect3DShaderValidator9() = default;
};

/// @brief Implements the validator
///
/// Checks little more than what the Direct3D runtime needs to parse the shader. After an error,
/// the object cannot be used anymore.
class D3D9ShaderValidator final : public ComObjectClamp<IDirect3DShaderValidator9> {

  public:
    /// @brief Returns this object for any interface, since the one of the validator has no known ID
    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    auto STDMETHODCALLTYPE begin(D3D9ShaderValidatorCallback callback,
                                 void*                       userData,
                                 DWORD                       unknown) -> HRESULT override;

    auto STDMETHODCALLTYPE instruction(const char*  file,
                                       UINT         line,
                                       const DWORD* tokens,
                                       DWORD        tokenCount) -> HRESULT override;

    auto STDMETHODCALLTYPE end() -> HRESULT override;

  private:
    enum class State : uint8t {
      kBegin,
      kValidatingHeader,
      kValidatingInstructions,
      kEndOfShader,
      kError,
    };

    /// @brief What the application passed for an instruction
    struct Source {
        const char*             file = nullptr;
        UINT                    line = 0U;
        dakt::span<const DWORD> tokens;
    };

    dxbc_spv::sm3::ShaderInfo   m_header;
    State                       m_state     = State::kBegin;
    D3D9ShaderValidatorCallback m_callback  = nullptr;
    void*                       m_user_data = nullptr;

    [[nodiscard]] auto          validateHeader(const Source& source) -> HRESULT;
    [[nodiscard]] auto          validateInstruction(const Source& source) -> HRESULT;
    [[nodiscard]] auto          validateEndToken(const Source& source) -> HRESULT;

    /// @brief Checks the index of every input register that an instruction uses
    [[nodiscard]] auto validateInputs(const Source& source, const dxbc_spv::sm3::Instruction& op)
      -> HRESULT;

    /// @brief Passes an error to the application, and rejects everything that follows
    /// @returns @c E_FAIL
    [[nodiscard]] auto reportError(const Source&              source,
                                   DWORD                      unknown,
                                   D3D9ShaderValidatorMessage messageId,
                                   const dakt::string&        message) -> HRESULT;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SHADER_VALIDATOR_HXX
