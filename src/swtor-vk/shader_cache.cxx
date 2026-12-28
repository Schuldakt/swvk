/// @file shader_cache.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief On-disk cache of converted shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <exception>
#include <format>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/include.hxx>
#include <swtor-vk/cache_file.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_cache.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <util/bit.hxx>
#include <util/env.hxx>
#include <util/file.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using cache_file::CacheReader;
using cache_file::CacheWriter;
using cache_file::computeChecksum;

/// Start of the look-up table. Upstream has "DXVK" there.
constexpr dakt::array<char, 4> kMagic      = {'S', 'W', 'V', 'K'};

/// Has to change with everything that makes existing files useless while the version of the
/// project stays the same: the layout of the files, the serialized IR and its meaning, the passes
/// that run before a shader is stored, and the flags and enums that are stored as numbers.
constexpr uint32t           kFormatVersion = 2U;

constexpr dakt::string_view kVersionString = SWVK_VERSION;

/// Number of shaders that are written together
constexpr usize kBatchSize                 = 32U;

/// How long to wait for more shaders before a smaller number of them is written. A game can end
/// its process without releasing the device, and what is not written by then is lost.
constexpr auto kBatchTimeout               = dakt::chrono::seconds(1);

/// The options are stored member by member. If this fails, there is a new one, which also has to be
/// part of SwvkIrShaderCreateInfo::eq() and hash(), and kFormatVersion has to change.
constexpr usize kStoredOptions             = 6U;
static_assert(sizeof(SwvkShaderOptions) == kStoredOptions * sizeof(uint32t));

void writeCreateInfo(CacheWriter& writer, const SwvkIrShaderCreateInfo& createInfo) {
  const SwvkShaderOptions& options = createInfo.options;

  writer.write(options.flags.raw());
  writer.write(options.spirv.raw());
  writer.write(options.maxUniformBufferSize);
  writer.write(options.maxUniformBufferCount);
  writer.write(options.builtInPushDataOffset);
  writer.write(options.minStorageBufferAlignment);
  writer.write(createInfo.flatShadingInputs);
}

auto readCreateInfo(CacheReader& reader) -> SwvkIrShaderCreateInfo {
  SwvkIrShaderCreateInfo createInfo;
  SwvkShaderOptions&     options    = createInfo.options;

  options.flags                     = SwvkShaderCompileFlags(reader.read<uint16t>());
  options.spirv                     = SwvkShaderSpirvFlags(reader.read<uint32t>());
  options.maxUniformBufferSize      = reader.read<uint32t>();
  options.maxUniformBufferCount     = reader.read<int32t>();
  options.builtInPushDataOffset     = reader.read<uint32t>();
  options.minStorageBufferAlignment = reader.read<uint32t>();
  createInfo.flatShadingInputs      = reader.read<uint32t>();
  return createInfo;
}

void writeShaderIo(CacheWriter& writer, const SwvkShaderIo& io) {
  writer.write(static_cast<uint8t>(io.getVarCount()));

  for (uint32t i = 0U; i < io.getVarCount(); i++) {
    const SwvkShaderIoVar& var = io.getVar(i);

    writer.write(var.builtIn);
    writer.write(var.location);
    writer.write(var.componentIndex);
    writer.write(var.componentCount);
    writer.write(static_cast<uint8t>(var.isPatchConstant));
    writer.write(var.semanticIndex);
    writer.writeString(var.semanticName);
  }
}

auto readShaderIo(CacheReader& reader) -> SwvkShaderIo {
  SwvkShaderIo io;

  for (uint32t i = reader.read<uint8t>(); i != 0U; i--) {
    SwvkShaderIoVar var;
    var.builtIn         = reader.read<spv::BuiltIn>();
    var.location        = reader.read<uint8t>();
    var.componentIndex  = reader.read<uint8t>();
    var.componentCount  = reader.read<uint8t>();
    var.isPatchConstant = reader.read<uint8t>() != 0U;
    var.semanticIndex   = reader.read<uint32t>();
    var.semanticName    = reader.readString();

    io.add(dakt::move(var));
  }

  return io;
}

void writeMetadata(CacheWriter& writer, const SwvkShaderMetadata& metadata) {
  writer.write(metadata.stage);
  writer.write(metadata.flags.raw());
  writer.write(metadata.specConstantMask);
  writeShaderIo(writer, metadata.inputs);
  writeShaderIo(writer, metadata.outputs);
  writer.write(metadata.inputTopology);
  writer.write(metadata.outputTopology);
  writer.write(metadata.flatShadingInputs);
  writer.write(metadata.patchVertexCount);
}

auto readMetadata(CacheReader& reader) -> SwvkShaderMetadata {
  SwvkShaderMetadata metadata;
  metadata.stage             = reader.read<VkShaderStageFlagBits>();
  metadata.flags             = SwvkShaderFlags(reader.read<uint16t>());
  metadata.specConstantMask  = reader.read<uint32t>();
  metadata.inputs            = readShaderIo(reader);
  metadata.outputs           = readShaderIo(reader);
  metadata.inputTopology     = reader.read<VkPrimitiveTopology>();
  metadata.outputTopology    = reader.read<VkPrimitiveTopology>();
  metadata.flatShadingInputs = reader.read<uint32t>();
  metadata.patchVertexCount  = reader.read<uint32t>();
  return metadata;
}

void writeBinding(CacheWriter& writer, const SwvkShaderBinding& binding) {
  writer.write(static_cast<uint32t>(binding.getStageMask()));
  writer.write(binding.getSet());
  writer.write(binding.getBinding());
}

auto readBinding(CacheReader& reader) -> SwvkShaderBinding {
  const auto Stages  = reader.read<uint32t>();
  const auto Set     = reader.read<uint32t>();
  const auto Binding = reader.read<uint32t>();
  return {Stages, Set, Binding};
}

void writeLayout(CacheWriter& writer, const SwvkPipelineLayoutBuilder& layout) {
  writer.write(uint32t{layout.getStageMask()});
  writer.write(layout.getPushDataMask());

  for (const uint32t Index : bit::BitMask(layout.getPushDataMask())) {
    writer.write(layout.getPushDataBlock(Index));
  }

  writer.write(static_cast<uint32t>(layout.getBindings().size()));
  writer.writeBytes(dakt::as_bytes(layout.getBindings()));

  writer.write(layout.getSamplerHeapBindingCount());

  for (uint32t i = 0U; i < layout.getSamplerHeapBindingCount(); i++) {
    writeBinding(writer, layout.getSamplerHeapBinding(i));
  }

  writer.write(layout.getSpecDataBindingCount());

  for (uint32t i = 0U; i < layout.getSpecDataBindingCount(); i++) {
    writeBinding(writer, layout.getSpecDataBinding(i));
  }
}

/// @brief Counts down the entries of a list, but stops when the data ends
auto readNext(const CacheReader& reader, uint32t& count) noexcept -> bool {
  return count-- != 0U && reader.isValid();
}

auto readLayout(CacheReader& reader) -> SwvkPipelineLayoutBuilder {
  SwvkPipelineLayoutBuilder layout(reader.read<uint32t>());

  for (uint32t i = dakt::popcount(reader.read<uint32t>()); readNext(reader, i);) {
    layout.addPushData(reader.read<SwvkPushDataBlock>());
  }

  for (auto i = reader.read<uint32t>(); readNext(reader, i);) {
    const auto Descriptor = reader.read<SwvkShaderDescriptor>();
    layout.addBindings(dakt::span(&Descriptor, 1U));
  }

  for (auto i = reader.read<uint32t>(); readNext(reader, i);) {
    layout.addSamplerHeap(readBinding(reader));
  }

  for (auto i = reader.read<uint32t>(); readNext(reader, i);) {
    layout.addSpecDataBuffer(readBinding(reader));
  }

  return layout;
}

} // namespace

SwvkShaderCache::Instance SwvkShaderCache::instance;

auto                      SwvkShaderCache::LutKey::hash() const noexcept -> usize {
  SwvkHashState state;
  state.add(bit::fnv1aHash(name.data(), name.size()));
  state.add(createInfo.hash());
  return state.value();
}

auto SwvkShaderCache::LutKey::eq(const LutKey& other) const noexcept -> bool {
  return name == other.name && createInfo.eq(other.createInfo);
}

SwvkShaderCache::SwvkShaderCache()
    : m_file_paths(getDefaultFilePaths()) {
}

SwvkShaderCache::~SwvkShaderCache() {
  try {
    if (m_writer.joinable()) {
      {
        const dakt::scoped_lock Lock(m_write_mutex);
        m_write_queue.emplace();
        m_write_cond.notifyOne();
      }

      m_writer.join();
    }
  } catch (...) {
    dakt::terminate();
  }
}

auto SwvkShaderCache::lookupShader(const dakt::string&           name,
                                   const SwvkIrShaderCreateInfo& createInfo) -> Rc<SwvkIrShader> {
  if (!ensureStatus(Status::kOpenReadWrite)) {
    return nullptr;
  }

  const LutKey Key{.name = name, .createInfo = createInfo};
  const auto   Entry  = findEntry(Key);
  const bool   bDebug = Logger::logLevel() <= LogLevel::kDebug;

  if (!Entry) {
    if (bDebug) {
      Logger::debug(str::format("Shader cache miss: ", name));
    }

    return nullptr;
  }

  if (bDebug) {
    Logger::debug(str::format("Shader cache hit: ",
                              name,
                              " (offset: ",
                              Entry->offset,
                              ", size: ",
                              Entry->binarySize,
                              ", metadata: ",
                              Entry->metadataSize,
                              ")"));
  }

  const dakt::scoped_lock Lock(m_file_mutex);

  // Another thread may have found the files to be damaged in the meantime, and replaced them
  if (m_status.load() != Status::kOpenReadWrite) {
    return nullptr;
  }

  Rc<SwvkIrShader> shader = loadCachedShaderLocked(Key, *Entry);

  if (shader == nullptr) {
    Logger::warn(str::format("Failed to load cached shader ", name));

    {
      const dakt::scoped_lock LutLock(m_lut_mutex);
      m_lut.clear();
    }

    if (openWriteOnlyLocked()) {
      m_status.store(Status::kOpenWriteOnly);
    } else {
      Logger::warn("Failed to re-initialize shader cache");
      m_status.store(Status::kDisabled);
    }
  }

  return shader;
}

void SwvkShaderCache::addShader(Rc<SwvkIrShader> shader) {
  if (!ensureStatus(Status::kOpenWriteOnly)) {
    return;
  }

  if (findEntry({.name = shader->debugName(), .createInfo = shader->getShaderCreateInfo()})) {
    return;
  }

  const dakt::scoped_lock Lock(m_write_mutex);
  m_write_queue.push(dakt::move(shader));
  m_write_cond.notifyOne();

  if (!m_writer.joinable()) {
    m_writer = Thread([this]() -> void { runWriter(); });
  }
}

auto SwvkShaderCache::ensureStatus(Status status) -> bool {
  Status current = m_status.load();

  if (current == Status::kUninitialized) {
    current = initialize();
  }

  return current >= status;
}

auto SwvkShaderCache::initialize() -> Status {
  const dakt::scoped_lock Lock(m_file_mutex);
  Status                  status = m_status.load();

  if (status == Status::kUninitialized) {
    status = tryInitializeLocked();
    m_status.store(status);
  }

  return status;
}

auto SwvkShaderCache::tryInitializeLocked() -> Status {
  if (m_file_paths.directory.empty()) {
    Logger::warn("No path found for shader cache, consider setting SWVK_SHADER_CACHE_PATH.");
    return Status::kDisabled;
  }

  if (openReadWriteLocked() && parseLutLocked()) {
    return Status::kOpenReadWrite;
  }

  return openWriteOnlyLocked() ? Status::kOpenWriteOnly : Status::kDisabled;
}

auto SwvkShaderCache::openFilesLocked(util::FileFlags flags) -> bool {
  const dakt::string Path = m_file_paths.directory + env::kPlatformDirSlash;

  // Leave the table alone if another process has the binary file, since this may truncate it
  return m_bin_file.open(Path + m_file_paths.binFile, flags)
         && m_lut_file.open(Path + m_file_paths.lutFile, flags);
}

auto SwvkShaderCache::openReadWriteLocked() -> bool {
  using enum util::FileFlag;

  if (!openFilesLocked({kAllowRead, kAllowWrite, kExclusive})) {
    return false;
  }

  Logger::info(str::format(
    "Found cache file: ", m_file_paths.directory, env::kPlatformDirSlash, m_file_paths.binFile));
  return true;
}

auto SwvkShaderCache::openWriteOnlyLocked() -> bool {
  using enum util::FileFlag;

  // Didn't have a lot of success so far, nuke the files and retry
  const util::FileFlags Flags(kAllowWrite, kTruncate, kExclusive);

  if (!openFilesLocked(Flags)) {
    if (!env::createDirectory(m_file_paths.directory)) {
      Logger::warn(str::format("Failed to create directory: ", m_file_paths.directory));
      return false;
    }

    if (!openFilesLocked(Flags)) {
      const dakt::string& name = m_bin_file ? m_file_paths.lutFile : m_file_paths.binFile;

      Logger::warn(str::format("Failed to create ",
                               m_file_paths.directory,
                               env::kPlatformDirSlash,
                               name,
                               ", disabling cache"));
      return false;
    }
  }

  Logger::info(str::format(
    "Created cache file: ", m_file_paths.directory, env::kPlatformDirSlash, m_file_paths.binFile));

  CacheWriter header;
  header.write(kMagic);
  header.write(kFormatVersion);
  header.writeString(kVersionString);

  if (!m_lut_file.append(header.data())) {
    Logger::warn("Failed to write cache header.");
    return false;
  }

  return true;
}

auto SwvkShaderCache::parseLutLocked() -> bool {
  constexpr uint64t        kKiB     = 1ULL << 10U;
  constexpr uint64t        kMiB     = 1ULL << 20U;
  constexpr uint64t        kDecimal = 10U;

  dakt::vector<dakt::byte> data(m_lut_file.size());

  if (!m_lut_file.read(0U, data)) {
    Logger::warn("Failed to read cache look-up table.");
    return false;
  }

  CacheReader reader(data);

  // Do not look at anything else in files of another program or format
  if (reader.read<dakt::array<char, kMagic.size()>>()
      != kMagic
      || reader.read<uint32t>()
      != kFormatVersion) {
    Logger::warn("Cache file has another format. Discarding old cache.");
    return false;
  }

  const dakt::string Version = reader.readString();

  if (!reader.isValid()) {
    Logger::warn("Failed to parse cache file header.");
    return false;
  }

  if (Version != kVersionString) {
    Logger::warn(str::format("Cache was created with SWVK version ",
                             Version,
                             ", but current version is ",
                             kVersionString,
                             ". Discarding old cache."));
    return false;
  }

  const dakt::scoped_lock Lock(m_lut_mutex);

  while (!reader.isAtEnd()) {
    LutKey key;
    key.name       = reader.readString();
    key.createInfo = readCreateInfo(reader);

    LutEntry entry;
    entry.offset       = reader.read<uint64t>();
    entry.binarySize   = reader.read<uint32t>();
    entry.metadataSize = reader.read<uint32t>();
    entry.checksum     = reader.read<uint64t>();

    if (!reader.isValid()) {
      Logger::warn("Failed to parse cache look-up table.");
      m_lut.clear();
      return false;
    }

    m_lut.insert_or_assign(dakt::move(key), entry);
  }

  const uint64t CacheSize = m_bin_file.size();

  if (CacheSize >= kMiB) {
    const uint64t Tenths = (kDecimal * CacheSize) / kMiB;
    Logger::info(str::format(
      "Cache: ", m_lut.size(), " shaders (", Tenths / kDecimal, '.', Tenths % kDecimal, " MB)"));
  } else {
    Logger::info(str::format("Cache: ", m_lut.size(), " shaders (", CacheSize / kKiB, " kB)"));
  }

  return true;
}

auto SwvkShaderCache::findEntry(const LutKey& key) -> dakt::optional<LutEntry> {
  const dakt::shared_lock Lock(m_lut_mutex);
  const auto              Entry = m_lut.find(key);
  return Entry != m_lut.end() ? dakt::optional(Entry->second) : dakt::nullopt;
}

auto SwvkShaderCache::loadCachedShaderLocked(const LutKey& key, const LutEntry& entry)
  -> Rc<SwvkIrShader> {
  const uint64t FileSize = m_bin_file.size();
  const uint64t Size     = uint64t{entry.binarySize} + entry.metadataSize;

  // Check before allocating memory, since the look-up table itself has no checksum
  if (entry.offset > FileSize || Size > FileSize - entry.offset) {
    Logger::warn("Cached shader is outside of the cache file");
    return nullptr;
  }

  dakt::vector<uint8t> data(Size);
  const auto           Bytes = dakt::as_writable_bytes(dakt::span(data));

  if (!m_bin_file.read(entry.offset, Bytes)) {
    Logger::warn("Failed to read cached shader");
    return nullptr;
  }

  if (entry.checksum != computeChecksum(Bytes)) {
    Logger::warn("Checksum mismatch for cached shader");
    return nullptr;
  }

  CacheReader               reader(Bytes.subspan(entry.binarySize));
  SwvkShaderMetadata        metadata = readMetadata(reader);
  SwvkPipelineLayoutBuilder layout   = readLayout(reader);

  if (!reader.isValid()) {
    Logger::warn("Failed to read cached shader metadata");
    return nullptr;
  }

  // What is left is the IR
  data.resize(entry.binarySize);

  return makeRc<SwvkIrShader>(
    key.name, key.createInfo, dakt::move(metadata), dakt::move(layout), dakt::move(data));
}

void SwvkShaderCache::runWriter() {
  env::setThreadName("swvk-cache");

  try {
    dakt::vector<Rc<SwvkIrShader>> shaders;
    bool                           stop = false;

    while (!stop) {
      dakt::optional<Rc<SwvkIrShader>> shader = popShader(!shaders.empty());
      const bool                       bIdle  = !shader;
      stop                                    = !bIdle && *shader == nullptr;

      if (!bIdle && !stop) {
        shaders.push_back(dakt::move(*shader));
      }

      if (stop || bIdle || shaders.size() == kBatchSize) {
        if (!writeShaders(shaders)) {
          Logger::error("Failed to write cache file.");
          m_status.store(Status::kDisabled);
          return;
        }

        shaders.clear();
      }
    }
  } catch (const dakt::exception& error) {
    Logger::error(str::format("Failed to write cache file: ", error.what()));
    m_status.store(Status::kDisabled);
  }
}

auto SwvkShaderCache::popShader(bool useTimeout) -> dakt::optional<Rc<SwvkIrShader>> {
  dakt::unique_lock<Mutex> lock(m_write_mutex);
  const auto               HasShader = [this]() -> bool { return !m_write_queue.empty(); };

  if (!useTimeout) {
    m_write_cond.wait(lock, HasShader);
  } else if (!m_write_cond.waitFor(lock, kBatchTimeout, HasShader)) {
    return dakt::nullopt;
  }

  Rc<SwvkIrShader> shader = dakt::move(m_write_queue.front());
  m_write_queue.pop();
  return shader;
}

auto SwvkShaderCache::writeShaders(dakt::span<const Rc<SwvkIrShader>> shaders) -> bool {
  CacheWriter binaries;

  struct Entry {
      LutKey   key;
      LutEntry entry;
  };

  dakt::vector<Entry> entries;
  entries.reserve(shaders.size());

  // This may convert shaders, which takes long. Do not let threads that look for shaders wait for
  // it.
  for (const Rc<SwvkIrShader>& shader : shaders) {
    CacheWriter binary;

    try {
      const auto Ir = shader->getSerializedIr();
      binary.writeBytes(dakt::as_bytes(Ir));
      writeMetadata(binary, shader->getShaderMetadata());
      writeLayout(binary, shader->getLayout());

      entries.push_back({
       .key = {.name = shader->debugName(), .createInfo = shader->getShaderCreateInfo()},
       .entry =
         {
               .offset       = binaries.data().size(),
               .binarySize   = static_cast<uint32t>(Ir.size()),
               .metadataSize = static_cast<uint32t>(binary.data().size() - Ir.size()),
               .checksum     = computeChecksum(binary.data()),
               },
      });
    } catch (const dakt::exception& error) {
      // Whoever uses the shader will see the same error
      Logger::warn(str::format("Not caching shader ", shader->debugName(), ": ", error.what()));
      continue;
    }

    binaries.writeBytes(binary.data());
  }

  const dakt::scoped_lock Lock(m_file_mutex);
  const uint64t           Offset = m_bin_file.size();

  CacheWriter             lut;

  for (const Entry& entry : entries) {
    lut.writeString(entry.key.name);
    writeCreateInfo(lut, entry.key.createInfo);
    lut.write(Offset + entry.entry.offset);
    lut.write(entry.entry.binarySize);
    lut.write(entry.entry.metadataSize);
    lut.write(entry.entry.checksum);
  }

  // The binaries come first, so that the table never refers to something that is not there
  return m_bin_file.append(binaries.data())
         && m_bin_file.flush()
         && m_lut_file.append(lut.data())
         && m_lut_file.flush();
}

auto SwvkShaderCache::getDefaultFilePaths() -> FilePaths {
  dakt::string directory = env::getEnvVar("SWVK_SHADER_CACHE_PATH");

  if (directory.empty()) {
    directory = env::getEnvVar("LOCALAPPDATA");

    if (directory.empty()) {
      return {};
    }

    directory += env::kPlatformDirSlash;
    directory += "swvk";
  }

  // Determine file name based on the actual executable, including the containing directory
  const dakt::string ExePath = env::getExePath();

  if (ExePath.empty()) {
    return {};
  }

  usize pathStart = ExePath.find_last_of(env::kPlatformDirSlash);

  if (pathStart != dakt::string::npos && pathStart != 0U) {
    pathStart = ExePath.find_last_of(env::kPlatformDirSlash, pathStart - 1U);
  }

  if (pathStart == dakt::string::npos) {
    pathStart = 0U;
  }

  uint64t hash = bit::fnv1aInit();

  for (const char cChar : dakt::string_view(ExePath).substr(pathStart)) {
    hash = bit::fnv1aIter(hash, static_cast<uint8t>(cChar));
  }

  const dakt::string BaseName = dakt::format("{:016x}", hash);

  return {
   .directory    = dakt::move(directory),
   .lutFile      = BaseName + ".swvk.lut",
   .binFile      = BaseName + ".swvk.bin",
   .pipelineFile = BaseName + ".swvk.pipelines",
   .driverFile   = BaseName + ".swvk.driver",
  };
}

auto SwvkShaderCache::getInstance() -> Rc<SwvkShaderCache> {
  dakt::unique_lock<Mutex> lock(instance.mutex);

  while (instance.cache != nullptr) {
    uint32t useCount = instance.cache->m_use_count.load();

    while (useCount != 0U) {
      // Try to acquire reference from a non-zero ref count to ensure the object doesn't get
      // destroyed in the meantime
      if (instance.cache->m_use_count.compare_exchange_strong(useCount, useCount + 1U)) {
        return Rc<SwvkShaderCache>::unsafeCreate(instance.cache);
      }
    }

    // If the ref count is zero, don't try to revive the object to avoid weird data races.
    // Instead, wait for the object to get torn down and potentially recreated by another thread.
    // Can't compare the pointers directly since a new cache might get the exact same pointer.
    instance.cond.wait(
      lock, [Version = instance.version]() -> bool { return instance.version != Version; });
  }

  Rc<SwvkShaderCache> result(new SwvkShaderCache());

  instance.cache    = result.ptr();
  instance.version += 1U;
  // All of them, since the ones that get the new instance do not wake up anyone else
  instance.cond.notifyAll();
  return result;
}

void SwvkShaderCache::freeInstance() {
  const dakt::scoped_lock Lock(instance.mutex);

  if (instance.cache == this) {
    instance.cache    = nullptr;
    instance.version += 1U;
    instance.cond.notifyAll();
  }

  // Keep lock, we want to ensure all files are unlocked before any other thread can recreate the
  // shader cache
  delete this;
}

DAKTLIB_END_NAMESPACE_SWVK
