/// @file swapchain.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 swap chains: back buffers, presenting, window and display modes
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_SWAPCHAIN_HXX
#define SWVK_D3D9_SWAPCHAIN_HXX

#include <core/config>

#include <cstddef>
#include <span>
#include <unordered_map>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/cursor.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/window.hxx>
#include <hud/hud.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/swapchain_blitter.hxx>
#include <sync/signal.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <wsi/window.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Highest number of frames that the application may be ahead of the display
inline constexpr uint32t kMaxFrameLatency = 20U;

/// @brief What a swap chain has for each window that it presents to
struct D3D9WindowContext {
    Rc<Presenter> presenter;

    /// Number of the last frame. Starts so high that the latency can be subtracted.
    uint64t         frameId = kMaxFrameLatency;
    Rc<sync::Fence> frameLatencySignal;

    /// Value of the device's reset counter when the surface was created
    uint32t deviceResetCounter = 0U;
};

/// @brief Swap chain
///
/// Owns the back buffers. Each device has an implicit one, and the application can create more. The
/// first back buffer is the one that the next @c Present shows, whose image is copied to an image
/// of the Vulkan swap chain and then becomes the last one.
class D3D9SwapChainEx final
    : public D3D9DeviceChild<IDirect3DSwapChain9Ex>
    , public D3D9WindowOwner {

  public:
    /// @brief Creates the back buffers, and enters full screen mode if asked to
    /// @param device The device
    /// @param [in,out] parameters Presentation parameters. Receives what was left open.
    /// @param fullscreenMode Display mode, null unless the application passed one
    /// @param adapter The adapter whose monitor is used, which is not the one of the device for all
    ///                but the first swap chain of an adapter group
    /// @throws SwvkError if something cannot be created or the display mode is not supported
    D3D9SwapChainEx(D3D9DeviceEx*           device,
                    D3DPRESENT_PARAMETERS&  parameters,
                    const D3DDISPLAYMODEEX* fullscreenMode,
                    D3D9Adapter&            adapter);

    /// @brief Waits for the GPU, and restores the display mode
    ///
    /// Tells the device that a resource which blocks a reset is gone. Whoever creates a swap chain
    /// that is not an implicit one has to call @c D3D9DeviceEx::incrementLosableCounter.
    ~D3D9SwapChainEx() override;

    D3D9SwapChainEx(const D3D9SwapChainEx&)                    = delete;
    D3D9SwapChainEx(D3D9SwapChainEx&&)                         = delete;
    auto operator=(const D3D9SwapChainEx&) -> D3D9SwapChainEx& = delete;
    auto operator=(D3D9SwapChainEx&&) -> D3D9SwapChainEx&      = delete;

    /// @returns Size of the back buffers that parameters give, also if the application left it open
    /// @param parameters Presentation parameters with a window
    /// @param adapter The adapter whose monitor is used in full screen mode
    [[nodiscard]] static auto getBackBufferExtent(const D3DPRESENT_PARAMETERS& parameters,
                                                  const D3D9Adapter& adapter) -> VkExtent2D;

    // The interface

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;
    auto STDMETHODCALLTYPE Present(const RECT*    pSourceRect,
                                   const RECT*    pDestRect,
                                   HWND           hDestWindowOverride,
                                   const RGNDATA* pDirtyRegion,
                                   DWORD          dwFlags) -> HRESULT override;
    auto STDMETHODCALLTYPE GetFrontBufferData(IDirect3DSurface9* pDestSurface) -> HRESULT override;
    auto STDMETHODCALLTYPE GetBackBuffer(UINT                iBackBuffer,
                                         D3DBACKBUFFER_TYPE  type,
                                         IDirect3DSurface9** ppBackBuffer) -> HRESULT override;
    auto STDMETHODCALLTYPE GetRasterStatus(D3DRASTER_STATUS* pRasterStatus) -> HRESULT override;
    auto STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE* pMode) -> HRESULT override;
    auto STDMETHODCALLTYPE GetPresentParameters(D3DPRESENT_PARAMETERS* pPresentationParameters)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetLastPresentCount(UINT* pLastPresentCount) -> HRESULT override;
    auto STDMETHODCALLTYPE GetPresentStats(D3DPRESENTSTATS* pPresentationStatistics)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetDisplayModeEx(D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation)
      -> HRESULT override;

    // For the device

    /// @brief Changes window, mode and back buffers
    /// @param [in,out] parameters Presentation parameters. Receives what was left open.
    /// @param fullscreenMode Display mode, null unless the application passed one
    /// @returns An error leaves the swap chain without back buffers if they were destroyed before
    [[nodiscard]] auto reset(D3DPRESENT_PARAMETERS&  parameters,
                             const D3DDISPLAYMODEEX* fullscreenMode) -> HRESULT;

    /// @brief Sets the gamma ramp, which only has an effect in full screen mode
    void setGammaRamp(const D3DGAMMARAMP* ramp);

    void getGammaRamp(D3DGAMMARAMP* ramp);

    /// @brief Gives up the surface of a window, so that another swap chain can use the window
    /// @param window The window, or null for the focus window of the device
    void invalidate(HWND window);

    /// @brief Sets the image of the cursor that is drawn on top of the back buffer
    /// @param extent Size of the image
    /// @param bitmap ARGB image, without gaps between the rows
    void setCursorTexture(VkExtent2D extent, dakt::span<const dakt::byte> bitmap);

    /// @brief Moves the cursor that is drawn on top of the back buffer
    void setCursorPosition(const D3D9SoftwareCursor& cursor);

    /// @returns The back buffer, or @c nullptr if there is none with this index
    [[nodiscard]] auto getBackBuffer(UINT index) const noexcept -> D3D9Surface*;

    [[nodiscard]] auto getPresentParameters() const noexcept -> const D3DPRESENT_PARAMETERS& {
      return m_present_params;
    }

    /// @brief Waits until the application is not too many frames ahead
    void syncFrameLatency();

    void destroyBackBuffers();

    // For the window procedure

    [[nodiscard]] auto allowsWindowChanges() const -> bool override;
    [[nodiscard]] auto hasOtherHeads() const -> bool override;
    [[nodiscard]] auto getActiveRect() const -> RECT override;
    void               notifyWindowActivated(HWND window, bool activated) override;

    /// @brief Makes up the position of the electron beam
    ///
    /// The real one could be queried, but Wine does not implement that. What applications need is a
    /// number that advances.
    /// @param mode The display mode
    /// @param time Any time
    [[nodiscard]] static auto computeRasterStatus(const D3DDISPLAYMODEEX&         mode,
                                                  HighResolutionClock::time_point time) noexcept
      -> D3DRASTER_STATUS;

  private:
    Rc<SwvkDevice>                               m_device;
    D3D9Adapter*                                 m_adapter;

    D3DPRESENT_PARAMETERS                        m_present_params;
    D3DGAMMARAMP                                 m_ramp;

    Rc<SwvkSwapchainBlitter>                     m_blitter;
    Rc<hud::Hud>                                 m_hud;

    dakt::unordered_map<HWND, D3D9WindowContext> m_presenters;
    /// The one of the window that was used last
    D3D9WindowContext* m_wctx = nullptr;

    /// The last one is the front buffer, unless there is none
    dakt::vector<Com<D3D9Surface, false>> m_back_buffers;

    RECT                                  m_src_rect         = {};
    RECT                                  m_dst_rect         = {};
    VkExtent2D                            m_swapchain_extent = {};
    /// Whether only a part of the window is presented to
    bool m_partial_copy                                      = false;

    /// The window to present to, which the application can change with every frame
    HWND m_window                                            = nullptr;

    /// The window that covers the monitor, null in windowed mode
    HWND m_fullscreen_window                                 = nullptr;
    /// The monitor that it covers
    HMONITOR m_monitor                                       = nullptr;
    /// What the window was like before
    wsi::WindowState m_window_state;

    double           m_display_refresh_rate       = 0.0;
    bool             m_display_refresh_rate_dirty = true;

    bool             m_warned_about_gdi_fallback  = false;

    /// @brief Fills in what the application left open
    /// @returns @p parameters
    auto normalizePresentParameters(D3DPRESENT_PARAMETERS& parameters) const
      -> const D3DPRESENT_PARAMETERS&;

    [[nodiscard]] auto createBackBuffers() -> HRESULT;

    void               createBlitter();

    // Presenting

    /// @returns Number of vertical blanks between two frames, 0 to not wait for one
    [[nodiscard]] auto getSyncInterval(DWORD flags) const noexcept -> uint32t;

    /// @brief Copies the first back buffer to the window with Vulkan, and rotates the buffers
    void presentImage();

    /// @brief Records the commands that draw and present an image of the Vulkan swap chain
    /// @param submissionId ID of the submission that it completes, or 0
    void emitPresent(const Rc<SwvkImage>& image, const PresenterSync& sync, uint64t submissionId);

    /// @brief Copies the first back buffer to the window with GDI
    [[nodiscard]] auto presentImageGdi() -> HRESULT;

    /// @returns The first back buffer, or a copy without multisampling. Null if there is no memory.
    [[nodiscard]] auto getReadableBackBuffer() -> Com<D3D9Surface, false>;

    [[nodiscard]] auto createPresenter(HWND window, Rc<sync::Signal> signal) const -> Rc<Presenter>;

    /// @brief Finds or creates the presenter of the current window
    /// @returns @c false if there is no window
    auto               updateWindowContext() -> bool;

    void               updatePresentRegion(const RECT* sourceRect, const RECT* destRect);

    void               updatePresentParameters();

    void               updateTargetFrameRate(uint32t syncInterval);

    void               updateWindowedRefreshRate();

    [[nodiscard]] auto getActualFrameLatency() const noexcept -> uint32t;

    [[nodiscard]] auto getSurfaceFormat() const -> VkSurfaceFormatKHR;

    /// @returns Whether the device was reset since the last call for this window
    [[nodiscard]] auto isDeviceReset(D3D9WindowContext& context) const noexcept -> bool;

    /// @returns Whether the back buffers rotate. Otherwise the application finds the same contents
    ///          in the back buffer after presenting it.
    [[nodiscard]] auto swapsWithFrontBuffer() const noexcept -> bool;

    /// @returns Whether there is a buffer that only exists for @c GetFrontBufferData
    [[nodiscard]] auto hasExtraFrontBuffer() const noexcept -> bool;

    // Front buffer data

    /// @returns An image without multisampling that has the contents of @p texture
    [[nodiscard]] auto resolveFrontBuffer(const D3D9CommonTexture& texture) -> Rc<SwvkImage>;

    /// @returns An image with format and size of a surface that has the contents of @p image where
    ///          the window is
    [[nodiscard]] auto convertFrontBuffer(const Rc<SwvkImage>& image, const D3D9Surface& target)
      -> Rc<SwvkImage>;

    // Full screen

    [[nodiscard]] auto enterFullscreenMode(const D3DPRESENT_PARAMETERS& parameters,
                                           const D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT;

    void               leaveFullscreenMode();

    [[nodiscard]] auto changeDisplayMode(const D3DPRESENT_PARAMETERS& parameters,
                                         const D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT;

    /// @brief Restores the display mode if this swap chain may have changed it
    [[nodiscard]] auto restoreDisplayMode() -> bool;

    /// @returns Whether this belongs to an adapter group and is not its first swap chain
    [[nodiscard]] auto isGroupSubordinate() const noexcept -> bool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SWAPCHAIN_HXX
