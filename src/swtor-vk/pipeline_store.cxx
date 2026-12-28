/// @file pipeline_store.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Connects the pipelines of a device with what is known about them from earlier sessions
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/driver_cache.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/pipeline_database.hxx>
#include <swtor-vk/pipeline_store.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_cache.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// How long to collect changes before they are written
constexpr auto kWriteDelay = dakt::chrono::seconds(2);

/// When to try again if the database cannot be written
constexpr auto kRetryDelay = dakt::chrono::seconds(60);

/// @returns Path of a file in the cache folder. Empty if there is none.
auto getFilePath(dakt::string SwvkShaderCache::FilePaths::* file) -> dakt::string {
  const SwvkShaderCache::FilePaths Paths = SwvkShaderCache::getDefaultFilePaths();

  if (Paths.directory.empty()) {
    return {};
  }

  return Paths.directory + env::kPlatformDirSlash + Paths.*file;
}

auto getName(const Rc<SwvkShader>& shader) -> dakt::string {
  return shader != nullptr ? shader->debugName() : dakt::string();
}

} // namespace

SwvkPipelineStore::SwvkPipelineStore(SwvkDevice* device, dakt::function<void()> idleCallback)
    : m_database(getFilePath(&SwvkShaderCache::FilePaths::pipelineFile))
    , m_driver_cache(device, getFilePath(&SwvkShaderCache::FilePaths::driverFile))
    , m_idle_callback(dakt::move(idleCallback)) {
}

SwvkPipelineStore::~SwvkPipelineStore() {
  try {
    if (m_writer.joinable()) {
      {
        const dakt::scoped_lock Lock(m_mutex);
        m_stop = true;
        m_cond.notifyOne();
      }

      m_priority.hurry();
      m_writer.join();
    }
  } catch (...) {
    dakt::terminate();
  }
}

auto SwvkPipelineStore::isEnabled() -> bool {
  return env::getEnvVar("SWVK_SHADER_CACHE") != "0";
}

void SwvkPipelineStore::addSeed(dakt::string_view text) {
  const dakt::vector<SwvkKnownPipeline> Pipelines = SwvkPipelineDatabase::parseText(text);

  if (Pipelines.empty() && !text.empty()) {
    Logger::warn("The list of known pipelines cannot be read");
  }

  m_database.addSeed(Pipelines);
}

auto SwvkPipelineStore::addShader(const Rc<SwvkShader>& shader) -> usize {
  dakt::string name = shader->debugName();

  // The shader has to be there before anybody can take a pipeline that uses it
  {
    const dakt::scoped_lock Lock(m_mutex);
    m_shaders.insert_or_assign(name, shader);
  }

  return m_database.addShader(name);
}

auto SwvkPipelineStore::usesShader(SwvkShader& shader) const -> bool {
  return m_database.usesShader(shader.debugName());
}

auto SwvkPipelineStore::takeNext() -> dakt::optional<Pipeline> {
  const auto Known = m_database.takeNext();

  if (!Known) {
    return dakt::nullopt;
  }

  const dakt::scoped_lock Lock(m_mutex);

  Pipeline                result;
  result.shaders.vs = m_shaders.at(Known->vs);
  result.state      = Known->state;

  if (!Known->fs.empty()) {
    result.shaders.fs = m_shaders.at(Known->fs);
  }

  return result;
}

void SwvkPipelineStore::addUse(const SwvkGraphicsPipelineShaders&   shaders,
                               const SwvkGraphicsPipelineStateInfo& state) {
  // Called while drawing, so leave the work to the other thread
  const dakt::scoped_lock Lock(m_mutex);
  m_uses.push_back({.shaders = shaders, .state = state});
  startWriterLocked();
}

void SwvkPipelineStore::notifyCompiled() {
  const dakt::scoped_lock Lock(m_mutex);

  // The thread knows when to write, so do not wake it up for every pipeline
  if (m_schedule.add(dakt::chrono::steady_clock::now())) {
    startWriterLocked();
  }
}

void SwvkPipelineStore::notifyIdle() {
  const dakt::scoped_lock Lock(m_mutex);
  m_is_idle = true;
  startWriterLocked();
}

void SwvkPipelineStore::startWriterLocked() {
  if (!m_writer.joinable()) {
    m_writer = Thread([this]() -> void { runWriter(); });
  }

  m_cond.notifyOne();
}

void SwvkPipelineStore::runWriter() {
  env::setThreadName("swvk-store");

  // Only writing the files has a low priority. Threads that draw or create shaders need the locks.
  this_thread::setBackground();

  const BackgroundWork Work(m_priority);
  bool                 stop = false;

  while (!stop) {
    stop = waitForWork();

    try {
      write(stop);
    } catch (const dakt::exception& error) {
      Logger::error(str::format("Failed to store pipelines: ", error.what()));
    }
  }
}

auto SwvkPipelineStore::waitForWork() -> bool {
  dakt::unique_lock lock(m_mutex);

  while (!m_stop && m_uses.empty() && !m_is_idle) {
    auto deadline = m_schedule.nextWrite();

    if (m_retry && (!deadline || *m_retry < *deadline)) {
      deadline = m_retry;
    }

    if (!deadline) {
      m_cond.wait(lock);
    } else if (m_cond.waitUntil(lock, *deadline) == dakt::cv_status::timeout) {
      return m_stop;
    }
  }

  // More is likely to follow
  return m_cond.waitFor(lock, kWriteDelay, [this]() noexcept -> bool { return m_stop; });
}

void SwvkPipelineStore::write(bool isLast) {
  using Clock = dakt::chrono::steady_clock;

  dakt::vector<Pipeline> uses;
  bool                   isIdle       = false;
  bool                   writesDriver = isLast;

  {
    const dakt::scoped_lock Lock(m_mutex);
    const auto              Now  = Clock::now();
    const auto              Next = m_schedule.nextWrite();

    uses                         = dakt::exchange(m_uses, {});
    isIdle                       = dakt::exchange(m_is_idle, false);
    writesDriver                 = writesDriver || (Next && *Next <= Now);
    m_retry.reset();

    if (writesDriver) {
      m_schedule.begin(Now);
    }
  }

  for (const Pipeline& pipeline : uses) {
    m_database.addUse({.vs    = getName(pipeline.shaders.vs),
                       .fs    = getName(pipeline.shaders.fs),
                       .state = pipeline.state});
  }

  // The first device that has something to write creates the folder. If that does not work, writing
  // fails.
  static_cast<void>(env::createDirectory(SwvkShaderCache::getDefaultFilePaths().directory));

  if (!m_database.save()) {
    warn("Failed to write the pipeline database");

    const dakt::scoped_lock Lock(m_mutex);
    m_retry = Clock::now() + kRetryDelay;
  }

  if (isIdle) {
    m_idle_callback();
  }

  if (writesDriver) {
    const bool bWritten = m_driver_cache.save();

    if (!bWritten) {
      warn("Failed to write the pipeline cache of the driver");
    }

    const dakt::scoped_lock Lock(m_mutex);
    m_schedule.end(Clock::now(), bWritten);
  }
}

void SwvkPipelineStore::warn(dakt::string_view message) {
  if (!dakt::exchange(m_has_warned, true)) {
    Logger::warn(dakt::string(message));
  }
}

DAKTLIB_END_NAMESPACE_SWVK
