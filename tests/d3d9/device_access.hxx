/// @file device_access.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lets tests look at what the Direct3D 9 device tracks about its state
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_D3D9_DEVICE_ACCESS_HXX
#define SWVK_TESTS_D3D9_DEVICE_ACCESS_HXX

#include <core/config>

#include <array>
#include <functional>
#include <utility>

#include <d3d9/constant_buffer.hxx>
#include <d3d9/constant_set.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/spec_data.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkContext;

// See <support/context_access.hxx> for how this works. Include this in only one source file of a
// program.
namespace test::d3d9 {

/// @brief Defines the function that a tag declares
template <typename Tag, auto Pointer> struct Expose {
    friend auto memberOf(Tag /*tag*/) noexcept -> decltype(Pointer) { return Pointer; }
};

struct Dirty {
    using Type = D3D9DeviceDirtyFlags D3D9DeviceEx::*;
    friend auto                       memberOf(Dirty tag) noexcept -> Type;
};

struct Textures {
    using Type = D3D9TextureSlotTracking D3D9DeviceEx::*;
    friend auto                          memberOf(Textures tag) noexcept -> Type;
};

struct Targets {
    using Type = D3D9RtSlotTracking D3D9DeviceEx::*;
    friend auto                     memberOf(Targets tag) noexcept -> Type;
};

struct Streams {
    using Type = D3D9VbSlotTracking D3D9DeviceEx::*;
    friend auto                     memberOf(Streams tag) noexcept -> Type;
};

struct Constants {
    using Type = dakt::array<D3D9ConstantSets, 2> D3D9DeviceEx::*;
    friend auto                                   memberOf(Constants tag) noexcept -> Type;
};

struct ConstantBuffers {
    using Type = dakt::array<D3D9ConstantBuffer, kD3D9ConstantBufferCount> D3D9DeviceEx::*;
    friend auto memberOf(ConstantBuffers tag) noexcept -> Type;
};

struct PushData {
    using Type = D3D9PushData D3D9DeviceEx::*;
    friend auto               memberOf(PushData tag) noexcept -> Type;
};

struct SpecData {
    using Type = D3D9SpecData D3D9DeviceEx::*;
    friend auto               memberOf(SpecData tag) noexcept -> Type;
};

struct UpdateConstants {
    using Type = void (D3D9DeviceEx::*)(D3D9ShaderType);
    friend auto       memberOf(UpdateConstants tag) noexcept -> Type;
};

struct UpdateClipPlanes {
    using Type = void (D3D9DeviceEx::*)();
    friend auto       memberOf(UpdateClipPlanes tag) noexcept -> Type;
};

struct UpdateFog {
    using Type = void (D3D9DeviceEx::*)();
    friend auto       memberOf(UpdateFog tag) noexcept -> Type;
};

struct UpdatePointMode {
    using Type = void (D3D9DeviceEx::*)(bool);
    friend auto       memberOf(UpdatePointMode tag) noexcept -> Type;
};

struct ApplyDlaaActivity {
    using Type = void (D3D9DeviceEx::*)(bool);
    friend auto       memberOf(ApplyDlaaActivity tag) noexcept -> Type;
};

/// @brief A command of the test
using Command = dakt::function<void(SwvkContext*)>;

struct EmitCommand {
    using Type = void (D3D9DeviceEx::*)(Command);
    friend auto       memberOf(EmitCommand tag) noexcept -> Type;
};

template struct Expose<Dirty, &D3D9DeviceEx::m_dirty>;
template struct Expose<Textures, &D3D9DeviceEx::m_texture_slot_tracking>;
template struct Expose<Targets, &D3D9DeviceEx::m_rt_slot_tracking>;
template struct Expose<Streams, &D3D9DeviceEx::m_vb_slot_tracking>;
template struct Expose<Constants, &D3D9DeviceEx::m_consts>;
template struct Expose<ConstantBuffers, &D3D9DeviceEx::m_constant_buffers>;
template struct Expose<PushData, &D3D9DeviceEx::m_push_data>;
template struct Expose<SpecData, &D3D9DeviceEx::m_spec_data>;
template struct Expose<UpdateConstants, &D3D9DeviceEx::updateShaderConstants>;
template struct Expose<UpdateClipPlanes, &D3D9DeviceEx::updateClipPlanes>;
template struct Expose<UpdateFog, &D3D9DeviceEx::updateFog>;
template struct Expose<UpdatePointMode, &D3D9DeviceEx::updatePointMode>;
template struct Expose<ApplyDlaaActivity, &D3D9DeviceEx::applyDlaaActivity>;

template struct Expose<EmitCommand, &D3D9DeviceEx::emitCs<true, Command>>;

/// @brief The private parts of a device that belong to its state
class Access {

  public:
    explicit Access(D3D9DeviceEx* device) noexcept
        : m_device(device) {}

    [[nodiscard]] auto dirty() const noexcept -> D3D9DeviceDirtyFlags& {
      return m_device->*memberOf(Dirty{});
    }

    /// @returns The dirty flags since the last call
    [[nodiscard]] auto takeDirty() const noexcept -> D3D9DeviceDirtyFlags {
      const D3D9DeviceDirtyFlags Flags = dirty();
      dirty().clrAll();
      return Flags;
    }

    [[nodiscard]] auto textures() const noexcept -> D3D9TextureSlotTracking& {
      return m_device->*memberOf(Textures{});
    }

    [[nodiscard]] auto targets() const noexcept -> D3D9RtSlotTracking& {
      return m_device->*memberOf(Targets{});
    }

    [[nodiscard]] auto streams() const noexcept -> D3D9VbSlotTracking& {
      return m_device->*memberOf(Streams{});
    }

    [[nodiscard]] auto constants(D3D9ShaderType type) const noexcept -> D3D9ConstantSets& {
      return (m_device->*memberOf(Constants{}))[type == D3D9ShaderType::kVertexShader ? 0U : 1U];
    }

    [[nodiscard]] auto constantBuffer(D3D9ConstantBufferIndex index) const noexcept
      -> D3D9ConstantBuffer& {
      return (m_device->*memberOf(ConstantBuffers{}))[dakt::to_underlying(index)];
    }

    [[nodiscard]] auto pushData() const noexcept -> D3D9PushData& {
      return m_device->*memberOf(PushData{});
    }

    [[nodiscard]] auto specData() const noexcept -> D3D9SpecData& {
      return m_device->*memberOf(SpecData{});
    }

    /// @brief Uploads the constants of a stage, as a draw does
    void updateConstants(D3D9ShaderType type) const {
      (m_device->*memberOf(UpdateConstants{}))(type);
    }

    void updateClipPlanes() const { (m_device->*memberOf(UpdateClipPlanes{}))(); }

    void updateFog() const { (m_device->*memberOf(UpdateFog{}))(); }

    void updatePointMode(bool pointList) const {
      (m_device->*memberOf(UpdatePointMode{}))(pointList);
    }

    /// @brief Does what a reset does if DLAA works from then on, or no longer does
    void applyDlaaActivity(bool isActive) const {
      (m_device->*memberOf(ApplyDlaaActivity{}))(isActive);
    }

    /// @brief Records a command behind everything that the device has recorded
    void emit(Command command) const { (m_device->*memberOf(EmitCommand{}))(dakt::move(command)); }

  private:
    D3D9DeviceEx* m_device;
};

} // namespace test::d3d9

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_DEVICE_ACCESS_HXX
