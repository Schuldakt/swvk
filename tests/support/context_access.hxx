/// @file context_access.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lets tests call the private parts of the context that draws and clears go through
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_CONTEXT_ACCESS_HXX
#define SWVK_TESTS_SUPPORT_CONTEXT_ACCESS_HXX

#include <core/config>

#include <array>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/implicit_resolve.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The name of a private member may be used in an explicit instantiation. Each one below defines the
// friend function of its tag, which returns the pointer to the member. This keeps the tests out of
// the header of the context. Include this in only one source file of a program.
namespace test::context {

/// @brief Defines the function that a tag declares
template <typename Tag, auto Pointer> struct Expose {
    friend auto memberOf(Tag /*tag*/) noexcept -> decltype(Pointer) { return Pointer; }
};

struct BeginRenderPass {
    using Type = void (SwvkContext::*)();
    friend auto       memberOf(BeginRenderPass tag) noexcept -> Type;
};

struct EndRenderPass {
    using Type = void (SwvkContext::*)(bool);
    friend auto       memberOf(EndRenderPass tag) noexcept -> Type;
};

struct UpdateRenderTargets {
    using Type = void (SwvkContext::*)();
    friend auto       memberOf(UpdateRenderTargets tag) noexcept -> Type;
};

struct FlushBarriers {
    using Type = void (SwvkContext::*)();
    friend auto       memberOf(FlushBarriers tag) noexcept -> Type;
};

struct EnsureView {
    using Type = Rc<SwvkImageView> (SwvkContext::*)(const Rc<SwvkImageView>&, VkImageUsageFlagBits);
    friend auto                    memberOf(EnsureView tag) noexcept -> Type;
};

struct Descriptors {
    using Type = SwvkDescriptorState SwvkContext::*;
    friend auto                      memberOf(Descriptors tag) noexcept -> Type;
};

struct ImplicitResolves {
    using Type = SwvkImplicitResolveTracker SwvkContext::*;
    friend auto                             memberOf(ImplicitResolves tag) noexcept -> Type;
};

struct State {
    using Type = SwvkContextState SwvkContext::*;
    friend auto                   memberOf(State tag) noexcept -> Type;
};

struct ContextFlags {
    using Type = SwvkContextFlags SwvkContext::*;
    friend auto                   memberOf(ContextFlags tag) noexcept -> Type;
};

struct CommandList {
    using Type = Rc<SwvkCommandList> SwvkContext::*;
    friend auto                      memberOf(CommandList tag) noexcept -> Type;
};

struct DeferredClears {
    using Type = dakt::vector<SwvkDeferredClear> SwvkContext::*;
    friend auto                                  memberOf(DeferredClears tag) noexcept -> Type;
};

struct DeferredResolves {
    using Type = dakt::array<SwvkDeferredResolve, kMaxNumRenderTargets + 1U> SwvkContext::*;
    friend auto memberOf(DeferredResolves tag) noexcept -> Type;
};

struct PassBarrier {
    using Type = SwvkGlobalPipelineBarrier SwvkContext::*;
    friend auto                            memberOf(PassBarrier tag) noexcept -> Type;
};

template struct Expose<BeginRenderPass, &SwvkContext::beginRenderPass>;
template struct Expose<EndRenderPass, &SwvkContext::endRenderPass>;
template struct Expose<UpdateRenderTargets, &SwvkContext::updateRenderTargets>;
template struct Expose<FlushBarriers, &SwvkContext::flushBarriers>;
template struct Expose<EnsureView, &SwvkContext::ensureImageViewCompatibility>;
template struct Expose<Descriptors, &SwvkContext::m_descriptor_state>;
template struct Expose<ImplicitResolves, &SwvkContext::m_implicit_resolves>;
template struct Expose<State, &SwvkContext::m_state>;
template struct Expose<ContextFlags, &SwvkContext::m_flags>;
template struct Expose<CommandList, &SwvkContext::m_cmd>;
template struct Expose<DeferredClears, &SwvkContext::m_deferred_clears>;
template struct Expose<DeferredResolves, &SwvkContext::m_deferred_resolves>;
template struct Expose<PassBarrier, &SwvkContext::m_render_pass_barrier_src>;

/// @brief The private parts of a context
class Access {

  public:
    explicit Access(SwvkContext& context) noexcept
        : m_context(&context) {}

    void beginRenderPass() const { (m_context->*memberOf(BeginRenderPass{}))(); }

    void endRenderPass(bool suspend) const { (m_context->*memberOf(EndRenderPass{}))(suspend); }

    void updateRenderTargets() const { (m_context->*memberOf(UpdateRenderTargets{}))(); }

    /// @brief Records the barriers that wait for the next command of the context
    void               flushBarriers() const { (m_context->*memberOf(FlushBarriers{}))(); }

    [[nodiscard]] auto ensureImageViewCompatibility(const Rc<SwvkImageView>& view,
                                                    VkImageUsageFlagBits     usage) const
      -> Rc<SwvkImageView> {
      return (m_context->*memberOf(EnsureView{}))(view, usage);
    }

    [[nodiscard]] auto om() const noexcept -> SwvkOutputMergerState& { return state().om; }

    [[nodiscard]] auto state() const noexcept -> SwvkContextState& {
      return m_context->*memberOf(State{});
    }

    [[nodiscard]] auto flags() const noexcept -> SwvkContextFlags& {
      return m_context->*memberOf(ContextFlags{});
    }

    [[nodiscard]] auto list() const noexcept -> SwvkCommandList& {
      return *(m_context->*memberOf(CommandList{}));
    }

    [[nodiscard]] auto clears() const noexcept -> dakt::vector<SwvkDeferredClear>& {
      return m_context->*memberOf(DeferredClears{});
    }

    [[nodiscard]] auto descriptors() const noexcept -> SwvkDescriptorState& {
      return m_context->*memberOf(Descriptors{});
    }

    [[nodiscard]] auto implicitResolves() const noexcept -> SwvkImplicitResolveTracker& {
      return m_context->*memberOf(ImplicitResolves{});
    }

    /// @param attachment Attachment ID in the framebuffer
    [[nodiscard]] auto resolve(uint32t attachment) const noexcept -> SwvkDeferredResolve& {
      return (m_context->*memberOf(DeferredResolves{}))[attachment];
    }

    /// @returns What the draws of a render pass did, which the barrier after it waits for
    [[nodiscard]] auto passBarrier() const noexcept -> SwvkGlobalPipelineBarrier& {
      return m_context->*memberOf(PassBarrier{});
    }

    /// @returns Whether a render pass is active
    [[nodiscard]] auto isActive() const noexcept -> bool {
      return flags().test(SwvkContextFlag::kGpRenderPassActive);
    }

  private:
    SwvkContext* m_context = nullptr;
};

} // namespace test::context

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_CONTEXT_ACCESS_HXX
