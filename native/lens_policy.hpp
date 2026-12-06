#pragma once

#include <algorithm>
#include <cmath>

namespace Lens {

inline constexpr float MIN_SCALE = 0.75F;
inline constexpr float MAX_SCALE = 1.0F;
inline constexpr double EASE_SECONDS = 0.20;

enum class WindowDisposition {
    Eligible,
    FullscreenSuspended,
    Ineligible,
};

inline constexpr WindowDisposition windowDisposition(bool fullscreen, bool otherwiseEligible) noexcept {
    if (!otherwiseEligible)
        return WindowDisposition::Ineligible;
    return fullscreen ? WindowDisposition::FullscreenSuspended : WindowDisposition::Eligible;
}

template <typename State, typename TimePoint>
inline void suspendWindow(State& state, const TimePoint& now) {
    if (state.suspended)
        return;
    state.suspended = true;
    state.from = MAX_SCALE;
    state.target = MAX_SCALE;
    state.lastApplied = MAX_SCALE;
    state.started = now;
    state.finalConfigureSent = true;
}

template <typename State, typename TimePoint>
inline void resumeWindow(State& state, float target, const TimePoint& now) {
    state.suspended = false;
    state.from = MAX_SCALE;
    state.target = target;
    state.lastApplied = MAX_SCALE;
    state.started = now;
    state.finalConfigureSent = target >= MAX_SCALE;
}

inline float dimensionScale(double value, double low, double high) {
    if (!std::isfinite(value) || value <= 0.0)
        return MAX_SCALE;

    const double fraction = std::clamp((value - low) / (high - low), 0.0, 1.0);
    return MIN_SCALE + (MAX_SCALE - MIN_SCALE) * static_cast<float>(fraction);
}

inline float targetScale(double width, double height) {
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0 || height <= 0.0)
        return MAX_SCALE;

    return std::min(dimensionScale(width, 425.0, 685.0), dimensionScale(height, 390.0, 650.0));
}

inline float ease(float from, float to, double elapsedSeconds) {
    if (elapsedSeconds <= 0.0)
        return from;
    const double t = std::clamp(elapsedSeconds / EASE_SECONDS, 0.0, 1.0);
    const double eased = t * t * (3.0 - 2.0 * t);
    return from + (to - from) * static_cast<float>(eased);
}

} // namespace Lens
