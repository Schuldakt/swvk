/// @file pipeline_database_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the database of known pipelines with good, damaged and foreign files
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/run_again.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/pipeline_database.hxx>
#include <util/bit.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fs = dakt::filesystem;

using Bytes  = dakt::vector<char>;

/// @brief A folder for the files, which goes away with the object
class Folder {

  public:
    Folder()
        : m_path(fs::current_path()
                 / str::format("pipeline_database_test_", ::GetCurrentProcessId())) {
      dakt::error_code error;
      fs::remove_all(m_path, error);
      fs::create_directories(m_path);
    }

    ~Folder() {
      try {
        dakt::error_code error;
        fs::remove_all(m_path, error);
      } catch (...) {
        dakt::terminate();
      }
    }

    Folder(const Folder&)                                  = delete;
    Folder(Folder&&)                                       = delete;
    auto               operator=(const Folder&) -> Folder& = delete;
    auto               operator=(Folder&&) -> Folder&      = delete;

    [[nodiscard]] auto file(dakt::string_view name) const -> dakt::string {
      return (m_path / name).string();
    }

    /// @returns The number of files in the folder
    [[nodiscard]] auto count() const -> ptrdifft {
      return dakt::distance(fs::directory_iterator(m_path), fs::directory_iterator());
    }

  private:
    fs::path m_path;
};

auto readFile(const dakt::string& path) -> Bytes {
  dakt::ifstream file(path, dakt::ios_base::binary);
  return {dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>()};
}

void writeFile(const dakt::string& path, dakt::span<const char> data) {
  dakt::ofstream file(path, dakt::ios_base::binary | dakt::ios_base::trunc);
  file.write(data.data(), static_cast<dakt::streamsize>(data.size()));
}

/// @returns A state that differs for every number
auto makeState(uint32t number) -> SwvkGraphicsPipelineStateInfo {
  SwvkGraphicsPipelineStateInfo state;
  state.ms                      = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, ~0U, VK_FALSE);
  state.sc.specConstants[0U]    = number;
  state.sc.specConstants.back() = ~number;
  state.ilBindings.back()       = SwvkIlBinding(1U, number % 2U, VK_VERTEX_INPUT_RATE_VERTEX, 0U);
  return state;
}

auto makePipeline(uint32t number) -> SwvkKnownPipeline {
  return {.vs    = str::format("vs.", number % 4U),
          .fs    = number % 3U == 0U ? dakt::string() : str::format("fs.", number),
          .state = makeState(number)};
}

/// @brief Writes pipelines with the numbers 0 to @p count
void fill(const dakt::string& path, uint32t count) {
  SwvkPipelineDatabase database(path);

  for (uint32t i = 0U; i < count; i++) {
    database.addUse(makePipeline(i));
  }

  static_cast<void>(database.save());
}

void addShaders(SwvkPipelineDatabase& database, uint32t count) {
  for (uint32t i = 0U; i < count; i++) {
    const SwvkKnownPipeline Pipeline = makePipeline(i);
    static_cast<void>(database.addShader(Pipeline.vs));

    if (!Pipeline.fs.empty()) {
      static_cast<void>(database.addShader(Pipeline.fs));
    }
  }
}

/// @brief Takes everything that is available, as the first specialization constant of each
auto takeAll(SwvkPipelineDatabase& database) -> dakt::vector<uint32t> {
  dakt::vector<uint32t> result;

  while (const auto Next = database.takeNext()) {
    result.push_back(Next->state.sc.specConstants[0U]);
  }

  return result;
}

void checkRoundTrip(test::Checker& checker, const Folder& folder) {
  constexpr uint32t  kCount = 100U;
  const dakt::string Path   = folder.file("round_trip");

  {
    SwvkPipelineDatabase database(Path);
    checker.check(database.size() == 0U && database.save() && !fs::exists(Path),
                  "an empty database has no file");
  }

  fill(Path, kCount);
  checker.check(folder.count() == 1, "no other file is left");

  SwvkPipelineDatabase database(Path);
  checker.check(database.size() == kCount, "all pipelines are back");
  checker.check(!database.takeNext(), "nothing is available without shaders");
  checker.check(database.usesShader("vs.1") && !database.usesShader("vs.9"), "shaders in use");

  // The last shaders first
  for (uint32t i = kCount; i != 0U; i--) {
    const SwvkKnownPipeline Pipeline = makePipeline(i - 1U);

    if (!Pipeline.fs.empty()) {
      checker.check(database.addShader(Pipeline.fs) == 0U, "the vertex shader is missing");
    }
  }

  usize available = 0U;

  for (const char* szName : {"vs.3", "vs.2", "vs.1", "vs.0", "vs.0"}) {
    available += database.addShader(szName);
  }

  checker.check(available == kCount, "each pipeline becomes available once");

  bool    same  = true;
  uint32t count = 0U;

  while (const auto Next = database.takeNext()) {
    same   = same && Next->eq(makePipeline(count));
    count += 1U;
  }

  checker.check(same && count == kCount, "the first one that was used comes first");
}

void checkDamage(test::Checker& checker, const Folder& folder) {
  constexpr uint32t  kCount = 10U;
  constexpr char     kBits  = 0x55;
  const dakt::string Path   = folder.file("damaged");

  fill(Path, kCount);
  const Bytes Good        = readFile(Path);
  bool        allRejected = true;

  // Every single byte, and every length
  for (usize i = 0U; i < Good.size(); i++) {
    Bytes data = Good;
    data[i]    = static_cast<char>(data[i] ^ kBits);
    writeFile(Path, data);
    allRejected = allRejected && SwvkPipelineDatabase(Path).size() == 0U;

    writeFile(Path, dakt::span(Good).first(i));
    allRejected = allRejected && SwvkPipelineDatabase(Path).size() == 0U;
  }

  checker.check(allRejected, "damaged files, other versions and other state sizes are ignored");

  Bytes data = Good;
  data.push_back(kBits);
  writeFile(Path, data);
  checker.check(SwvkPipelineDatabase(Path).size() == 0U, "too long");

  // The next session replaces the file
  fill(Path, kCount);
  checker.check(readFile(Path) == Good, "a damaged file is replaced");
}

void checkCapacity(test::Checker& checker, const Folder& folder) {
  constexpr uint32t  kCapacity = 8U;
  constexpr uint32t  kFirst    = 3U;
  constexpr uint32t  kEndless  = 80U;
  const dakt::string Path      = folder.file("capacity");

  {
    SwvkPipelineDatabase database(Path, kCapacity);

    for (uint32t i = 0U; i < kCapacity; i++) {
      database.addUse(makePipeline(i));
    }

    checker.check(database.save(), "full");
  }

  // The second session uses the first few again, and as many new ones
  {
    SwvkPipelineDatabase database(Path, kCapacity);

    for (uint32t i = 0U; i < kFirst; i++) {
      database.addUse(makePipeline(i));
      database.addUse(makePipeline(kCapacity + i));
    }

    checker.check(database.size() == kCapacity + kFirst && database.save(), "more than fits");
  }

  {
    SwvkPipelineDatabase database(Path, kCapacity);
    addShaders(database, 2U * kCapacity);
    checker.check(
      takeAll(database)
        == dakt::vector<uint32t>{0U, 1U, 2U, 3U, 4U, kCapacity, kCapacity + 1U, kCapacity + 2U},
      "the ones that were not used for the longest time are dropped");
  }

  SwvkPipelineDatabase database(folder.file("endless"), kCapacity);

  for (uint32t i = 0U; i < kEndless; i++) {
    database.addUse(makePipeline(i));
  }

  checker.check(database.size() == kCapacity, "the memory is limited, too");
}

/// @brief One session that knows all shaders with numbers below @p shaders, and draws with the
///        pipelines from @p first on
void playSession(
  const dakt::string& path, usize capacity, uint32t shaders, uint32t first, uint32t count) {
  SwvkPipelineDatabase database(path, capacity);
  addShaders(database, shaders);

  for (uint32t i = first; i < first + count; i++) {
    database.addUse(makePipeline(i));
  }

  static_cast<void>(database.save());
}

/// @returns The numbers of the pipelines in the file
auto listFile(const dakt::string& path, uint32t shaders) -> dakt::vector<uint32t> {
  SwvkPipelineDatabase database(path);
  addShaders(database, shaders);
  return takeAll(database);
}

/// The real size: the oldest sessions go first, and nothing of the current one
void checkFullDatabase(test::Checker& checker, const Folder& folder) {
  constexpr auto     kCapacity = static_cast<uint32t>(SwvkPipelineDatabase::kDefaultCapacity);
  constexpr uint32t  kOld      = 1000U;
  constexpr uint32t  kSeeds    = 580U;
  constexpr uint32t  kAll      = 3U * kCapacity;
  const dakt::string Path      = folder.file("full");

  // Two sessions that fill it to the last one
  playSession(Path, kCapacity, kAll, 0U, kOld);
  playSession(Path, kCapacity, kAll, kOld, kCapacity - kOld);
  checker.check(listFile(Path, kAll).size() == kCapacity, "at the limit, nothing is dropped");

  {
    // The list in the DLL does not take the place of anything
    SwvkPipelineDatabase            database(Path);
    dakt::vector<SwvkKnownPipeline> seed;
    seed.reserve(kSeeds);

    for (uint32t i = 0U; i < kSeeds; i++) {
      seed.push_back(makePipeline(kCapacity + i));
    }

    database.addSeed(seed);
    addShaders(database, kAll);
    checker.check(takeAll(database).size() == kCapacity + kSeeds, "all of them are compiled");

    // One of the list, and one of the oldest session
    database.addUse(makePipeline(kCapacity + 1U));
    database.addUse(makePipeline(0U));
    checker.check(database.save(), "one more than fits");
  }

  dakt::vector<uint32t> stored = listFile(Path, kAll);
  checker.check(stored.size()
                  == kCapacity
                  && stored.front()
                  == 0U
                  && stored[kOld - 2U]
                  == kOld
                  - 2U
                  && stored[kOld - 1U]
                  == kOld
                  && stored.back()
                  == kCapacity
                  + 1U,
                "one pipeline of the oldest session makes room");

  // More new ones than there is room for in memory next to the old ones and the list
  playSession(Path, kCapacity, kAll, kCapacity, kCapacity);
  stored         = listFile(Path, kAll);
  bool isCurrent = stored.size() == kCapacity;

  for (const uint32t Number : stored) {
    isCurrent = isCurrent && Number >= kCapacity && Number < 2U * kCapacity;
  }

  checker.check(isCurrent, "everything that the current session has used is stored");
}

/// After an update of the game, some shaders never appear again
void checkMissingShaders(test::Checker& checker, const Folder& folder) {
  constexpr uint32t  kLimit = SwvkPipelineDatabase::kMaxMissedSessions;
  const dakt::string Path   = folder.file("missing_shaders");
  // Number 1 is gone after the first session. Number 2 is still there, but not drawn with.
  const auto Gone           = makePipeline(1U);
  const auto Unused         = makePipeline(2U);
  const auto Used           = makePipeline(4U);

  {
    SwvkPipelineDatabase database(Path);

    for (const SwvkKnownPipeline& pipeline : {Gone, Unused, Used}) {
      database.addUse(pipeline);
    }

    checker.check(database.save(), "first session");
  }

  bool ignored = true;
  bool kept    = true;

  for (uint32t i = 0U; i <= kLimit; i++) {
    SwvkPipelineDatabase database(Path);
    kept            = kept && database.size() == 3U;

    // The vertex shader of the old one still exists
    usize available = database.addShader(Gone.vs);

    for (const SwvkKnownPipeline& pipeline : {Unused, Used}) {
      available += database.addShader(pipeline.vs) + database.addShader(pipeline.fs);
    }

    ignored = ignored && available == 2U && takeAll(database) == dakt::vector<uint32t>{2U, 4U};
    database.addUse(Used);
    checker.check(database.save(), "later session");
  }

  checker.check(ignored, "nobody compiles a pipeline whose shader is gone");
  checker.check(kept, "it can come back for a while");

  SwvkPipelineDatabase database(Path);
  static_cast<void>(database.addShader(Gone.fs));
  checker.check(database.size() == 2U && !database.usesShader(Gone.fs),
                "then it is dropped, but not one whose shaders exist");
}

/// Version 1 did not have the session in which the shaders were last there
void checkOldVersion(test::Checker& checker, const Folder& folder) {
  constexpr uint32t  kSession  = 100U;
  constexpr usize    kMaskSize = 4U;
  constexpr uint32t  kWord     = 7U;
  const dakt::string Path      = folder.file("version_1");
  Bytes              content;

  const auto         Append = [](Bytes& data, const auto& value) -> void {
    const auto Chars = dakt::bit_cast<dakt::array<char, sizeof(value)>>(value);
    data.insert(data.end(), Chars.begin(), Chars.end());
  };

  Append(content, kSession);
  Append(content, 2U);

  for (const char cName : {'a', 'b'}) {
    Append(content, uint16t{1U});
    content.push_back(cName);
  }

  // One pipeline whose state only has a 7 in the first word
  Append(content, 1U);
  Append(content, dakt::array<uint32t, 3U>{0U, 1U, 1U});
  Append(content, dakt::array<uint32t, kMaskSize>{1U});
  Append(content, kWord);

  Bytes file = {'S', 'W', 'P', 'D'};
  Append(file, 1U);
  Append(file, uint32t{sizeof(SwvkGraphicsPipelineStateInfo)});
  Append(file, bit::fnv1aHash(content.data(), content.size()));
  file.insert(file.end(), content.begin(), content.end());
  writeFile(Path, file);

  {
    SwvkPipelineDatabase database(Path);
    checker.check(database.size() == 1U && database.usesShader("a") && database.usesShader("b"),
                  "a file of version 1 can be read");
    database.addUse(makePipeline(0U));
    checker.check(database.save(), "save");
  }

  SwvkPipelineDatabase database(Path);
  checker.check(database.size() == 2U && database.addShader("a") + database.addShader("b") == 1U,
                "and is stored in the new version, although its shaders were missing");
}

void checkSeed(test::Checker& checker, const Folder& folder) {
  const dakt::string Path  = folder.file("seed");
  constexpr uint32t  kUsed = 5U;
  const dakt::array  Seed  = {makePipeline(1U), makePipeline(2U), makePipeline(kUsed)};

  {
    SwvkPipelineDatabase database(Path);
    database.addUse(makePipeline(kUsed));
    database.addSeed(Seed);
    database.addSeed(Seed);
    checker.check(database.size() == Seed.size(), "nothing is added twice");

    addShaders(database, kUsed + 1U);
    checker.check(takeAll(database) == dakt::vector<uint32t>{1U, 2U},
                  "what is in use does not have to be compiled");

    database.addUse(makePipeline(2U));
    checker.check(database.save(), "save");
  }

  SwvkPipelineDatabase database(Path);
  addShaders(database, kUsed + 1U);
  checker.check(takeAll(database) == dakt::vector<uint32t>{kUsed, 2U}, "only used ones are stored");

  database.addSeed(dakt::span(Seed).first(1U));
  checker.check(takeAll(database) == dakt::vector<uint32t>{1U},
                "a seed can come after the shaders");
}

/// @returns A pipeline of @ref makePipeline for targets with one sample
auto makeSinglePipeline(uint32t number) -> SwvkKnownPipeline {
  SwvkKnownPipeline result = makePipeline(number);
  result.state.ms          = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, ~0U, VK_FALSE);
  return result;
}

/// @brief Takes everything that is available, and checks the number of samples
auto takeAllWith(test::Checker& checker, SwvkPipelineDatabase& database, VkSampleCountFlags samples)
  -> dakt::vector<uint32t> {
  dakt::vector<uint32t> result;

  while (const auto Next = database.takeNext()) {
    const uint32t Number = Next->state.sc.specConstants[0U];
    checker.check(Next->eq(samples == VK_SAMPLE_COUNT_1_BIT ? makeSinglePipeline(Number)
                                                            : makePipeline(Number)),
                  "nothing but the samples is different");
    result.push_back(Number);
  }

  return result;
}

void checkSingleSampled(test::Checker& checker, const Folder& folder) {
  constexpr uint32t  kStored  = 3U;
  constexpr uint32t  kSeeded  = 5U;
  constexpr auto     kSingle  = VK_SAMPLE_COUNT_1_BIT;
  constexpr auto     kFour    = VK_SAMPLE_COUNT_4_BIT;
  const dakt::string Path     = folder.file("single");
  SwvkKnownPipeline  coverage = makePipeline(2U);
  coverage.state.ms           = SwvkMsInfo(VK_SAMPLE_COUNT_4_BIT, ~0U, VK_TRUE);

  // 0 to 2 with four samples, 1 with one sample as well
  {
    SwvkPipelineDatabase database(Path);

    for (uint32t i = 0U; i < kStored; i++) {
      database.addUse(makePipeline(i));
    }

    database.addUse(makeSinglePipeline(1U));
    database.addUse(coverage);
    checker.check(database.save(), "a session with multisampling");
  }

  const dakt::array Seed = {makeSinglePipeline(0U), makePipeline(3U), makePipeline(4U)};

  {
    SwvkPipelineDatabase database(Path);
    checker.check(database.setSingleSampled(true) == 0U && database.setSingleSampled(true) == 0U,
                  "there is no shader yet");
    database.addSeed(Seed);
    addShaders(database, kSeeded);
    checker.check(takeAllWith(checker, database, kSingle)
                    == dakt::vector<uint32t>{0U, 1U, 2U, 3U, 4U},
                  "the file and the list, each one once and in the same order");

    database.addUse(makeSinglePipeline(2U));
    checker.check(database.save(), "a session with one sample");
  }

  {
    SwvkPipelineDatabase database(Path);
    addShaders(database, kSeeded);
    dakt::vector<SwvkKnownPipeline> stored;

    while (auto next = database.takeNext()) {
      stored.push_back(dakt::move(*next));
    }

    const dakt::array Expected = {makePipeline(0U),
                                  makePipeline(1U),
                                  makePipeline(2U),
                                  makeSinglePipeline(1U),
                                  coverage,
                                  makeSinglePipeline(2U)};
    checker.check(dakt::ranges::equal(
                    stored, Expected, [](const auto& a, const auto& b) -> bool { return a.eq(b); }),
                  "the file still has the old ones, and what was drawn");
  }

  // It can change at any time
  SwvkPipelineDatabase database{dakt::string()};
  const dakt::array    Changing = {makePipeline(0U), makePipeline(1U), makePipeline(2U)};
  database.addSeed(Changing);
  addShaders(database, kStored);

  const auto First = database.takeNext();
  checker.check(First && First->eq(makePipeline(0U)), "one is taken before");
  checker.check(database.setSingleSampled(true) == Changing.size(), "all become available");
  checker.check(takeAllWith(checker, database, kSingle) == dakt::vector<uint32t>{0U, 1U, 2U},
                "also the one that was taken");
  checker.check(database.setSingleSampled(false) == Changing.size(), "and back");
  checker.check(takeAllWith(checker, database, kFour) == dakt::vector<uint32t>{1U, 2U},
                "only what was not taken like that");
  checker.check(database.setSingleSampled(true) == Changing.size() && !database.takeNext(),
                "in the end there is nothing left");
}

void checkText(test::Checker& checker) {
  const auto Parse = [](dakt::string_view text) -> dakt::vector<SwvkKnownPipeline> {
    return SwvkPipelineDatabase::parseText(text);
  };

  constexpr uint32t kValue = 0xFFU;
  constexpr usize   kWord  = offsetof(SwvkGraphicsPipelineStateInfo, sc) / sizeof(uint32t);

  const auto        Result = Parse(str::format(
    "1\n# comment\ns ", kWord, ":ff ", kWord + 1U, ":1\ns\n\np vs.a fs.b 0\np vs.a - 1\n"));
  checker.check(Result.size() == 2U, "two pipelines");

  SwvkGraphicsPipelineStateInfo state;
  state.sc.specConstants[0U] = kValue;
  state.sc.specConstants[1U] = 1U;
  checker.check(Result.front().eq({.vs = "vs.a", .fs = "fs.b", .state = state}), "state");
  checker.check(Result.back().eq({.vs = "vs.a", .fs = "", .state = {}}), "no fragment shader");

  const auto Names = Parse("1\r\ns\r\np FF_VS FF_FS 0\r\n");
  checker.check(Names.size() == 1U && Names.front().eq({.vs = "FF VS", .fs = "FF FS", .state = {}}),
                "Windows line ends and names with a space");

  for (const char* szText : {"",
                             "2\ns\np a b 0\n",
                             "1\np a b 0\n",
                             "1\ns 104:1\np a b 0\n",
                             "1\ns 1:x\np a b 0\n",
                             "1\ns 1\np a b 0\n",
                             "1\ns\np a b\n",
                             "1\ns\np a b 0 0\n",
                             "1\ns\nq a b 0\n"}) {
    checker.check(Parse(szText).empty(), "text with a mistake");
  }
}

void checkErrors(test::Checker& checker, const Folder& folder) {
  SwvkPipelineDatabase memory({});
  memory.addUse(makePipeline(0U));
  checker.check(memory.save() && memory.size() == 1U, "a database without a file");

  SwvkPipelineDatabase database(folder.file("missing/file"));
  database.addUse(makePipeline(0U));
  checker.check(!database.save() && !database.save(), "the folder does not exist");

  fs::create_directories(folder.file("missing"));
  checker.check(database.save() && fs::exists(folder.file("missing/file")), "it works later");
}

/// @returns Whether the file has at least @p count pipelines, or cannot be opened at the moment
auto isComplete(const dakt::string& path, usize count) -> bool {
  const Bytes Data = readFile(path);

  if (Data.empty()) {
    return true;
  }

  // In a file of its own, so that nobody replaces it in between
  const dakt::string Copy = str::format(path, ".copy", this_thread::getId());
  writeFile(Copy, Data);
  const bool bComplete = SwvkPipelineDatabase(Copy).size() >= count;
  dakt::filesystem::remove(Copy);
  return bComplete;
}

/// Several threads use one database, and a second one has the same file
void checkConcurrency(test::Checker& checker, const Folder& folder) {
  constexpr uint32t  kThreads      = 6U;
  constexpr uint32t  kCount        = 200U;
  constexpr uint32t  kSaveInterval = 20U;
  const dakt::string Path          = folder.file("concurrent");

  fill(Path, kCount);

  SwvkPipelineDatabase  database(Path);
  SwvkPipelineDatabase  other(Path);
  dakt::atomic<uint32t> taken    = {0U};
  dakt::atomic<bool>    readable = {true};
  dakt::vector<Thread>  threads;
  threads.reserve(kThreads);

  for (uint32t t = 0U; t < kThreads; t++) {
    threads.emplace_back([&, t]() -> void {
      for (uint32t i = 0U; i < kCount; i++) {
        const uint32t           Number   = (i * (t + 1U)) % kCount;
        const SwvkKnownPipeline Pipeline = makePipeline(Number);
        static_cast<void>(database.addShader(Pipeline.vs));

        if (!Pipeline.fs.empty()) {
          static_cast<void>(database.addShader(Pipeline.fs));
        }

        if (database.takeNext()) {
          taken += 1U;
        }

        database.addUse(Pipeline);
        database.addUse(makePipeline(kCount + Number));

        // Saving can fail while the other one replaces the file. Whatever is there is complete.
        if (i % kSaveInterval == t) {
          static_cast<void>(database.save());
          other.addUse(makePipeline(i));
          static_cast<void>(other.save());

          readable = readable && isComplete(Path, kCount);
        }
      }
    });
  }

  for (Thread& thread : threads) {
    thread.join();
  }

  taken += static_cast<uint32t>(takeAll(database).size());
  checker.check(taken == kCount, "each pipeline is taken once");
  checker.check(readable, "the file is complete at any time");
  checker.check(database.size() == usize{2U} * kCount, "every pipeline is known once");
}

/// Tells the second process which file to use
constexpr const char* kPathVariable = "SWVK_TEST_DATABASE";
constexpr const char* kRoleVariable = "SWVK_TEST_ROLE";

/// Number of pipelines that every version of the file has
constexpr uint32t kSharedCount      = 500U;

/// @brief What each of the two processes does: replaces the file with every new pipeline
/// @returns Whether the file was complete each time
auto writeRepeatedly(const dakt::string& path, uint32t first, uint32t count) -> bool {
  SwvkPipelineDatabase database(path);
  bool                 complete = true;

  for (uint32t i = 0U; i < count; i++) {
    database.addUse(makePipeline(first + i));
    static_cast<void>(database.save());
    complete = complete && isComplete(path, kSharedCount);
  }

  return complete;
}

/// The launcher can start two clients, which use the same files
void checkTwoProcesses(test::Checker& checker, const Folder& folder) {
  constexpr uint32t  kStep = 20U;
  const dakt::string Path  = folder.file("processes");

  fill(Path, kSharedCount);
  ::SetEnvironmentVariableA(kPathVariable, Path.c_str());

  test::Outcome      outcome;
  dakt::atomic<bool> isDone   = {false};
  bool               complete = true;
  uint32t            first    = 2U * kSharedCount;

  Thread             other([&outcome, &isDone]() -> void {
    outcome = test::runAgain(kRoleVariable, "writer");
    isDone  = true;
  });

  // Until the other one has ended, so that both write at the same time
  while (!isDone) {
    complete  = writeRepeatedly(Path, first, kStep) && complete;
    first    += kStep;
  }

  other.join();
  ::SetEnvironmentVariableA(kPathVariable, nullptr);

  checker.check(outcome.ended && outcome.exitCode == EXIT_SUCCESS, "the other process");
  checker.check(complete, "this process");
  checker.check(SwvkPipelineDatabase(Path).size() >= kSharedCount, "the last one wins");
}

auto run() -> int {
  if (env::getEnvVar(kRoleVariable) == "writer") {
    const bool bComplete =
      writeRepeatedly(env::getEnvVar(kPathVariable), kSharedCount, kSharedCount / 2U);
    return bComplete ? EXIT_SUCCESS : EXIT_FAILURE;
  }

  test::Checker checker;
  const Folder  Files;

  checkRoundTrip(checker, Files);
  checkDamage(checker, Files);
  checkCapacity(checker, Files);
  checkFullDatabase(checker, Files);
  checkMissingShaders(checker, Files);
  checkOldVersion(checker, Files);
  checkSeed(checker, Files);
  checkSingleSampled(checker, Files);
  checkText(checker);
  checkErrors(checker, Files);
  checkConcurrency(checker, Files);
  checkTwoProcesses(checker, Files);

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
