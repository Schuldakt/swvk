/// @file pipeline_database.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Remembers which pipelines were drawn with, so that they can be compiled before that
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_SWTOR_VK_PIPELINE_DATABASE_HXX
#define SWVK_SWTOR_VK_PIPELINE_DATABASE_HXX

#include <core/config>

#include <cstddef>
#include <deque>
#include <functional>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/hash.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief A graphics pipeline that was drawn with
///
/// Shaders are identified by their debug names, which contain a hash of the code.
struct SwvkKnownPipeline {
    dakt::string vs;
    /// Empty if there is no fragment shader
    dakt::string                  fs;
    SwvkGraphicsPipelineStateInfo state;

    [[nodiscard]] auto            eq(const SwvkKnownPipeline& other) const noexcept -> bool;

    [[nodiscard]] auto            hash() const noexcept -> usize;
};

/// @brief Changes the state of a pipeline as if its targets had been created with one sample
///
/// The result is the state that a draw has if only the targets are different: one sample, and
/// neither a sample mask nor alpha to coverage, which Direct3D 9 ignores without multisampling. The
/// sample count of the rasterizer stays, since it comes from a render state of the application.
/// @returns The state, unchanged if there are no more samples than one. Nothing for a state with
///          alpha to coverage: a draw tests alpha instead, with a function that is not known here.
[[nodiscard]] auto toSingleSampled(const SwvkGraphicsPipelineStateInfo& state) noexcept
  -> dakt::optional<SwvkGraphicsPipelineStateInfo>;

/// @brief Database of known pipelines
///
/// Contains the pipelines of earlier sessions, in the order in which they were first drawn with.
/// There are only names, hashes and state values in it, and no code of a shader. All methods can
/// be called from any thread.
///
/// The file is replaced as a whole when it is saved, so it is always complete. A file that is
/// damaged or of another version is ignored. If two processes use the same file, the one that saves
/// last wins.
///
/// Pipelines whose shaders are gone, because the application was updated, are never compiled. They
/// leave the file once their shaders were missing for @ref kMaxMissedSessions sessions.
class SwvkPipelineDatabase {

  public:
    /// Largest number of pipelines in the file. The ones that were not used for the longest time
    /// are dropped.
    static constexpr usize kDefaultCapacity     = 8'192U;

    /// For how many sessions in a row the shaders of a stored pipeline may be missing. A session
    /// that ends early does not create all of them.
    static constexpr uint32t kMaxMissedSessions = 20U;

    /// @brief Reads the file
    /// @param path Path of the file. If it is empty, nothing is stored.
    /// @param capacity Largest number of pipelines to store
    explicit SwvkPipelineDatabase(dakt::string path, usize capacity = kDefaultCapacity);

    /// @brief Adds pipelines that are known without having been used on this machine
    ///
    /// They come after the ones that are already known, and are only stored once they are used.
    void addSeed(dakt::span<const SwvkKnownPipeline> pipelines);

    /// @brief Notes that a shader exists
    ///
    /// Pipelines for which all shaders exist are returned by @ref takeNext, each one once.
    /// @param name Name of the shader
    /// @returns The number of pipelines that have become available
    [[nodiscard]] auto addShader(const dakt::string& name) -> usize;

    /// @returns Whether a known pipeline uses the shader
    [[nodiscard]] auto usesShader(const dakt::string& name) const -> bool;

    /// @brief Sets whether multisampled targets really have one sample
    ///
    /// If so, @ref takeNext returns every pipeline as @ref toSingleSampled changes it. The entries
    /// and the file stay as they are. Pipelines that were taken in the other form become available
    /// again.
    /// @returns The largest number of pipelines that have become available
    [[nodiscard]] auto setSingleSampled(bool isSingleSampled) -> usize;

    /// @brief Takes the available pipeline that was used the earliest
    ///
    /// Never returns the same one twice.
    /// @returns The pipeline, or nothing if none is left
    [[nodiscard]] auto takeNext() -> dakt::optional<SwvkKnownPipeline>;

    /// @brief Notes that a pipeline is used in this session
    ///
    /// Does nothing once the pipelines of this session alone fill the file.
    void addUse(const SwvkKnownPipeline& pipeline);

    /// @brief Writes the file if there is something new
    ///
    /// Other threads can use the database meanwhile, they do not wait for it.
    /// @returns @c false if there is something new, but writing failed
    auto save() -> bool;

    /// @returns The number of known pipelines
    [[nodiscard]] auto size() const -> usize;

    /// @brief Reads a list of pipelines in text form
    ///
    /// Lines starting with @c s contain a state: the words that are not 0, as @c index:value. Lines
    /// starting with @c p contain a pipeline: vertex shader, fragment shader or @c -, and the
    /// number of a state above it. A space in a name is written as @c _. The first line contains
    /// the format version.
    /// @returns The pipelines, empty if there is anything wrong with the text
    [[nodiscard]] static auto parseText(dakt::string_view text) -> dakt::vector<SwvkKnownPipeline>;

  private:
    struct Entry {
        SwvkKnownPipeline pipeline;
        /// Number of the last session that used the pipeline, 0 for none
        uint32t lastUse       = 0U;
        /// Number of the last session in which its shaders existed, 0 for none
        uint32t lastAvailable = 0U;
    };

    /// @brief An entry as it is stored. The pipeline belongs to the database and never changes.
    struct StoredEntry {
        const SwvkKnownPipeline* pipeline      = nullptr;
        uint32t                  lastUse       = 0U;
        uint32t                  lastAvailable = 0U;
    };

    struct Shader {
        bool exists = false;
        /// Indices of the pipelines that use the shader
        dakt::vector<uint32t> pipelines;
    };

    dakt::string  m_path;
    usize         m_capacity = 0U;

    mutable Mutex m_mutex;
    /// Keeps the order of writes, and is taken before the other one
    Mutex   m_save_mutex;

    uint32t m_session        = 1U;
    bool    m_changed        = false;
    /// Number of pipelines that were used in this session
    usize m_used_count       = 0U;
    /// See @ref setSingleSampled
    bool m_is_single_sampled = false;

    /// Entries are only ever added, and stay where they are
    dakt::deque<Entry>                                                m_entries;
    dakt::unordered_map<SwvkKnownPipeline, uint32t, SwvkHash, SwvkEq> m_lookup;
    dakt::unordered_map<dakt::string, Shader>                         m_shaders;

    /// What @ref takeNext has returned
    dakt::unordered_set<SwvkKnownPipeline, SwvkHash, SwvkEq> m_taken;

    /// Available pipelines, the first one on top
    dakt::priority_queue<uint32t, dakt::vector<uint32t>, dakt::greater<>> m_available;

    void                                                                  load();

    auto               addLocked(const Entry& entry) -> uint32t;

    [[nodiscard]] auto isAvailableLocked(const SwvkKnownPipeline& pipeline) const -> bool;

    /// @returns The entries to store, in their order
    [[nodiscard]] auto selectStoredLocked() const -> dakt::vector<StoredEntry>;

    [[nodiscard]] auto serialize(dakt::span<const StoredEntry> entries) const
      -> dakt::vector<dakt::byte>;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_PIPELINE_DATABASE_HXX
