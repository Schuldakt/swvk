/// @file shader_cache.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief On-disk cache of converted shaders
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SHADER_CACHE_HXX
#define SWVK_SWTOR_VK_SHADER_CACHE_HXX

#include <core/config>

#include <atomic>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <unordered_map>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <util/file.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Shader cache
///
/// On-disk cache for shaders using the internal IR.
///
/// The implementation creates two files that can trivially grow by appending data to them: A
/// binary blob that contains the actual serialized IR as well as shader metadata, and a look-up
/// table. The table is read once, when the cache is first used; shaders that are added later are
/// found the next time the program runs.
///
/// There is one instance per process, which exists as long as something refers to it. The files
/// are opened for exclusive access, so a second process that uses the same ones runs without a
/// cache. All methods can be called from any thread.
class SwvkShaderCache {

  public:
    /// @brief Location of the cache files. All empty if there is none.
    struct FilePaths {
        dakt::string directory;
        dakt::string lutFile;
        dakt::string binFile;
        /// Used by @ref SwvkPipelineDatabase
        dakt::string pipelineFile;
        /// Used by @ref SwvkDriverCache
        dakt::string driverFile;
    };

    SwvkShaderCache(const SwvkShaderCache&)                    = delete;
    SwvkShaderCache(SwvkShaderCache&&)                         = delete;
    auto operator=(const SwvkShaderCache&) -> SwvkShaderCache& = delete;
    auto operator=(SwvkShaderCache&&) -> SwvkShaderCache&      = delete;

    void incRef() noexcept { m_use_count.fetch_add(1U); }

    /// @brief Decrements the reference count
    ///
    /// Releasing the last reference writes all shaders that are left to the cache files, which
    /// converts the ones that have not been used yet, and closes the files.
    void decRef() {
      if (m_use_count.fetch_sub(1U) == 1U) {
        freeInstance();
      }
    }

    /// @brief Looks up shader with matching name and options
    /// @param name Shader name
    /// @param createInfo Shader properties and compile options
    /// @returns Shader object, or null if the shader in question could not be found in the cache
    [[nodiscard]] auto lookupShader(const dakt::string&           name,
                                    const SwvkIrShaderCreateInfo& createInfo) -> Rc<SwvkIrShader>;

    /// @brief Writes shader to cache file
    ///
    /// The shader binary will be written asynchronously, together with others. This converts the
    /// shader if that has not happened by then.
    /// @param shader Shader to write to cache
    void addShader(Rc<SwvkIrShader> shader);

    /// @brief Determines cache file path based on current environment and executable
    ///
    /// The directory is @c SWVK_SHADER_CACHE_PATH, or @c swvk in the local application data.
    /// @returns File paths and file names for cache files
    [[nodiscard]] static auto getDefaultFilePaths() -> FilePaths;

    /// @brief Initializes shader cache
    /// @returns Shader cache instance
    [[nodiscard]] static auto getInstance() -> Rc<SwvkShaderCache>;

  private:
    struct Instance {
        Mutex             mutex;
        ConditionVariable cond;
        /// Changes whenever an instance is created or destroyed
        uint32t          version = 0U;
        SwvkShaderCache* cache   = nullptr;
    };

    static Instance instance;

    struct LutKey {
        dakt::string           name;
        SwvkIrShaderCreateInfo createInfo;

        [[nodiscard]] auto     hash() const noexcept -> usize;

        [[nodiscard]] auto     eq(const LutKey& other) const noexcept -> bool;
    };

    /// @brief Location of a shader in the binary file: the IR, and the metadata right after it
    struct LutEntry {
        uint64t offset       = 0U;
        uint32t binarySize   = 0U;
        uint32t metadataSize = 0U;
        /// Hash of both parts
        uint64t checksum     = 0U;
    };

    /// @brief What the cache can do. Each state includes the ones before it.
    enum class Status : uint8t {
      kUninitialized = 0U,
      kDisabled      = 1U,
      kOpenWriteOnly = 2U,
      kOpenReadWrite = 3U,
    };

    dakt::atomic<uint32t> m_use_count = {0U};

    FilePaths             m_file_paths;

    /// Protects both files. Every access holds it, since util::File is not thread-safe.
    Mutex                m_file_mutex;
    util::File           m_lut_file;
    util::File           m_bin_file;

    dakt::atomic<Status> m_status = {Status::kUninitialized};

    /// Protects the look-up table, which is only written to when the files are opened. Taken
    /// after the file mutex if both are needed.
    SharedMutex                                             m_lut_mutex;
    dakt::unordered_map<LutKey, LutEntry, SwvkHash, SwvkEq> m_lut;

    /// Protects the queue and the thread. Never held together with the others.
    Mutex             m_write_mutex;
    ConditionVariable m_write_cond;
    /// A null pointer stops the thread
    dakt::queue<Rc<SwvkIrShader>> m_write_queue;

    Thread                        m_writer;

    SwvkShaderCache();

    /// @brief Writes the remaining shaders and stops the thread
    ~SwvkShaderCache();

    /// @brief Opens the files if that has not happened yet
    /// @returns Whether the cache can do what @p status stands for
    auto ensureStatus(Status status) -> bool;

    auto initialize() -> Status;

    auto tryInitializeLocked() -> Status;

    auto openReadWriteLocked() -> bool;

    /// @brief Replaces the files with new ones
    auto openWriteOnlyLocked() -> bool;

    auto openFilesLocked(util::FileFlags flags) -> bool;

    /// @brief Reads the look-up table from its file
    /// @returns @c false if the files are damaged or from another version
    auto               parseLutLocked() -> bool;

    [[nodiscard]] auto findEntry(const LutKey& key) -> dakt::optional<LutEntry>;

    [[nodiscard]] auto loadCachedShaderLocked(const LutKey& key, const LutEntry& entry)
      -> Rc<SwvkIrShader>;

    void runWriter();

    /// @brief Waits for the next shader
    /// @param useTimeout Whether to give up after a while
    /// @returns The shader, null to stop, or nothing after the timeout
    auto popShader(bool useTimeout) -> dakt::optional<Rc<SwvkIrShader>>;

    /// @brief Converts shaders as necessary and appends them to the files
    auto writeShaders(dakt::span<const Rc<SwvkIrShader>> shaders) -> bool;

    void freeInstance();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SHADER_CACHE_HXX
