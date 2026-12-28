/// @file shader_cache_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the shader cache with good, damaged and foreign files, and with many threads
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_shader_ir.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_cache.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <util/file.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fs = dakt::filesystem;

using test::shader_ir::ConverterState;
using test::shader_ir::makeCreateInfo;
using test::shader_ir::makeOldPixelShader;
using test::shader_ir::makePixelShader;
using test::shader_ir::makeShader;
using test::shader_ir::makeVertexShader;

using Bytes                    = dakt::vector<char>;

/// Number of shaders that the cache writes together
constexpr uint32t kBatchSize   = 32U;

/// Size of the magic number and the format version
constexpr usize kVersionOffset = 8U;

/// What an entry of the look-up table has after the name and the options
constexpr usize kLocationSize  = 24U;

/// @brief A folder for the cache files, which goes away with the object
class CacheFolder {

  public:
    CacheFolder()
        : m_path(fs::current_path()
                 / str::format("shader_cache_test_", ::GetCurrentProcessId())
                 / "nested") {
      clear();
      ::SetEnvironmentVariableA("SWVK_SHADER_CACHE_PATH", m_path.string().c_str());
    }

    ~CacheFolder() {
      try {
        ::SetEnvironmentVariableA("SWVK_SHADER_CACHE_PATH", nullptr);
        clear();
      } catch (...) {
        dakt::terminate();
      }
    }

    CacheFolder(const CacheFolder&)                    = delete;
    CacheFolder(CacheFolder&&)                         = delete;
    auto operator=(const CacheFolder&) -> CacheFolder& = delete;
    auto operator=(CacheFolder&&) -> CacheFolder&      = delete;

    void clear() const {
      dakt::error_code error;
      fs::remove_all(m_path.parent_path(), error);
    }

    [[nodiscard]] auto lut() const -> fs::path {
      return m_path / SwvkShaderCache::getDefaultFilePaths().lutFile;
    }

    [[nodiscard]] auto bin() const -> fs::path {
      return m_path / SwvkShaderCache::getDefaultFilePaths().binFile;
    }

  private:
    fs::path m_path;
};

auto readFile(const fs::path& path) -> Bytes {
  dakt::ifstream file(path, dakt::ios_base::binary);
  return {dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>()};
}

void writeFile(const fs::path& path, dakt::span<const char> data) {
  dakt::ofstream file(path, dakt::ios_base::binary | dakt::ios_base::trunc);
  file.write(data.data(), static_cast<dakt::streamsize>(data.size()));
}

void flipBits(Bytes& data, usize index) {
  constexpr char kBits = 0x55;
  data.at(index)       = static_cast<char>(data.at(index) ^ kBits);
}

/// @brief Looks for a shader in a cache that is closed again
auto lookup(const dakt::string& name, const SwvkIrShaderCreateInfo& info = makeCreateInfo())
  -> Rc<SwvkIrShader> {
  return SwvkShaderCache::getInstance()->lookupShader(name, info);
}

/// @brief Writes the two shaders that most tests use
void fillCache() {
  const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();
  Cache->addShader(makeShader(makeVertexShader(), "vs"));
  Cache->addShader(makeShader(makePixelShader(), "ps"));
}

auto getCode(SwvkIrShader& shader) -> dakt::vector<uint32t> {
  const SpirvCodeBuffer Code = shader.getCode(nullptr, nullptr);
  const dakt::span      Words(Code.data(), Code.dwords());
  return {Words.begin(), Words.end()};
}

auto isEqual(const SwvkShaderIo& a, const SwvkShaderIo& b) -> bool {
  bool equal = a.getVarCount() == b.getVarCount();

  for (uint32t i = 0U; equal && i < a.getVarCount(); i++) {
    equal = a.getVar(i).eq(b.getVar(i));
  }

  return equal;
}

auto isEqual(const SwvkShaderMetadata& a, const SwvkShaderMetadata& b) -> bool {
  return a.stage
         == b.stage
         && a.flags
         == b.flags
         && a.specConstantMask
         == b.specConstantMask
         && isEqual(a.inputs, b.inputs)
         && isEqual(a.outputs, b.outputs)
         && a.inputTopology
         == b.inputTopology
         && a.outputTopology
         == b.outputTopology
         && a.flatShadingInputs
         == b.flatShadingInputs
         && a.patchVertexCount
         == b.patchVertexCount;
}

auto isEqual(const SwvkPipelineLayoutBuilder& a, const SwvkPipelineLayoutBuilder& b) -> bool {
  bool equal =
    a.getStageMask()
    == b.getStageMask()
    && a.getPushDataMask()
    == b.getPushDataMask()
    && a.getSamplerHeapBindingCount()
    == b.getSamplerHeapBindingCount()
    && a.getSpecDataBindingCount()
    == b.getSpecDataBindingCount()
    && dakt::ranges::equal(dakt::as_bytes(a.getBindings()), dakt::as_bytes(b.getBindings()));

  for (uint32t i = 0U; i < SwvkPushDataBlock::kMaxBlockCount; i++) {
    equal = equal && a.getPushDataBlock(i).eq(b.getPushDataBlock(i));
  }

  for (uint32t i = 0U; equal && i < a.getSamplerHeapBindingCount(); i++) {
    equal = a.getSamplerHeapBinding(i).eq(b.getSamplerHeapBinding(i));
  }

  for (uint32t i = 0U; equal && i < a.getSpecDataBindingCount(); i++) {
    equal = a.getSpecDataBinding(i).eq(b.getSpecDataBinding(i));
  }

  return equal;
}

void checkPaths(test::Checker& checker) {
  dakt::string localData(MAX_PATH, '\0');
  localData.resize(::GetEnvironmentVariableA(
    "LOCALAPPDATA", localData.data(), static_cast<DWORD>(localData.size())));

  {
    const CacheFolder Folder;
    const auto        Paths = SwvkShaderCache::getDefaultFilePaths();
    checker.check(fs::path(Paths.directory).filename() == "nested", "folder from the environment");
    checker.check(Paths.lutFile.ends_with(".swvk.lut") && Paths.binFile.ends_with(".swvk.bin"),
                  "file names");
  }

  ::SetEnvironmentVariableA("LOCALAPPDATA", "C:\\data");
  checker.check(SwvkShaderCache::getDefaultFilePaths().directory == "C:\\data\\swvk",
                "default folder");

  ::SetEnvironmentVariableA("LOCALAPPDATA", nullptr);
  checker.check(SwvkShaderCache::getDefaultFilePaths().directory.empty(), "no folder");

  // Everything still works, but nothing is stored
  fillCache();
  checker.check(lookup("vs") == nullptr, "cache without files");

  ::SetEnvironmentVariableA("LOCALAPPDATA", localData.c_str());
}

void checkRoundTrip(test::Checker& checker) {
  const CacheFolder Folder;

  checker.check(lookup("vs") == nullptr, "nothing is there at first");
  fillCache();

  SwvkIrShaderCreateInfo info = makeCreateInfo();
  info.options.flags.set(SwvkShaderCompileFlag::kSemanticIo,
                         SwvkShaderCompileFlag::kLowerInBoundsCbvToBda);
  info.options.maxUniformBufferCount = 3;
  info.flatShadingInputs             = 1U;
  SwvkShaderCache::getInstance()->addShader(makeShader(makeOldPixelShader(), "old", info));

  const auto OldPs = makeShader(makeOldPixelShader(), "old", info);

  for (const auto& expected :
       {makeShader(makeVertexShader(), "vs"), makeShader(makePixelShader(), "ps"), OldPs}) {
    const auto Shader = lookup(expected->debugName(), expected->getShaderCreateInfo());

    if (Shader == nullptr) {
      checker.check(false, "shader is found");
      continue;
    }

    checker.check(Shader->debugName() == expected->debugName(), "name");
    checker.check(Shader->getShaderCreateInfo().eq(expected->getShaderCreateInfo()), "options");
    checker.check(isEqual(Shader->getShaderMetadata(), expected->getShaderMetadata()), "metadata");
    checker.check(isEqual(Shader->getLayout(), expected->getLayout()), "layout");
    checker.check(dakt::ranges::equal(Shader->getSerializedIr(), expected->getSerializedIr()),
                  "IR");
    checker.check(getCode(*Shader) == getCode(*expected), "code");
  }

  checker.check(lookup("other") == nullptr, "other name");
  checker.check(lookup("vs", info) == nullptr, "other options");

  info.flatShadingInputs = 0U;
  checker.check(lookup("old", info) == nullptr, "other inputs for flat shading");

  // Shaders that are in the cache do not get there again
  const usize Size = readFile(Folder.bin()).size();
  fillCache();
  checker.check(readFile(Folder.bin()).size() == Size, "no duplicates");
}

void checkInstance(test::Checker& checker) {
  const CacheFolder         Folder;
  const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();
  const Rc<SwvkShaderCache> Other = SwvkShaderCache::getInstance();
  checker.check(Cache == Other, "one instance per process");
}

void checkBatches(test::Checker& checker) {
  constexpr uint32t kCount = kBatchSize + 8U;

  const CacheFolder Folder;
  ConverterState    state;

  {
    const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();

    for (uint32t i = 0U; i < kCount; i++) {
      Cache->addShader(
        makeShader(makeVertexShader(), str::format("vs", i), makeCreateInfo(), &state));
    }
  }

  uint32t found = 0U;

  for (uint32t i = 0U; i < kCount; i++) {
    found += lookup(str::format("vs", i)) != nullptr ? 1U : 0U;
  }

  checker.check(found == kCount, "all shaders are written when the cache is closed");
  checker.check(state.alive.load() == 0U, "all sources are released");
}

void checkFailedConversion(test::Checker& checker) {
  const CacheFolder Folder;
  ConverterState    state;
  state.failures = 1U;

  {
    const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();
    Cache->addShader(makeShader(makeVertexShader(), "bad", makeCreateInfo(), &state));
    Cache->addShader(makeShader(makePixelShader(), "good", makeCreateInfo(), &state));
  }

  checker.check(state.conversions.load() == 2U, "both are converted");
  checker.check(lookup("bad") == nullptr, "nothing is stored for a shader without a result");
  checker.check(lookup("good") != nullptr, "the other shader is stored");
}

/// @brief Opens a cache with damaged files, which has to work like an empty one
void checkReset(test::Checker& checker, dakt::string_view what) {
  {
    const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();
    checker.check(Cache->lookupShader("ps", makeCreateInfo()) == nullptr, what);
    checker.check(Cache->lookupShader("vs", makeCreateInfo()) == nullptr, what);
    Cache->addShader(makeShader(makePixelShader(), "new"));
  }

  checker.check(lookup("new") != nullptr, what);
  checker.check(lookup("ps") == nullptr, what);
}

void checkDamagedShaders(test::Checker& checker) {
  constexpr usize   kStep = 97U;

  const CacheFolder Folder;
  fillCache();

  const Bytes Bin      = readFile(Folder.bin());
  const Bytes Lut      = readFile(Folder.lut());
  const auto  Pixel    = lookup("ps");
  const usize VsSize   = lookup("vs")->getSerializedIr().size();
  const usize PsSize   = Pixel->getSerializedIr().size();
  uint32t     accepted = 0U;

  // The pixel shader is the second one. Neither its IR nor its metadata may change.
  for (usize i = Bin.size() - 1U; i > VsSize + PsSize; i -= dakt::min(i, kStep)) {
    Bytes damaged = Bin;
    flipBits(damaged, i);
    writeFile(Folder.bin(), damaged);
    writeFile(Folder.lut(), Lut);

    accepted += lookup("ps") != nullptr ? 1U : 0U;
  }

  checker.check(accepted == 0U, "every changed byte is noticed");

  Bytes damaged = Bin;
  flipBits(damaged, damaged.size() - 1U);
  writeFile(Folder.bin(), damaged);
  writeFile(Folder.lut(), Lut);
  checkReset(checker, "changed metadata");

  writeFile(Folder.bin(), dakt::span(Bin).first(Bin.size() - 1U));
  writeFile(Folder.lut(), Lut);
  checkReset(checker, "short binary file");

  // The size of the IR of the last shader, which would need 4 GiB of memory
  Bytes large = Lut;
  dakt::ranges::fill(
    dakt::span(large).subspan(large.size() - kLocationSize + sizeof(uint64t), sizeof(uint32t)),
    '\xFF');
  writeFile(Folder.bin(), Bin);
  writeFile(Folder.lut(), large);
  checkReset(checker, "size that does not fit");

  // The unchanged files still work
  writeFile(Folder.bin(), Bin);
  writeFile(Folder.lut(), Lut);
  checker.check(lookup("ps") != nullptr && lookup("vs") != nullptr, "undamaged files");
}

void checkDamagedTable(test::Checker& checker) {
  const CacheFolder Folder;
  fillCache();

  const Bytes Bin     = readFile(Folder.bin());
  const Bytes Lut     = readFile(Folder.lut());
  uint32t     working = 0U;

  // Cut off at every position. That leaves a valid file after the header, and after an entry.
  for (usize size = 0U; size < Lut.size(); size++) {
    writeFile(Folder.bin(), Bin);
    writeFile(Folder.lut(), dakt::span(Lut).first(size));

    const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();
    checker.check(Cache->lookupShader("ps", makeCreateInfo()) == nullptr, "second entry");
    working += Cache->lookupShader("vs", makeCreateInfo()) != nullptr ? 1U : 0U;
  }

  checker.check(working == 1U, "a short table is only valid at the end of an entry");

  Bytes foreign = Lut;
  dakt::ranges::copy(dakt::string_view("DXVK"), foreign.begin());
  writeFile(Folder.bin(), Bin);
  writeFile(Folder.lut(), foreign);
  checkReset(checker, "other magic number");

  Bytes format = Lut;
  flipBits(format, kVersionOffset - 1U);
  writeFile(Folder.bin(), Bin);
  writeFile(Folder.lut(), format);
  checkReset(checker, "other format");

  Bytes version = Lut;
  flipBits(version, kVersionOffset + sizeof(uint16t));
  writeFile(Folder.bin(), Bin);
  writeFile(Folder.lut(), version);
  checkReset(checker, "other version");

  // The header that upstream writes
  constexpr dakt::string_view kUpstream("DXVK\x04\0v2.7", 10U);
  writeFile(Folder.bin(), Bin);
  writeFile(Folder.lut(), kUpstream);
  checkReset(checker, "file of upstream");

  fs::remove(Folder.lut());
  writeFile(Folder.bin(), Bin);
  checkReset(checker, "no table");
}

void checkLockedFiles(test::Checker& checker) {
  const CacheFolder Folder;
  fillCache();

  {
    using enum util::FileFlag;
    const util::File Locked(Folder.bin().string(), {kAllowRead, kExclusive});
    checker.check(static_cast<bool>(Locked), "another process");
    fillCache();
    checker.check(lookup("vs") == nullptr, "no cache for the second process");
  }

  checker.check(lookup("vs") != nullptr, "the files are untouched");
}

void checkThreads(test::Checker& checker) {
  constexpr uint32t kThreads = 8U;
  constexpr uint32t kShaders = 12U;

  const CacheFolder Folder;
  fillCache();

  dakt::atomic<uint32t> errors = {0U};

  const auto            Work   = [&errors](uint32t thread) -> void {
    for (uint32t i = 0U; i < kShaders; i++) {
      // Threads that end at the same time close and open the cache again
      const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();
      const auto                Name  = str::format("vs", thread, '_', i);

      if (Cache->lookupShader(Name, makeCreateInfo()) != nullptr) {
        errors.fetch_add(1U);
      }

      Cache->addShader(makeShader(makeVertexShader(), Name));

      for (const char* szName : {"vs", "ps"}) {
        const auto Shader = Cache->lookupShader(szName, makeCreateInfo());

        if (Shader == nullptr || getCode(*Shader).empty()) {
          errors.fetch_add(1U);
        }
      }
    }
  };

  {
    dakt::vector<Thread> threads;
    threads.reserve(kThreads);

    for (uint32t i = 0U; i < kThreads; i++) {
      threads.emplace_back([&Work, i]() -> void { Work(i); });
    }

    for (Thread& thread : threads) {
      thread.join();
    }
  }

  checker.check(errors.load() == 0U, "look-ups while shaders are written");

  const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();
  uint32t                   found = 0U;

  for (uint32t thread = 0U; thread < kThreads; thread++) {
    for (uint32t i = 0U; i < kShaders; i++) {
      found += Cache->lookupShader(str::format("vs", thread, '_', i), makeCreateInfo()) != nullptr
                 ? 1U
                 : 0U;
    }
  }

  checker.check(found == kThreads * kShaders, "shaders of all threads");
}

/// @brief Several threads run into the same damaged shader, while others are added
void checkThreadsDamaged(test::Checker& checker) {
  constexpr uint32t kThreads = 8U;

  const CacheFolder Folder;
  fillCache();

  Bytes damaged = readFile(Folder.bin());
  flipBits(damaged, damaged.size() - 1U);
  writeFile(Folder.bin(), damaged);

  dakt::atomic<uint32t> found = {0U};

  {
    const Rc<SwvkShaderCache> Cache = SwvkShaderCache::getInstance();
    dakt::vector<Thread>      threads;
    threads.reserve(kThreads);

    for (uint32t i = 0U; i < kThreads; i++) {
      threads.emplace_back([&Cache, &found, i]() -> void {
        found.fetch_add(Cache->lookupShader("ps", makeCreateInfo()) != nullptr ? 1U : 0U);
        Cache->addShader(makeShader(makeVertexShader(), str::format("vs", i)));
      });
    }

    for (Thread& thread : threads) {
      thread.join();
    }
  }

  checker.check(found.load() == 0U, "no thread gets the damaged shader");

  uint32t stored = 0U;

  for (uint32t i = 0U; i < kThreads; i++) {
    stored += lookup(str::format("vs", i)) != nullptr ? 1U : 0U;
  }

  checker.check(stored == kThreads, "the files are only replaced once");
}

auto run() -> int {
  test::Checker checker;

  checkPaths(checker);
  checkRoundTrip(checker);
  checkInstance(checker);
  checkBatches(checker);
  checkFailedConversion(checker);
  checkDamagedShaders(checker);
  checkDamagedTable(checker);
  checkLockedFiles(checker);
  checkThreads(checker);
  checkThreadsDamaged(checker);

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
