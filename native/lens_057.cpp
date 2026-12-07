#include "lens_policy.hpp"

#include <plugins/PluginAPI.hpp>
#include <debug/log/Logger.hpp>
#include <desktop/state/ViewHitTester.hpp>
#include <desktop/state/WindowState.hpp>
#include <desktop/state/FocusState.hpp>
#include <desktop/view/window/Window.hpp>
#include <desktop/view/Popup.hpp>
#include <desktop/view/WLSurface.hpp>
#include <layout/target/WindowTarget.hpp>
#include <event/EventBus.hpp>
#include <managers/fullscreen/FullscreenController.hpp>
#include <managers/eventLoop/EventLoopManager.hpp>
#include <managers/input/InputManager.hpp>
#include <managers/SeatManager.hpp>
#include <render/ElementRenderer.hpp>
#include <render/Context.hpp>
#include <render/Renderer.hpp>
#include <render/pass/SurfacePassElement.hpp>
#include <protocols/core/Compositor.hpp>
#include <protocols/core/Subcompositor.hpp>
#include <xwayland/XSurface.hpp>
#include <hyprutils/signal/Listener.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Window = Desktop::View::CWindow;
using WindowTarget = Layout::CWindowTarget;
using HitTester = Desktop::CViewHitTester;
using PassElement = CSurfacePassElement;
using ElementRenderer = Render::IElementRenderer;

constexpr const char* REQUIRED_HASH = "11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947";
constexpr auto TIMER_INTERVAL = std::chrono::milliseconds(16);

struct WindowScale {
    PHLWINDOWREF window;
    float from = Lens::MAX_SCALE;
    float target = Lens::MAX_SCALE;
    float lastApplied = Lens::MAX_SCALE;
    Clock::time_point started = Clock::now();
    bool finalConfigureSent = false;
    bool suspended = false;
};

HANDLE g_plugin = nullptr;
bool g_enabled = false;
std::unordered_map<Window*, WindowScale> g_windows;
SP<CEventLoopTimer> g_timer;
CHyprSignalListener g_openListener;
CHyprSignalListener g_fullscreenListener;

CFunctionHook* g_targetSendWindowSizeHook = nullptr;
CFunctionHook* g_damageSurfaceHook = nullptr;
CFunctionHook* g_getTexBoxHook = nullptr;
CFunctionHook* g_calculateUVHook = nullptr;
CFunctionHook* g_windowSurfaceAtHook = nullptr;
CFunctionHook* g_surfaceLocalAtHook = nullptr;
CFunctionHook* g_setPointerFocusHook = nullptr;
CFunctionHook* g_sendPointerMotionHook = nullptr;

using TargetSendWindowSizeFn = void (*)(WindowTarget*, bool);
using DamageSurfaceFn = void (*)(void*, SP<CWLSurfaceResource>, double, double, double);
using GetTexBoxFn = CBox (*)(PassElement*);
using CalculateUVFn = void (*)(ElementRenderer*, Render::CRenderContext&, PHLWINDOW, SP<CWLSurfaceResource>, PHLMONITOR, bool, const Vector2D&, const Vector2D&, bool);
using WindowSurfaceAtFn = SP<CWLSurfaceResource> (*)(const HitTester*, const Vector2D&, PHLWINDOW, Vector2D&);
using SurfaceLocalAtFn = Vector2D (*)(const HitTester*, const Vector2D&, PHLWINDOW, SP<CWLSurfaceResource>);
using SetPointerFocusFn = void (*)(CSeatManager*, SP<CWLSurfaceResource>, const Vector2D&);
using SendPointerMotionFn = void (*)(CSeatManager*, uint32_t, const Vector2D&);

TargetSendWindowSizeFn originalTargetSendWindowSize() {
    return reinterpret_cast<TargetSendWindowSizeFn>(g_targetSendWindowSizeHook->m_original);
}

DamageSurfaceFn originalDamageSurface() {
    return reinterpret_cast<DamageSurfaceFn>(g_damageSurfaceHook->m_original);
}

GetTexBoxFn originalGetTexBox() {
    return reinterpret_cast<GetTexBoxFn>(g_getTexBoxHook->m_original);
}

CalculateUVFn originalCalculateUV() {
    return reinterpret_cast<CalculateUVFn>(g_calculateUVHook->m_original);
}

WindowSurfaceAtFn originalWindowSurfaceAt() {
    return reinterpret_cast<WindowSurfaceAtFn>(g_windowSurfaceAtHook->m_original);
}

SurfaceLocalAtFn originalSurfaceLocalAt() {
    return reinterpret_cast<SurfaceLocalAtFn>(g_surfaceLocalAtHook->m_original);
}

float scaleAt(const WindowScale& state, Clock::time_point now) {
    const double elapsed = std::chrono::duration<double>(now - state.started).count();
    return Lens::ease(state.from, state.target, elapsed);
}

Lens::WindowDisposition windowDisposition(const PHLWINDOW& window) {
    if (!window)
        return Lens::WindowDisposition::Ineligible;

    const bool fullscreen = Fullscreen::controller()->isFullscreen(window);
    const bool otherwiseEligible = window->mapped() && !window->isFloating() && window->backend().valid() && !window->backend().parent() &&
                                   !window->backend().traits().overrideRedirect;
    return Lens::windowDisposition(fullscreen, otherwiseEligible);
}

bool isOrdinaryTiled(const PHLWINDOW& window) {
    return windowDisposition(window) == Lens::WindowDisposition::Eligible;
}

float scaleFor(Window* window) {
    if (!g_enabled || !window)
        return Lens::MAX_SCALE;
    const auto it = g_windows.find(window);
    if (it == g_windows.end())
        return Lens::MAX_SCALE;
    const auto tracked = it->second.window.lock();
    if (!tracked || !isOrdinaryTiled(tracked))
        return Lens::MAX_SCALE;
    return scaleAt(it->second, Clock::now());
}

bool isTrackedX11MainWindow(const PHLWINDOW& window) {
    return window && window->backend().isX11() && isOrdinaryTiled(window) && g_windows.find(window.get()) != g_windows.end();
}

PHLWINDOW x11PopupOwner(const PHLWINDOW& popup) {
    if (!popup || !popup->backend().isX11() || !popup->backend().traits().overrideRedirect)
        return nullptr;

    for (auto parent = popup->backend().parent(); parent; parent = parent->backend().parent()) {
        if (isTrackedX11MainWindow(parent))
            return parent;
    }

    // Some XWayland override-redirect menus have no transient parent. In that
    // case, only associate one with the focused tiled X11 app when the client
    // process and workspace match; never infer ownership from geometry alone.
    const auto focused = Desktop::focusState()->window();
    if (!isTrackedX11MainWindow(focused) || focused == popup || focused->backend().pid() != popup->backend().pid() || focused->m_workspace != popup->m_workspace ||
        focused->m_monitor.lock() != popup->m_monitor.lock())
        return nullptr;

    return focused;
}

CBox scaledPopupBox(const CBox& box, const PHLWINDOW& owner, float scale) {
    const Vector2D origin = owner->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    CBox result = box;
    result.x = origin.x + (box.x - origin.x) * scale;
    result.y = origin.y + (box.y - origin.y) * scale;
    result.w *= scale;
    result.h *= scale;
    return result;
}

PHLWINDOW x11PopupAt(const PHLWINDOW& owner, const Vector2D& position, float scale) {
    if (!owner || scale >= Lens::MAX_SCALE)
        return nullptr;

    const auto& windows = Desktop::windowState()->windows();
    for (auto it = windows.rbegin(); it != windows.rend(); ++it) {
        const auto popup = *it;
        if (!popup || !popup->mapped() || !popup->backend().isX11() || !popup->backend().traits().overrideRedirect || x11PopupOwner(popup) != owner)
            continue;

        if (scaledPopupBox(popup->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT), owner, scale).containsPoint(position))
            return popup;
    }

    return nullptr;
}

bool retarget(WindowScale& state, float target, Clock::time_point now) {
    if (std::abs(state.target - target) < 0.0001F)
        return false;
    state.from = scaleAt(state, now);
    state.target = target;
    state.started = now;
    state.finalConfigureSent = false;
    return true;
}

void ensureAnimationTimer();

void onAnimationTimer(SP<CEventLoopTimer> timer, void*) {
    const auto now = Clock::now();
    bool keepRunning = false;

    for (auto it = g_windows.begin(); it != g_windows.end();) {
        auto window = it->second.window.lock();
        if (!window) {
            it = g_windows.erase(it);
            continue;
        }

        const auto eligibility = windowDisposition(window);
        if (eligibility == Lens::WindowDisposition::FullscreenSuspended) {
            Lens::suspendWindow(it->second, now);
            ++it;
            continue;
        }

        if (eligibility == Lens::WindowDisposition::Ineligible) {
            it = g_windows.erase(it);
            window->sendWindowSize(true);
            continue;
        }

        const auto size = window->size(Desktop::View::IGeometric::GEOMETRIC_GOAL);
        const auto target = Lens::targetScale(size.x, size.y);
        if (it->second.suspended)
            Lens::resumeWindow(it->second, target, now);
        else
            retarget(it->second, target, now);
        const float scale = scaleAt(it->second, now);
        const bool transitionComplete = std::chrono::duration<double>(now - it->second.started).count() >= Lens::EASE_SECONDS;
        if (!transitionComplete && std::abs(scale - it->second.lastApplied) >= 0.0005F) {
            window->sendWindowSize(false);
            it->second.lastApplied = scale;
            if (g_pHyprRenderer)
                g_pHyprRenderer->damageWindow(window, true);
        }

        if (transitionComplete && !it->second.finalConfigureSent) {
            it->second.finalConfigureSent = true;
            window->sendWindowSize(true);
            if (g_pHyprRenderer)
                g_pHyprRenderer->damageWindow(window, true);
        }

        if (!it->second.finalConfigureSent && std::chrono::duration<double>(now - it->second.started).count() < Lens::EASE_SECONDS)
            keepRunning = true;
        ++it;
    }

    if (keepRunning && g_enabled) {
        timer->updateTimeout(TIMER_INTERVAL);
        return;
    }

    if (g_pEventLoopManager)
        g_pEventLoopManager->removeTimer(timer);
    if (g_timer == timer)
        g_timer.reset();
}

void ensureAnimationTimer() {
    if (!g_enabled || !g_pEventLoopManager)
        return;
    if (g_timer && g_timer->armed())
        return;

    if (!g_timer)
        g_timer = SP<CEventLoopTimer>(new CEventLoopTimer(TIMER_INTERVAL, onAnimationTimer, nullptr));
    else
        g_timer->updateTimeout(TIMER_INTERVAL);
    g_pEventLoopManager->addTimer(g_timer);
}

void beginWindow(const PHLWINDOW& window) {
    if (!g_enabled || !window || Lens::hasLiveEnrollment(g_windows, window))
        return;

    const auto disposition = windowDisposition(window);
    if (disposition == Lens::WindowDisposition::Ineligible)
        return;

    const auto now = Clock::now();
    WindowScale state;
    state.window = window;
    state.started = now;
    if (disposition == Lens::WindowDisposition::FullscreenSuspended) {
        Lens::suspendWindow(state, now);
        g_windows.emplace(window.get(), std::move(state));
        return;
    }

    const auto size = window->size(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    const auto target = Lens::targetScale(size.x, size.y);
    state.target = target;
    g_windows.emplace(window.get(), std::move(state));

    if (std::abs(target - Lens::MAX_SCALE) > 0.0005F)
        ensureAnimationTimer();
    window->sendWindowSize(true);
}

void hookTargetSendWindowSize(WindowTarget* target, bool force) {
    if (!g_enabled || !target) {
        originalTargetSendWindowSize()(target, force);
        return;
    }

    const auto window = target->window();
    if (!window) {
        originalTargetSendWindowSize()(target, force);
        return;
    }

    const auto found = g_windows.find(window.get());
    if (found == g_windows.end()) {
        originalTargetSendWindowSize()(target, force);
        return;
    }

    const auto eligibility = windowDisposition(window);
    if (eligibility == Lens::WindowDisposition::FullscreenSuspended) {
        Lens::suspendWindow(found->second, Clock::now());
        originalTargetSendWindowSize()(target, force);
        return;
    }

    if (eligibility == Lens::WindowDisposition::Ineligible) {
        g_windows.erase(found);
        originalTargetSendWindowSize()(target, force);
        return;
    }

    const auto size = window->size(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    const auto now = Clock::now();
    const auto targetScale = Lens::targetScale(size.x, size.y);
    if (found->second.suspended) {
        Lens::resumeWindow(found->second, targetScale, now);
        if (targetScale < Lens::MAX_SCALE)
            ensureAnimationTimer();
    } else if (retarget(found->second, targetScale, now)) {
        ensureAnimationTimer();
    }
    const float scale = scaleAt(found->second, now);
    found->second.lastApplied = scale;
    if (scale >= Lens::MAX_SCALE) {
        originalTargetSendWindowSize()(target, force);
        return;
    }

    // Keep the physical tile box untouched. Configure the selected backend
    // with its original position, monitor and force flag, changing only the
    // size sent to the client; the stock backend retains configure accounting.
    const auto position = window->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    const auto reported = size / scale;
    window->backend().configure(CBox{position, Vector2D{std::round(reported.x), std::round(reported.y)}}, window->m_monitor.lock(), force);
}

CBox hookGetTexBox(PassElement* element) {
    if (!element || !g_enabled || !element->m_data.pWindow)
        return originalGetTexBox()(element);

    Window* window = element->m_data.pWindow.get();
    const auto strongWindow = window->m_self.lock();
    const auto popupOwner = strongWindow ? x11PopupOwner(strongWindow) : PHLWINDOW{};
    const bool separateX11Popup = popupOwner && popupOwner.get() != window;
    const float scale = separateX11Popup ? scaleFor(popupOwner.get()) : scaleFor(window);
    if (scale >= Lens::MAX_SCALE || (!separateX11Popup && element->m_data.mainSurface && !element->m_data.popup))
        return originalGetTexBox()(element);

    const bool squish = element->m_data.squishOversized;
    if (!element->m_data.mainSurface)
        element->m_data.squishOversized = false;
    CBox box = originalGetTexBox()(element);
    element->m_data.squishOversized = squish;

    auto monitor = element->m_data.pMonitor.lock();
    if (!monitor)
        return box;

    const auto transformWindow = separateX11Popup ? popupOwner.get() : window;
    const Vector2D origin = transformWindow->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) - monitor->m_position;
    box.x = origin.x + (box.x - origin.x) * scale;
    box.y = origin.y + (box.y - origin.y) * scale;
    box.w *= scale;
    box.h *= scale;
    return box;
}

void hookCalculateUV(ElementRenderer* renderer, Render::CRenderContext& context, PHLWINDOW window, SP<CWLSurfaceResource> surface, PHLMONITOR monitor, bool main, const Vector2D& projSize,
                     const Vector2D& projSizeUnscaled, bool fixMisalignedFSV1) {
    originalCalculateUV()(renderer, context, window, surface, monitor, main, projSize, projSizeUnscaled, fixMisalignedFSV1);

    if (!g_enabled || !window || !surface || scaleFor(window.get()) >= Lens::MAX_SCALE || !g_pHyprRenderer)
        return;

    const auto& current = surface->m_current;
    if (current.viewport.hasSource && current.bufferSize.x > 0.0 && current.bufferSize.y > 0.0) {
        const auto& source = current.viewport.source;
        context.m_data.primarySurfaceUVTopLeft = {source.x / current.bufferSize.x, source.y / current.bufferSize.y};
        context.m_data.primarySurfaceUVBottomRight = {(source.x + source.width) / current.bufferSize.x,
                                                       (source.y + source.height) / current.bufferSize.y};
    } else {
        context.m_data.primarySurfaceUVTopLeft = {-1.0, -1.0};
        context.m_data.primarySurfaceUVBottomRight = {-1.0, -1.0};
    }
}

Vector2D logicalPointer(const Vector2D& position, const PHLWINDOW& window, float scale) {
    if (scale >= Lens::MAX_SCALE || !window)
        return position;
    const Vector2D origin = window->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    return origin + (position - origin) / scale;
}

SP<CWLSurfaceResource> hookWindowSurfaceAt(const HitTester* tester, const Vector2D& position, PHLWINDOW window, Vector2D& surfaceLocal) {
    const float scale = window ? scaleFor(window.get()) : Lens::MAX_SCALE;
    const auto mapped = logicalPointer(position, window, scale);
    return originalWindowSurfaceAt()(tester, mapped, std::move(window), surfaceLocal);
}

Vector2D hookSurfaceLocalAt(const HitTester* tester, const Vector2D& position, PHLWINDOW window, SP<CWLSurfaceResource> surface) {
    const float scale = window ? scaleFor(window.get()) : Lens::MAX_SCALE;
    const auto mapped = logicalPointer(position, window, scale);
    return originalSurfaceLocalAt()(tester, mapped, std::move(window), std::move(surface));
}

PHLWINDOW trackedX11MainWindowForSurface(const SP<CWLSurfaceResource>& surface) {
    if (!surface)
        return nullptr;

    const auto wlSurface = Desktop::View::CWLSurface::fromResource(surface);
    if (!wlSurface)
        return nullptr;

    const auto view = wlSurface->view();
    if (!view)
        return nullptr;

    auto window = Window::fromView(view);
    if (!window || !window->backend().isX11() || window->backend().surface() != surface)
        return nullptr;

    if (isTrackedX11MainWindow(window))
        return window;

    return x11PopupOwner(window);
}

PHLWINDOW trackedX11OverrideRedirectForSurface(const SP<CWLSurfaceResource>& surface) {
    if (!surface)
        return nullptr;

    const auto wlSurface = Desktop::View::CWLSurface::fromResource(surface);
    if (!wlSurface)
        return nullptr;

    const auto view = wlSurface->view();
    if (!view)
        return nullptr;

    auto window = Window::fromView(view);
    if (!window || !window->backend().isX11() || !window->backend().traits().overrideRedirect || window->backend().surface() != surface || !x11PopupOwner(window))
        return nullptr;

    return window;
}

PHLWINDOW damageOwnerForSurface(SP<CWLSurfaceResource> surface) {
    // Subsurface commits are damaged as their own resources. Resolve their
    // Wayland surface tree back to its root before looking up the Lens owner.
    for (size_t depth = 0; surface && depth < 64 && surface->m_role && surface->m_role->role() == SURFACE_ROLE_SUBSURFACE; ++depth) {
        const auto role = dynamicPointerCast<CSubsurfaceRole>(surface->m_role);
        const auto subsurface = role ? role->m_subsurface.lock() : SP<CWLSubsurfaceResource>{};
        const auto parent = subsurface ? subsurface->t1Parent() : SP<CWLSurfaceResource>{};
        if (!parent || parent == surface)
            return nullptr;
        surface = parent;
    }

    const auto wlSurface = Desktop::View::CWLSurface::fromResource(surface);
    const auto view = wlSurface ? wlSurface->view() : SP<Desktop::View::IView>{};
    if (!view)
        return nullptr;

    if (const auto popup = Desktop::View::CPopup::fromView(view))
        return popup->windowOwner();

    const auto window = Window::fromView(view);
    if (!window)
        return nullptr;
    if (const auto popupOwner = x11PopupOwner(window))
        return popupOwner;
    return window;
}

struct SurfaceDamageRestore {
    explicit SurfaceDamageRestore(CWLSurfaceResource& surface_) : surface(surface_), damage(surface_.m_current.damage), bufferDamage(surface_.m_current.bufferDamage) {}

    ~SurfaceDamageRestore() {
        surface.m_current.damage = std::move(damage);
        surface.m_current.bufferDamage = std::move(bufferDamage);
    }

    CWLSurfaceResource& surface;
    CRegion damage;
    CRegion bufferDamage;
};

bool hasNonEmptySurfaceDamage(const SP<CWLSurfaceResource>& surface) {
    if (!surface)
        return false;

    const auto wlSurface = Desktop::View::CWLSurface::fromResource(surface);
    if (!wlSurface)
        return false;

    // Keep buffer/viewport validation, but don't clip to the view box: for a
    // scaled top-level it is the current tile, smaller than the client surface.
    // Bound the result by the full current logical surface instead.
    const CBox contentBounds{wlSurface->correctSmallVec(), surface->m_current.size};
    CRegion damage;
    {
        // computeDamage() accumulates pending damage; restore its two source
        // regions before the stock renderer call below consumes them for real.
        SurfaceDamageRestore restore(*surface);
        damage = wlSurface->computeDamage(std::nullopt);
    }
    damage.intersect(contentBounds);
    return !damage.empty();
}

void hookDamageSurface(void* renderer, SP<CWLSurfaceResource> surface, double x, double y, double scale) {
    const auto owner = g_enabled ? damageOwnerForSurface(surface) : PHLWINDOW{};
    const float ownerScale = owner ? scaleFor(owner.get()) : Lens::MAX_SCALE;
    const bool hasDamage = ownerScale < Lens::MAX_SCALE && hasNonEmptySurfaceDamage(surface);
    const bool refreshOwner = owner && Lens::shouldForceFullWindowDamage(hasDamage, ownerScale);

    originalDamageSurface()(renderer, surface, x, y, scale);

    // A real partial surface update can map outside the stock logical damage
    // rectangle after Lens scales the rendered surface. Repaint only its
    // enrolled owner; empty commits and all stock/unscaled windows stay alone.
    if (refreshOwner && g_pHyprRenderer)
        g_pHyprRenderer->damageWindow(owner, true);
}

void hookSetPointerFocus(CSeatManager* manager, SP<CWLSurfaceResource> surface, const Vector2D& local) {
    auto adjustedSurface = surface;
    Vector2D adjustedLocal = local;

    // Hyprland can retain keyboard focus on the tiled parent while an
    // override-redirect X11 menu is under the pointer. Redirect pointer focus
    // to that menu only inside its transformed visible bounds.
    const auto directWindow = trackedX11MainWindowForSurface(surface);
    if (directWindow && directWindow->backend().surface() == surface) {
        const float directScale = scaleFor(directWindow.get());
        if (directScale < Lens::MAX_SCALE && directWindow->backend().surfaceScale() > 0.F) {
            const Vector2D physicalPosition = directWindow->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) + directWindow->backend().bufferToSurfaceLocal(local);
            const auto popup = x11PopupAt(directWindow, physicalPosition, directScale);
            if (popup) {
                const auto popupSurface = popup->backend().surface();
                if (popupSurface) {
                    const auto visibleBox = scaledPopupBox(popup->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT), directWindow, directScale);
                    adjustedSurface = popupSurface;
                    adjustedLocal = popup->backend().surfaceLocalToBuffer(physicalPosition - visibleBox.pos());
                }
            }
        }
    }

    const auto window = trackedX11MainWindowForSurface(adjustedSurface);
    const float scale = window ? scaleFor(window.get()) : Lens::MAX_SCALE;
    if (scale >= Lens::MAX_SCALE) {
        reinterpret_cast<SetPointerFocusFn>(g_setPointerFocusHook->m_original)(manager, std::move(adjustedSurface), adjustedLocal);
        return;
    }

    reinterpret_cast<SetPointerFocusFn>(g_setPointerFocusHook->m_original)(manager, std::move(adjustedSurface), adjustedLocal / scale);
}

void hookSendPointerMotion(CSeatManager* manager, uint32_t timeMs, const Vector2D& local) {
    const auto surface = manager ? manager->m_state.pointerFocus.lock() : SP<CWLSurfaceResource>{};
    const auto window = trackedX11MainWindowForSurface(surface);
    const float scale = window ? scaleFor(window.get()) : Lens::MAX_SCALE;
    if (scale >= Lens::MAX_SCALE) {
        reinterpret_cast<SendPointerMotionFn>(g_sendPointerMotionHook->m_original)(manager, timeMs, local);
        return;
    }

    const auto popup = trackedX11OverrideRedirectForSurface(surface);
    if (popup && x11PopupOwner(popup) == window && g_pInputManager && popup->backend().surfaceScale() > 0.F) {
        const auto visibleBox = scaledPopupBox(popup->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT), window, scale);
        const auto physicalPosition = g_pInputManager->getMouseCoordsInternal();
        const auto popupLocal = popup->backend().surfaceLocalToBuffer((physicalPosition - visibleBox.pos()) / scale);
        reinterpret_cast<SendPointerMotionFn>(g_sendPointerMotionHook->m_original)(manager, timeMs, popupLocal);
        return;
    }

    reinterpret_cast<SendPointerMotionFn>(g_sendPointerMotionHook->m_original)(manager, timeMs, local / scale);
}

struct HookSpec {
    const char* mangledSymbol;
    const char* demangledSignature;
    const void* replacement;
    CFunctionHook** destination;
};

bool resolveHooks(HANDLE handle, std::vector<std::pair<void*, const HookSpec*>>& resolved, const HookSpec* specs, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const auto matches = HyprlandAPI::findFunctionsByName(handle, specs[i].mangledSymbol);
        if (matches.size() != 1 || matches.front().demangled != specs[i].demangledSignature) {
            LOG(Log::ERR, "Omarchy Lens: ABI-pinned method lookup failed for {} ({} matches)", specs[i].demangledSignature, matches.size());
            return false;
        }
        resolved.emplace_back(matches.front().address, &specs[i]);
    }
    return true;
}

void removeInstalledHooks() {
    for (auto* hook : {g_targetSendWindowSizeHook, g_damageSurfaceHook, g_getTexBoxHook, g_calculateUVHook, g_windowSurfaceAtHook, g_surfaceLocalAtHook,
                       g_setPointerFocusHook, g_sendPointerMotionHook}) {
        if (hook && g_plugin)
            HyprlandAPI::removeFunctionHook(g_plugin, hook);
    }
    g_targetSendWindowSizeHook = nullptr;
    g_damageSurfaceHook = nullptr;
    g_getTexBoxHook = nullptr;
    g_calculateUVHook = nullptr;
    g_windowSurfaceAtHook = nullptr;
    g_surfaceLocalAtHook = nullptr;
    g_setPointerFocusHook = nullptr;
    g_sendPointerMotionHook = nullptr;
}

bool installHooks(HANDLE handle) {
    const HookSpec specs[] = {
        {"_ZN6Layout13CWindowTarget14sendWindowSizeEb", "Layout::CWindowTarget::sendWindowSize(bool)", reinterpret_cast<const void*>(hookTargetSendWindowSize), &g_targetSendWindowSizeHook},
        {"_ZN6Render13IHyprRenderer13damageSurfaceEN9Hyprutils6Memory14CSharedPointerI18CWLSurfaceResourceEEddd",
         "Render::IHyprRenderer::damageSurface(Hyprutils::Memory::CSharedPointer<CWLSurfaceResource>, double, double, double)",
         reinterpret_cast<const void*>(hookDamageSurface), &g_damageSurfaceHook},
        {"_ZN19CSurfacePassElement9getTexBoxEv", "CSurfacePassElement::getTexBox()", reinterpret_cast<const void*>(hookGetTexBox), &g_getTexBoxHook},
        {"_ZN6Render16IElementRenderer21calculateUVForSurfaceERNS_14CRenderContextEN9Hyprutils6Memory14CSharedPointerIN7Desktop4View7CWindowEEENS5_I18CWLSurfaceResourceEENS5_IN7Monitor8CMonitorEEEbRKNS3_4Math8Vector2DESI_b",
         "Render::IElementRenderer::calculateUVForSurface(Render::CRenderContext&, Hyprutils::Memory::CSharedPointer<Desktop::View::CWindow>, Hyprutils::Memory::CSharedPointer<CWLSurfaceResource>, Hyprutils::Memory::CSharedPointer<Monitor::CMonitor>, bool, Hyprutils::Math::Vector2D const&, Hyprutils::Math::Vector2D const&, bool)",
         reinterpret_cast<const void*>(hookCalculateUV), &g_calculateUVHook},
        {"_ZNK7Desktop14CViewHitTester15windowSurfaceAtERKN9Hyprutils4Math8Vector2DENS1_6Memory14CSharedPointerINS_4View7CWindowEEERS3_",
         "Desktop::CViewHitTester::windowSurfaceAt(Hyprutils::Math::Vector2D const&, Hyprutils::Memory::CSharedPointer<Desktop::View::CWindow>, Hyprutils::Math::Vector2D&) const",
         reinterpret_cast<const void*>(hookWindowSurfaceAt), &g_windowSurfaceAtHook},
        {"_ZNK7Desktop14CViewHitTester14surfaceLocalAtERKN9Hyprutils4Math8Vector2DENS1_6Memory14CSharedPointerINS_4View7CWindowEEENS7_I18CWLSurfaceResourceEE",
         "Desktop::CViewHitTester::surfaceLocalAt(Hyprutils::Math::Vector2D const&, Hyprutils::Memory::CSharedPointer<Desktop::View::CWindow>, Hyprutils::Memory::CSharedPointer<CWLSurfaceResource>) const",
         reinterpret_cast<const void*>(hookSurfaceLocalAt), &g_surfaceLocalAtHook},
        {"_ZN12CSeatManager15setPointerFocusEN9Hyprutils6Memory14CSharedPointerI18CWLSurfaceResourceEERKNS0_4Math8Vector2DE",
         "CSeatManager::setPointerFocus(Hyprutils::Memory::CSharedPointer<CWLSurfaceResource>, Hyprutils::Math::Vector2D const&)",
         reinterpret_cast<const void*>(hookSetPointerFocus), &g_setPointerFocusHook},
        {"_ZN12CSeatManager17sendPointerMotionEjRKN9Hyprutils4Math8Vector2DE",
         "CSeatManager::sendPointerMotion(unsigned int, Hyprutils::Math::Vector2D const&)", reinterpret_cast<const void*>(hookSendPointerMotion), &g_sendPointerMotionHook},
    };

    std::vector<std::pair<void*, const HookSpec*>> resolved;
    if (!resolveHooks(handle, resolved, specs, std::size(specs)))
        return false;

    for (const auto& [source, spec] : resolved) {
        auto* hook = HyprlandAPI::createFunctionHook(handle, source, spec->replacement);
        if (!hook) {
            LOG(Log::ERR, "Omarchy Lens: failed to install ABI-guarded hook {}", spec->demangledSignature);
            removeInstalledHooks();
            return false;
        }
        hook->hook();
        if (!hook->m_original) {
            LOG(Log::ERR, "Omarchy Lens: failed to install ABI-guarded hook {}", spec->demangledSignature);
            removeInstalledHooks();
            HyprlandAPI::removeFunctionHook(handle, hook);
            return false;
        }
        *spec->destination = hook;
    }
    return true;
}

} // namespace

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    g_plugin = handle;
    const auto version = HyprlandAPI::getHyprlandVersion(handle);
    if (version.hash != REQUIRED_HASH) {
        LOG(Log::ERR, "Omarchy Lens requires Hyprland ABI {}; running {}. No hooks installed.", REQUIRED_HASH, version.hash);
        throw std::runtime_error("Omarchy Lens requires a different Hyprland ABI");
    }

    if (!installHooks(handle)) {
        LOG(Log::ERR, "Omarchy Lens: required pinned methods are unavailable; no service enabled");
        throw std::runtime_error("Omarchy Lens hook installation failed");
    }

    g_enabled = true;
    g_openListener = Event::bus()->m_events.window.openLate.listen([](const PHLWINDOW& window) { beginWindow(window); });
    g_fullscreenListener = Event::bus()->m_events.window.fullscreen.listen([](const PHLWINDOW& window) {
        if (g_enabled && window && g_windows.find(window.get()) != g_windows.end())
            ensureAnimationTimer();
    });

    const auto startupWindows = Desktop::windowState()->windows();
    for (const auto& window : startupWindows)
        beginWindow(window);

    return {"omarchy-lens", "Lens native window-density service", "Omarchy Lens", "0.1"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_enabled = false;
    g_openListener = {};
    g_fullscreenListener = {};
    if (g_timer) {
        auto timer = g_timer;
        timer->cancel();
        if (g_pEventLoopManager)
            g_pEventLoopManager->removeTimer(timer);
        g_timer.reset();
    }

    struct RestoreEntry {
        PHLWINDOW window;
        bool suspended;
    };
    std::vector<RestoreEntry> restore;
    restore.reserve(g_windows.size());
    for (auto& [raw, state] : g_windows) {
        (void)raw;
        if (auto window = state.window.lock()) {
            const bool suspended = windowDisposition(window) == Lens::WindowDisposition::FullscreenSuspended;
            restore.push_back({std::move(window), suspended});
        }
    }
    g_windows.clear();
    for (const auto& entry : restore) {
        Lens::restoreWindow(
            entry.window, entry.suspended,
            [](const PHLWINDOW& window) { window->sendWindowSize(true); },
            [](const PHLWINDOW& window) {
                if (g_pHyprRenderer)
                    g_pHyprRenderer->damageWindow(window, true);
            });
    }

    removeInstalledHooks();
    g_plugin = nullptr;
}
