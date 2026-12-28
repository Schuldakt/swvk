/// @file swtor_corpus_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Translates every shader of SWTOR and compares the result with a recorded digest
/// @version 0.1
/// @date 2026-12-25
///
/// The shaders are game data and not part of the repository, see swtor_shader_dump/README.md. The
/// test counts as skipped if they are not there. It takes them from swtor_shader_dump in the source
/// directory, or from the folder that the environment variable SWVK_SHADER_CORPUS names, which must
/// contain "shaders" and "manifest.json". "shaders_trace" has the shaders that the game has in its
/// program and not in that file. They are checked as well if they are there.
///
/// docs/SWTOR_SHADER_CORPUS.md explains what to do if the digest changes.

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/legalize.hxx>
#include <dxbc-spirv/ir/passes/lower_io.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <sha1/sha1.hxx>
#include <support/check.hxx>
#include <util/env.hxx>

#include "spirv_module_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;
using test::SpirvModule;

/// Digest of the file shaders.bin that the shaders come from: "source_sha1" in the manifest
constexpr dakt::string_view kSourceDigest = "40f8cdd5a8962a11ec75c551db5bccb6cb125f33";

/// @brief A folder of shaders and what is recorded about it
struct ShaderSet {
    dakt::string_view folder;
    usize             shaderCount = 0U;
    /// Digests of the names and SPIR-V modules of all shaders
    dakt::string_view strictDigest;
    dakt::string_view fastDigest;
};

/// The shaders of shaders.bin
constexpr ShaderSet kDump  = {.folder       = "shaders",
                              .shaderCount  = 1755U,
                              .strictDigest = "d839d82e4d93ffeb11cc404e9bc54b97f6db9db2",
                              .fastDigest   = "62751f909ab0723a035dbf6f30dc14d0bcd15892"};

/// The shaders of the interface, from an API trace
constexpr ShaderSet kTrace = {.folder       = "shaders_trace",
                              .shaderCount  = 172U,
                              .strictDigest = "577698a0c4a09ed27f17fd44f7810307cf9cc92e",
                              .fastDigest   = "8a918e71d85304cff84364786ba73e64abf5caf1"};

/// Exit code of a test that is skipped, see tests/dxbc-spirv/CMakeLists.txt
constexpr int kSkipCode    = 77;

using Bytes                = dakt::vector<uint8t>;

auto readFile(const dakt::filesystem::path& path) -> Bytes {
  dakt::ifstream file(path, dakt::ios::binary);
  return {dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>()};
}

auto toHex(const Sha1Digest& digest) -> dakt::string {
  constexpr dakt::string_view kDigits   = "0123456789abcdef";
  constexpr uint32t           kHalfByte = 4U;
  constexpr uint32t           kHalfMask = 0xFU;

  dakt::string                result;

  for (const uint8t Byte : digest) {
    result += kDigits[Byte >> kHalfByte];
    result += kDigits[Byte & kHalfMask];
  }

  return result;
}

/// @returns The same type with 32-bit integers in place of booleans, which buffers cannot have
auto makeBufferType(BasicType type) -> BasicType {
  return type.isBoolType() ? BasicType(ScalarType::kU32, type.getVectorSize()) : type;
}

/// @brief Reads a constant or render state from a constant buffer
void rewriteLoad(Builder& builder, SsaDef load, SsaDef buffer) {
  const BasicType Type    = builder.getOp(load).getType().getBaseType(0U);
  const BasicType Stored  = makeBufferType(Type);
  const auto      Address = builder.getOp(load).getOperand(1U).as<SsaDef>();
  const SsaDef    Zero    = builder.makeConstant(0U);

  const SsaDef    Descriptor =
    builder.addBefore(load, Op::makeDescriptorLoad(ir::Type(ScalarType::kCbv), buffer, Zero));
  Op value = Op::makeBufferLoad(
    ir::Type(Stored), Descriptor, Address, static_cast<uint32t>(sizeof(uint32t)));

  if (Type.isBoolType()) {
    const SsaDef Integer = builder.addBefore(load, dakt::move(value));
    value = Op::makeINe(ir::Type(Type), Integer, builder.makeConstantZero(ir::Type(Stored)));
  }

  builder.rewriteOp(load, dakt::move(value));
}

/// @brief Replaces the constants and render states that the front end leaves as inputs
///
/// This is the task of the Direct3D 9 frontend, which spreads them over buffers, push data and
/// specialization constants. Here, each input becomes a constant buffer.
void lowerLegacyInputs(Builder& builder) {
  dakt::vector<SsaDef> inputs;

  for (const Op& op : builder.getDeclarations()) {
    if (op.getOpCode()
        == OpCode::kDclInputBuiltIn
        && op.getOperand(1U).as<BuiltIn>()
        >= BuiltIn::kLegacyAlphaTest) {
      inputs.push_back(op.getDef());
    }
  }

  uint32t bufferIndex = 0U;

  for (const SsaDef Input : inputs) {
    const Type Old        = builder.getOp(Input).getType();
    const auto EntryPoint = builder.getOp(Input).getOperand(0U).as<SsaDef>();
    Type       type;

    for (uint32t i = 0U; i < Old.getStructMemberCount(); i++) {
      type.addStructMember(makeBufferType(Old.getBaseType(i)));
    }

    for (uint32t i = 0U; i < Old.getArrayDimensions(); i++) {
      type.addArrayDimension(Old.getArraySize(i));
    }

    builder.rewriteOp(Input, Op::makeDclCbv(type, EntryPoint, 0U, bufferIndex++, 1U));

    dakt::vector<SsaDef> uses;
    builder.getUses(Input, uses);

    for (const SsaDef Use : uses) {
      if (builder.getOp(Use).getOpCode() == OpCode::kInputLoad) {
        rewriteLoad(builder, Use, Input);
      }
    }
  }
}

/// @returns Options that SWVK uses for Direct3D 9 shaders on current NVIDIA drivers
auto makeCompileOptions() -> CompileOptions {
  constexpr uint32t kStorageBufferAlignment = 16U;

  CompileOptions    options;
  options.arithmeticOptions.lowerDot                      = true;
  options.arithmeticOptions.lowerSinCos                   = false;
  options.arithmeticOptions.lowerMsad                     = true;
  options.arithmeticOptions.lowerUdiv                     = true;
  options.arithmeticOptions.lowerF32toF16                 = true;
  options.arithmeticOptions.lowerConvertFtoI              = true;
  options.arithmeticOptions.lowerGsVertexCountIn          = false;
  options.arithmeticOptions.hasNvUnsignedItoFBug          = false;
  options.min16Options.enableFloat16                      = false;
  options.min16Options.enableInt16                        = false;
  options.resourceOptions.allowSubDwordScratchAndLds      = true;
  options.resourceOptions.flattenLds                      = false;
  options.resourceOptions.flattenScratch                  = false;
  options.resourceOptions.structuredCbv                   = true;
  options.resourceOptions.structuredSrvUav                = true;
  options.bufferOptions.useTypedForRaw                    = false;
  options.bufferOptions.useTypedForStructured             = true;
  options.bufferOptions.useTypedForSparseFeedback         = true;
  options.bufferOptions.useRawForTypedAtomic              = false;
  options.bufferOptions.forceFormatForTypedUavRead        = false;
  options.bufferOptions.minStructureAlignment             = kStorageBufferAlignment;
  options.scalarizeOptions.subDwordVectors                = true;
  options.syncOptions.insertRovLocks                      = true;
  options.syncOptions.insertLdsBarriers                   = false;
  options.syncOptions.insertUavBarriers                   = false;
  options.derivativeOptions.hoistNontrivialDerivativeOps  = true;
  options.derivativeOptions.hoistNontrivialImplicitLodOps = false;
  options.derivativeOptions.hoistDescriptorLoads          = true;
  options.cseOptions.relocateDescriptorLoad               = true;
  options.cseOptions.resolveOverlappingLoads              = true;
  options.descriptorIndexing.optimizeDescriptorIndexing   = true;
  options.bufferIndexing.allowDynamicIndexing             = true;
  return options;
}

/// @brief One shader and what became of it
struct Shader {
    dakt::filesystem::path path;
    bool                   isConverted  = false;
    bool                   isWellFormed = false;
    Sha1Digest             digest       = {};
};

/// @brief Ways to make zero times anything zero
enum class FloatEmulation : uint8t {
  kStrict, ///< With instructions that current drivers optimize
  kFast,   ///< Less exact, for all other drivers
};

/// @brief Translates a shader with the whole chain
void translate(Shader& shader, FloatEmulation floatEmulation) {
  const dakt::string    Name = shader.path.stem().string();
  const Bytes           Code = readFile(shader.path);

  sm3::ConverterOptions options;
  options.name               = Name;
  options.includeDebugNames  = true;
  options.fastFloatEmulation = floatEmulation == FloatEmulation::kFast;

  Builder        builder;
  sm3::Converter converter(util::ByteReader(Code), options);

  if (!converter.convertShader(builder)) {
    return;
  }

  lowerLegacyInputs(builder);
  legalizeIr(builder, makeCompileOptions());

  if (IoMap::getStageForBuilder(builder) == ShaderStage::kPixel) {
    LowerIoPass(builder).resolveUnwrittenPsOutputs();
  }

  const SpirvModule Module(builder);
  Sha1Context       digest;

  for (const uint32t Word : Module.words()) {
    digest.update(dakt::bit_cast<dakt::array<uint8t, sizeof(uint32t)>>(Word));
  }

  shader.isConverted  = true;
  shader.isWellFormed = Module.isWellFormed();
  shader.digest       = digest.finish();
}

auto findShaders(const dakt::filesystem::path& folder) -> dakt::vector<Shader> {
  dakt::vector<Shader> shaders;

  for (const auto& entry : dakt::filesystem::directory_iterator(folder)) {
    const auto Extension = entry.path().extension();

    if (Extension == ".vso" || Extension == ".pso") {
      shaders.push_back({.path = entry.path()});
    }
  }

  dakt::ranges::sort(
    shaders, {}, [](const Shader& shader) -> dakt::string { return shader.path.string(); });
  return shaders;
}

/// @brief Translates all shaders on all processors
void translateAll(dakt::vector<Shader>& shaders, FloatEmulation floatEmulation) {
  dakt::atomic<usize>         next = 0U;
  dakt::vector<dakt::jthread> workers;

  for (uint32t i = 0U; i < dakt::max(1U, dakt::thread::hardware_concurrency()); i++) {
    workers.emplace_back([&shaders, &next, floatEmulation]() -> void {
      for (usize index = next++; index < shaders.size(); index = next++) {
        try {
          translate(shaders[index], floatEmulation);
        } catch (const dakt::exception& error) {
          // The shader counts as not converted
          dakt::cerr << shaders[index].path.filename() << ": " << error.what() << '\n';
        }
      }
    });
  }
}

/// @returns Digest of the source file in the manifest, or an empty string
auto readSourceDigest(const dakt::filesystem::path& manifest) -> dakt::string {
  constexpr dakt::string_view kKey = R"("source_sha1": ")";

  dakt::ifstream              file(manifest);
  dakt::string                line;

  // The key is in one of the first lines, and the file has many megabytes
  for (uint32t i = 0U; i < 4U && dakt::getline(file, line); i++) {
    const usize Start = line.find(kKey);

    if (Start != dakt::string::npos) {
      return line.substr(Start + kKey.size(), 2U * kSha1DigestSize);
    }
  }

  return {};
}

/// @brief Writes the digest of each shader, to find the ones that differ between two versions
void writeDigests(const dakt::string& path, dakt::span<const Shader> shaders) {
  dakt::ofstream file(path);

  for (const Shader& shader : shaders) {
    file << shader.path.filename().string() << ' ' << toHex(shader.digest) << '\n';
  }
}

/// @brief Translates all shaders and compares the digest of the results
void checkTranslation(test::Checker&                checker,
                      const dakt::filesystem::path& root,
                      const ShaderSet&              set,
                      FloatEmulation                floatEmulation) {
  dakt::vector<Shader> shaders = findShaders(root / set.folder);
  translateAll(shaders, floatEmulation);

  const bool              bFast    = floatEmulation == FloatEmulation::kFast;
  const dakt::string_view Mode     = bFast ? "fast" : "strict";
  const dakt::string_view Expected = bFast ? set.fastDigest : set.strictDigest;
  Sha1Context             digest;

  for (const Shader& shader : shaders) {
    const dakt::string Name = shader.path.filename().string();
    checker.check(shader.isConverted, "the shader can be converted: " + Name);
    checker.check(shader.isWellFormed, "the module is well-formed: " + Name);

    for (const char cCharacter : Name) {
      digest.update(dakt::array{dakt::bit_cast<uint8t>(cCharacter)});
    }

    digest.update(shader.digest);
  }

  if (const dakt::string Path = env::getEnvVar("SWVK_SHADER_CORPUS_DIGESTS"); !Path.empty()) {
    const dakt::string Middle = &set == &kTrace ? ".trace." : ".";
    writeDigests(Path + Middle + dakt::string(Mode), shaders);
  }

  const dakt::string Result = toHex(digest.finish());
  dakt::cout
    << set.folder
    << ": "
    << shaders.size()
    << " shaders, "
    << Mode
    << " digest: "
    << Result
    << '\n';

  checker.check(shaders.size() == set.shaderCount, "no shader is missing");
  checker.check(Result == Expected, "the translated shaders have not changed");
}

void run(test::Checker& checker, const dakt::filesystem::path& root) {
  const dakt::string Source = readSourceDigest(root / "manifest.json");
  dakt::cout << "source: " << Source << '\n';
  checker.check(Source == kSourceDigest, "the shaders are the ones of the recorded game version");

  checkTranslation(checker, root, kDump, FloatEmulation::kStrict);

#ifdef NDEBUG
  // Without optimizations, the test takes minutes for one mode
  checkTranslation(checker, root, kDump, FloatEmulation::kFast);
#endif

  if (!dakt::filesystem::is_directory(root / kTrace.folder)) {
    dakt::cout << kTrace.folder << ": skipped, there is no such folder\n";
    return;
  }

  // Few and small, so a debug build has time for both modes
  checkTranslation(checker, root, kTrace, FloatEmulation::kStrict);
  checkTranslation(checker, root, kTrace, FloatEmulation::kFast);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::filesystem::path    root = dakt::swvk::env::getEnvVar("SWVK_SHADER_CORPUS");

    if (root.empty()) {
      root = SWVK_SHADER_CORPUS_DIR;
    }

    if (!dakt::filesystem::is_directory(root / "shaders")) {
      dakt::cout << "SKIPPED: there are no shaders in " << root << '\n';
      return dakt::swvk::dxbc_spv::kSkipCode;
    }

    dakt::swvk::dxbc_spv::run(checker, root);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
