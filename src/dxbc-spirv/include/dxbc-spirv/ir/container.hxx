/// @file container.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Storage for data that belongs to SSA definitions
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_CONTAINER_HXX
#define SWVK_DXBC_SPIRV_IR_CONTAINER_HXX

#include <core/config>

#include <array>
#include <cassert>
#include <memory>

#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pointer-stable container that is indexed by SSA definition
///
/// Stores data for the definitions of a shader, inside or outside of the builder. References to
/// elements stay valid when the container grows or is moved.
/// @tparam T Element type. New elements are value-initialized.
template <typename T> class Container {
  public:
    Container() {
      // The null definition is always valid
      addLayer();
    }

    ~Container()                                       = default;

    Container(const Container&)                        = delete;
    auto operator=(const Container&) -> Container&     = delete;

    /// @brief Moves the elements. The source can only be destroyed or assigned to afterwards.
    Container(Container&&) noexcept                    = default;
    auto operator=(Container&&) noexcept -> Container& = default;

    /// @returns Definition with the highest ID that the container has data for
    [[nodiscard]] auto getMaxValidDef() const noexcept -> SsaDef { return m_last_def; }

    /// @brief Allocates a new definition and storage for it
    auto allocSsaDef() -> SsaDef {
      const SsaDef Def(m_last_def.getId() + 1U);
      ensure(Def);
      return Def;
    }

    /// @brief Makes @p def the highest valid definition and ensures that there is space for it
    void ensure(SsaDef def) {
      while (layerIndex(def) >= m_layers.size()) {
        addLayer();
      }

      m_last_def = def;
    }

    /// @returns Element for a definition that the container has data for
    [[nodiscard]] auto at(SsaDef def) -> T& { return layer(def)[elementIndex(def)]; }
    [[nodiscard]] auto at(SsaDef def) const -> const T& { return layer(def)[elementIndex(def)]; }

    /// @returns Element for a definition. The container grows if it has no data for it.
    [[nodiscard]] auto operator[](SsaDef def) -> T& {
      if (def > m_last_def) {
        ensure(def);
      }

      return at(def);
    }

    /// @returns Element for a definition, or the one of the null definition if there is no data
    ///          for it
    [[nodiscard]] auto operator[](SsaDef def) const -> const T& {
      return at(def > m_last_def ? SsaDef() : def);
    }

  private:
    /// Small layers, so that short shaders do not pay for elements they never use
    static constexpr uint32t kLayerBits         = 8U;
    static constexpr usize   kLayerSize         = usize{1} << kLayerBits;
    static constexpr usize   kMaxEmbeddedLayers = 16U;

    using Layer                                 = dakt::array<T, kLayerSize>;

    SsaDef                                                   m_last_def;
    SmallVector<dakt::unique_ptr<Layer>, kMaxEmbeddedLayers> m_layers;

    void               addLayer() { m_layers.push_back(dakt::make_unique<Layer>()); }

    [[nodiscard]] auto layer(SsaDef def) const -> Layer& {
      assert(layerIndex(def) < m_layers.size());
      return *m_layers[layerIndex(def)];
    }

    [[nodiscard]] static constexpr auto layerIndex(SsaDef def) noexcept -> usize {
      return def.getId() >> kLayerBits;
    }

    [[nodiscard]] static constexpr auto elementIndex(SsaDef def) noexcept -> usize {
      return def.getId() & (kLayerSize - 1U);
    }
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_CONTAINER_HXX
