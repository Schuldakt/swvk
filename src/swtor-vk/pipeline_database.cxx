/// @file pipeline_database.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Remembers which pipelines were drawn with, so that they can be compiled before that
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <swtor-vk/cache_file.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/pipeline_database.hxx>
#include <util/bit.hxx>
#include <util/file.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using cache_file::CacheReader;
using cache_file::CacheWriter;
using cache_file::computeChecksum;

constexpr dakt::array<char, 4> kMagic  = {'S', 'W', 'P', 'D'};

/// Has to change with the layout of the file and with the meaning of any bit of the pipeline state,
/// which includes the numbers of the specialization constants. Names of shaders contain a hash of
/// the original code, so a change of the translator does not matter.
constexpr uint32t kFormatVersion       = 2U;

/// The oldest version that can still be read: the state means the same. Version 1 did not store
/// when the shaders were last there.
constexpr uint32t kOldestFormatVersion = 1U;

/// Version of the list in text form, which has to change when the meaning of the state does
constexpr uint32t kTextVersion         = 1U;

/// Larger files are not read. A pipeline takes about 150 bytes.
constexpr usize kMaxFileSize           = usize{16U} << 20U;

/// The pipeline state as 32-bit words, most of which are 0
constexpr usize kStateWords            = sizeof(SwvkGraphicsPipelineStateInfo) / sizeof(uint32t);
constexpr usize kMaskWords = (kStateWords + bit::kBitsPerDword - 1U) / bit::kBitsPerDword;

using StateWords           = dakt::array<uint32t, kStateWords>;

auto getWords(const SwvkGraphicsPipelineStateInfo& state) noexcept -> StateWords {
  return dakt::bit_cast<StateWords>(state);
}

void writeState(CacheWriter& writer, const SwvkGraphicsPipelineStateInfo& state) {
  const StateWords                 Words = getWords(state);
  dakt::array<uint32t, kMaskWords> masks = {};

  for (usize i = 0U; i < Words.size(); i++) {
    if (Words[i] != 0U) {
      masks[i / bit::kBitsPerDword] |= 1U << (i % bit::kBitsPerDword);
    }
  }

  writer.write(masks);

  for (const uint32t Word : Words) {
    if (Word != 0U) {
      writer.write(Word);
    }
  }
}

auto readState(CacheReader& reader) -> SwvkGraphicsPipelineStateInfo {
  const auto Masks = reader.read<dakt::array<uint32t, kMaskWords>>();
  StateWords words = {};

  for (usize i = 0U; i < words.size(); i++) {
    if ((Masks[i / bit::kBitsPerDword] & (1U << (i % bit::kBitsPerDword))) != 0U) {
      words[i] = reader.read<uint32t>();
    }
  }

  return dakt::bit_cast<SwvkGraphicsPipelineStateInfo>(words);
}

/// @brief Takes the text up to the next separator
auto takeToken(dakt::string_view& text, char separator) noexcept -> dakt::string_view {
  const usize             End    = dakt::min(text.find(separator), text.size());
  const dakt::string_view Result = text.substr(0U, End);
  text.remove_prefix(dakt::min(End + 1U, text.size()));
  return Result;
}

/// @brief Takes a line, whose end may have been changed by Git
auto takeLine(dakt::string_view& text) noexcept -> dakt::string_view {
  dakt::string_view line = takeToken(text, '\n');

  if (line.ends_with('\r')) {
    line.remove_suffix(1U);
  }

  return line;
}

/// @returns The name of a shader, in which a space is written as an underscore
auto parseName(dakt::string_view text) -> dakt::string {
  dakt::string name(text);
  dakt::ranges::replace(name, '_', ' ');
  return name;
}

auto parseNumber(dakt::string_view text, int base) noexcept -> dakt::optional<uint32t> {
  uint32t    value = 0U;
  const auto Result =
    dakt::from_chars(dakt::to_address(text.begin()), dakt::to_address(text.end()), value, base);

  if (Result.ec != dakt::errc{} || Result.ptr != dakt::to_address(text.end())) {
    return dakt::nullopt;
  }

  return value;
}

/// @brief Parses the words of a state, as @c index:value with a hexadecimal value
auto parseState(dakt::string_view text) noexcept -> dakt::optional<SwvkGraphicsPipelineStateInfo> {
  constexpr int kDecimal = 10;
  constexpr int kHex     = 16;

  StateWords    words    = {};

  while (!text.empty()) {
    dakt::string_view token = takeToken(text, ' ');
    const auto        Index = parseNumber(takeToken(token, ':'), kDecimal);
    const auto        Value = parseNumber(token, kHex);

    if (!Index || !Value || *Index >= words.size()) {
      return dakt::nullopt;
    }

    words[*Index] = *Value;
  }

  return dakt::bit_cast<SwvkGraphicsPipelineStateInfo>(words);
}

} // namespace

auto toSingleSampled(const SwvkGraphicsPipelineStateInfo& state) noexcept
  -> dakt::optional<SwvkGraphicsPipelineStateInfo> {
  constexpr uint32t kAllSamples = 0xFFFFU;

  // There is no sample count without any target
  if (state.ms.sampleCount() <= VK_SAMPLE_COUNT_1_BIT) {
    return state;
  }

  if (state.ms.enableAlphaToCoverage() != VK_FALSE) {
    return dakt::nullopt;
  }

  SwvkGraphicsPipelineStateInfo result = state;
  result.ms                            = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, kAllSamples, VK_FALSE);
  return result;
}

auto SwvkKnownPipeline::eq(const SwvkKnownPipeline& other) const noexcept -> bool {
  return vs == other.vs && fs == other.fs && state.eq(other.state);
}

auto SwvkKnownPipeline::hash() const noexcept -> usize {
  SwvkHashState result;
  result.add(bit::fnv1aHash(vs.data(), vs.size()));
  result.add(bit::fnv1aHash(fs.data(), fs.size()));
  result.add(state.hash());
  return result.value();
}

SwvkPipelineDatabase::SwvkPipelineDatabase(dakt::string path, usize capacity)
    : m_path(dakt::move(path))
    , m_capacity(capacity) {
  if (!m_path.empty()) {
    load();
  }
}

void SwvkPipelineDatabase::addSeed(dakt::span<const SwvkKnownPipeline> pipelines) {
  const dakt::scoped_lock Lock(m_mutex);

  for (const SwvkKnownPipeline& pipeline : pipelines) {
    const usize   Before = m_entries.size();
    const uint32t Index  = addLocked({.pipeline = pipeline});

    // Usually there is no shader yet
    if (m_entries.size() != Before && isAvailableLocked(pipeline)) {
      m_available.push(Index);
    }
  }
}

auto SwvkPipelineDatabase::addShader(const dakt::string& name) -> usize {
  const dakt::scoped_lock Lock(m_mutex);
  Shader&                 shader = m_shaders[name];

  if (dakt::exchange(shader.exists, true)) {
    return 0U;
  }

  usize count = 0U;

  for (const uint32t Index : shader.pipelines) {
    Entry& entry = m_entries[Index];

    if (!isAvailableLocked(entry.pipeline)) {
      continue;
    }

    // Only stored for pipelines that were used at some point
    m_changed           = m_changed || (entry.lastUse != 0U && entry.lastAvailable != m_session);
    entry.lastAvailable = m_session;

    // Nobody has to compile what is used already
    if (entry.lastUse != m_session) {
      m_available.push(Index);
      count += 1U;
    }
  }

  return count;
}

auto SwvkPipelineDatabase::usesShader(const dakt::string& name) const -> bool {
  const dakt::scoped_lock Lock(m_mutex);
  const auto              Entry = m_shaders.find(name);
  return Entry != m_shaders.end() && !Entry->second.pipelines.empty();
}

auto SwvkPipelineDatabase::setSingleSampled(bool isSingleSampled) -> usize {
  const dakt::scoped_lock Lock(m_mutex);

  if (dakt::exchange(m_is_single_sampled, isSingleSampled) == isSingleSampled) {
    return 0U;
  }

  usize count = 0U;

  for (uint32t i = 0U; i < m_entries.size(); i++) {
    const SwvkKnownPipeline& pipeline = m_entries[i].pipeline;

    // Some may be waiting already. takeNext() leaves out what it has returned.
    if (pipeline.state.ms.sampleCount() > VK_SAMPLE_COUNT_1_BIT && isAvailableLocked(pipeline)) {
      m_available.push(i);
      count += 1U;
    }
  }

  return count;
}

auto SwvkPipelineDatabase::takeNext() -> dakt::optional<SwvkKnownPipeline> {
  const dakt::scoped_lock Lock(m_mutex);

  while (!m_available.empty()) {
    SwvkKnownPipeline pipeline = m_entries[m_available.top()].pipeline;
    m_available.pop();

    if (m_is_single_sampled) {
      const auto State = toSingleSampled(pipeline.state);

      if (!State) {
        continue;
      }

      pipeline.state = *State;
    }

    // Two entries can be the same with one sample
    if (m_taken.insert(pipeline).second) {
      return pipeline;
    }
  }

  return dakt::nullopt;
}

void SwvkPipelineDatabase::addUse(const SwvkKnownPipeline& pipeline) {
  const dakt::scoped_lock Lock(m_mutex);

  // Everything that is used in this session gets stored, so do not let that grow without end,
  // whatever the application does
  if (m_used_count >= m_capacity) {
    return;
  }

  const uint32t Index = addLocked({.pipeline = pipeline});
  Entry&        entry = m_entries[Index];

  if (entry.lastUse != m_session) {
    entry.lastUse        = m_session;
    entry.lastAvailable  = m_session;
    m_used_count        += 1U;
    m_changed            = true;
  }
}

auto SwvkPipelineDatabase::save() -> bool {
  const dakt::scoped_lock   SaveLock(m_save_mutex);
  dakt::vector<StoredEntry> entries;

  {
    const dakt::scoped_lock Lock(m_mutex);

    if (m_path.empty() || !m_changed) {
      return true;
    }

    entries   = selectStoredLocked();
    m_changed = false;
  }

  {
    const LowPriorityScope Low;

    if (util::replaceFile(m_path, serialize(entries))) {
      return true;
    }
  }

  // Try again the next time
  const dakt::scoped_lock Lock(m_mutex);
  m_changed = true;
  return false;
}

auto SwvkPipelineDatabase::size() const -> usize {
  const dakt::scoped_lock Lock(m_mutex);
  return m_entries.size();
}

auto SwvkPipelineDatabase::parseText(dakt::string_view text) -> dakt::vector<SwvkKnownPipeline> {
  constexpr int kDecimal = 10;

  if (parseNumber(takeLine(text), kDecimal) != kTextVersion) {
    return {};
  }

  dakt::vector<SwvkGraphicsPipelineStateInfo> states;
  dakt::vector<SwvkKnownPipeline>             result;

  while (!text.empty()) {
    dakt::string_view       line = takeLine(text);
    const dakt::string_view Kind = takeToken(line, ' ');

    if (Kind == "s") {
      const auto State = parseState(line);

      if (!State) {
        return {};
      }

      states.push_back(*State);
    } else if (Kind == "p") {
      const dakt::string_view Vs    = takeToken(line, ' ');
      const dakt::string_view Fs    = takeToken(line, ' ');
      const auto              Index = parseNumber(line, kDecimal);

      if (Vs.empty() || Fs.empty() || !Index || *Index >= states.size()) {
        return {};
      }

      result.push_back({.vs    = parseName(Vs),
                        .fs    = Fs == "-" ? dakt::string() : parseName(Fs),
                        .state = states[*Index]});
    } else if (!Kind.empty() && !Kind.starts_with('#')) {
      return {};
    }
  }

  return result;
}

void SwvkPipelineDatabase::load() {
  util::removeTemporaryFiles(m_path);

  const auto Data = util::readFile(m_path, kMaxFileSize);

  // There is no file yet
  if (!Data) {
    return;
  }

  CacheReader reader(*Data);

  const bool  bMagic  = reader.read<dakt::array<char, kMagic.size()>>() == kMagic;
  const auto  Version = reader.read<uint32t>();
  const auto  Size    = reader.read<uint32t>();

  if (!bMagic
      || Version
      < kOldestFormatVersion
      || Version
      > kFormatVersion
      || Size
      != uint32t{sizeof(SwvkGraphicsPipelineStateInfo)}) {
    Logger::warn("Pipeline database has another format. Starting with an empty one.");
    return;
  }

  const auto Checksum = reader.read<uint64t>();

  if (!reader.isValid() || computeChecksum(reader.remaining()) != Checksum) {
    Logger::warn("Pipeline database is damaged. Starting with an empty one.");
    return;
  }

  // The checksum matches, so everything else is as it was written
  const auto Session = reader.read<uint32t>();
  m_session          = Session + 1U;

  dakt::vector<dakt::string> names;

  for (auto i = reader.read<uint32t>(); i != 0U && reader.isValid(); i--) {
    names.push_back(reader.readString());
  }

  for (auto i = reader.read<uint32t>(); i != 0U && reader.isValid(); i--) {
    const auto Vs            = reader.read<uint32t>();
    const auto Fs            = reader.read<uint32t>();
    const auto LastUse       = reader.read<uint32t>();
    const auto LastAvailable = Version == kOldestFormatVersion ? Session : reader.read<uint32t>();
    const SwvkGraphicsPipelineStateInfo State = readState(reader);

    if (reader.isValid() && Vs < names.size() && Fs < names.size()) {
      static_cast<void>(addLocked({
       .pipeline      = {.vs = names[Vs], .fs = names[Fs], .state = State},
       .lastUse       = LastUse,
       .lastAvailable = LastAvailable
      }));
    }
  }

  Logger::info(str::format("Pipeline database: ", m_entries.size(), " pipelines"));
}

auto SwvkPipelineDatabase::addLocked(const Entry& entry) -> uint32t {
  const SwvkKnownPipeline& pipeline = entry.pipeline;
  const auto               Index    = static_cast<uint32t>(m_entries.size());
  const auto [Known, bIsNew]        = m_lookup.try_emplace(pipeline, Index);

  if (!bIsNew) {
    return Known->second;
  }

  m_entries.push_back(entry);
  m_shaders[pipeline.vs].pipelines.push_back(Index);

  if (!pipeline.fs.empty()) {
    m_shaders[pipeline.fs].pipelines.push_back(Index);
  }

  return Index;
}

auto SwvkPipelineDatabase::isAvailableLocked(const SwvkKnownPipeline& pipeline) const -> bool {
  const auto Exists = [this](const dakt::string& name) -> bool {
    const auto Entry = m_shaders.find(name);
    return Entry != m_shaders.end() && Entry->second.exists;
  };

  return Exists(pipeline.vs) && (pipeline.fs.empty() || Exists(pipeline.fs));
}

auto SwvkPipelineDatabase::selectStoredLocked() const -> dakt::vector<StoredEntry> {
  dakt::vector<uint32t> indices;

  for (uint32t i = 0U; i < m_entries.size(); i++) {
    const Entry& entry = m_entries[i];

    if (entry.lastUse != 0U && m_session - entry.lastAvailable <= kMaxMissedSessions) {
      indices.push_back(i);
    }
  }

  // What was used in this session comes first, and always fits, see addUse()
  if (indices.size() > m_capacity) {
    dakt::ranges::stable_sort(indices, dakt::greater<>(), [this](uint32t index) -> uint32t {
      return m_entries[index].lastUse;
    });
    indices.resize(m_capacity);
    dakt::ranges::sort(indices);
  }

  dakt::vector<StoredEntry> result;
  result.reserve(indices.size());

  for (const uint32t Index : indices) {
    const Entry& entry = m_entries[Index];
    result.push_back({.pipeline      = &entry.pipeline,
                      .lastUse       = entry.lastUse,
                      .lastAvailable = entry.lastAvailable});
  }

  return result;
}

auto SwvkPipelineDatabase::serialize(dakt::span<const StoredEntry> entries) const
  -> dakt::vector<dakt::byte> {
  dakt::vector<const dakt::string*>          names;
  dakt::unordered_map<dakt::string, uint32t> indices;

  const auto GetName = [&names, &indices](const dakt::string& name) -> uint32t {
    const auto [Entry, bIsNew] = indices.try_emplace(name, static_cast<uint32t>(names.size()));

    if (bIsNew) {
      names.push_back(&Entry->first);
    }

    return Entry->second;
  };

  CacheWriter pipelines;

  for (const StoredEntry& entry : entries) {
    pipelines.write(GetName(entry.pipeline->vs));
    pipelines.write(GetName(entry.pipeline->fs));
    pipelines.write(entry.lastUse);
    pipelines.write(entry.lastAvailable);
    writeState(pipelines, entry.pipeline->state);
  }

  CacheWriter content;
  content.write(m_session);
  content.write(static_cast<uint32t>(names.size()));

  for (const dakt::string* pName : names) {
    content.writeString(*pName);
  }

  content.write(static_cast<uint32t>(entries.size()));
  content.writeBytes(pipelines.data());

  CacheWriter file;
  file.write(kMagic);
  file.write(kFormatVersion);
  file.write(uint32t{sizeof(SwvkGraphicsPipelineStateInfo)});
  file.write(computeChecksum(content.data()));
  file.writeBytes(content.data());
  return {file.data().begin(), file.data().end()};
}

DAKTLIB_END_NAMESPACE_SWVK
