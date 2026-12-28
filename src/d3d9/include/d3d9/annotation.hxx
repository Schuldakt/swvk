/// @file annotation.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Debug markers of the application, for capture tools
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_ANNOTATION_HXX
#define SWVK_D3D9_ANNOTATION_HXX

#include <core/config>

#include <atomic>
#include <vector>

#include <com/include.hxx>
#include <d3d9/include.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Receives the markers that the application sets with the @c D3DPERF functions
///
/// Other DLLs can register one with the exported functions, so the table of methods is the one of
/// DXVK's @c IDXVKUserDefinedAnnotation. That interface is derived from the one of Direct3D 11,
/// @c ID3DUserDefinedAnnotation, whose methods are the first four here.
class ID3D9Annotator : public IUnknown {

  public:
    ID3D9Annotator(const ID3D9Annotator&)                    = delete;
    ID3D9Annotator(ID3D9Annotator&&)                         = delete;
    auto operator=(const ID3D9Annotator&) -> ID3D9Annotator& = delete;
    auto operator=(ID3D9Annotator&&) -> ID3D9Annotator&      = delete;

    /// @brief The same as @ref beginColoredEvent, with color 0
    virtual auto STDMETHODCALLTYPE beginEvent(LPCWSTR name) -> INT {
      return beginColoredEvent(0U, name);
    }

    virtual auto STDMETHODCALLTYPE endEvent() -> INT = 0;

    /// @brief The same as @ref setColoredMarker, with color 0
    virtual void STDMETHODCALLTYPE setMarker(LPCWSTR name) { setColoredMarker(0U, name); }

    /// @returns Whether somebody looks at the markers
    virtual auto STDMETHODCALLTYPE getStatus() -> BOOL                                    = 0;

    virtual auto STDMETHODCALLTYPE beginColoredEvent(D3DCOLOR color, LPCWSTR name) -> INT = 0;

    virtual void STDMETHODCALLTYPE setColoredMarker(D3DCOLOR color, LPCWSTR name)         = 0;

  protected:
    // Not virtual, since that would add an entry to the table of methods
    ID3D9Annotator()  = default;
    ~ID3D9Annotator() = default;
};

class D3D9DeviceEx;

/// @brief Passes markers on to everything that wants to know about them
class D3D9GlobalAnnotationList {

  public:
    void registerAnnotator(ID3D9Annotator* annotation);

    void unregisterAnnotator(ID3D9Annotator* annotation);

    /// @returns How many events were open before this one, or -1 if there never was an annotator
    [[nodiscard]] auto beginEvent(D3DCOLOR color, LPCWSTR name) -> INT;

    /// @returns How many events were open including this one, or -1 if there never was an annotator
    [[nodiscard]] auto endEvent() -> INT;

    void               setMarker(D3DCOLOR color, LPCWSTR name);

    /// @returns Whether there was an annotator, which tells the application that it is being
    ///          debugged. Some only set markers then.
    [[nodiscard]] auto        shouldAnnotate() const noexcept -> bool { return m_should_annotate; }

    [[nodiscard]] static auto instance() noexcept -> D3D9GlobalAnnotationList&;

  private:
    dakt::atomic<bool>            m_should_annotate = {false};

    Mutex                         m_mutex;
    dakt::vector<ID3D9Annotator*> m_annotations;

    /// Counted here, because several annotators could get out of sync
    INT m_event_depth = 0;
};

/// @brief Turns markers into debug labels of the backend
///
/// Belongs to a device, whose reference count it shares. It is registered as long as it exists.
class D3D9UserDefinedAnnotation final : public ID3D9Annotator {

  public:
    explicit D3D9UserDefinedAnnotation(D3D9DeviceEx& device);
    ~D3D9UserDefinedAnnotation();

    D3D9UserDefinedAnnotation(const D3D9UserDefinedAnnotation&)                    = delete;
    D3D9UserDefinedAnnotation(D3D9UserDefinedAnnotation&&)                         = delete;
    auto operator=(const D3D9UserDefinedAnnotation&) -> D3D9UserDefinedAnnotation& = delete;
    auto operator=(D3D9UserDefinedAnnotation&&) -> D3D9UserDefinedAnnotation&      = delete;

    auto STDMETHODCALLTYPE AddRef() -> ULONG override;
    auto STDMETHODCALLTYPE Release() -> ULONG override;
    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;

    auto STDMETHODCALLTYPE beginColoredEvent(D3DCOLOR color, LPCWSTR name) -> INT override;
    auto STDMETHODCALLTYPE endEvent() -> INT override;
    void STDMETHODCALLTYPE setColoredMarker(D3DCOLOR color, LPCWSTR name) override;
    auto STDMETHODCALLTYPE getStatus() -> BOOL override;

  private:
    D3D9DeviceEx* m_device;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_ANNOTATION_HXX
