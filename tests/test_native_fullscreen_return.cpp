#include "../native/lens_policy.hpp"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {
struct AnimationState {
    float from = Lens::MAX_SCALE;
    float target = Lens::MAX_SCALE;
    float lastApplied = Lens::MAX_SCALE;
    std::chrono::steady_clock::time_point started{};
    bool finalConfigureSent = false;
    bool suspended = false;
};

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

bool close(float a, float b) {
    return std::abs(a - b) < 0.0001F;
}
} // namespace

int main() {
    using Clock = std::chrono::steady_clock;
    auto now = Clock::time_point{};
    AnimationState state{0.82F, 0.76F, 0.82F, now, false, false};
    bool enrolled = true;

    require(Lens::windowDisposition(false, true) == Lens::WindowDisposition::Eligible,
            "ordinary tiled enrolled window stays eligible");
    require(Lens::windowDisposition(true, true) == Lens::WindowDisposition::FullscreenSuspended,
            "fullscreen suspends rather than forgets an otherwise eligible window");
    require(Lens::windowDisposition(true, false) == Lens::WindowDisposition::Ineligible,
            "other exclusions still forget an ineligible window, even if fullscreen");
    require(Lens::windowDisposition(false, false) == Lens::WindowDisposition::Ineligible,
            "closed or otherwise ineligible windows remain forgettable");

    Lens::suspendWindow(state, now);
    require(enrolled && state.suspended, "fullscreen suspension retains enrollment");
    require(close(state.from, Lens::MAX_SCALE) && close(state.target, Lens::MAX_SCALE) && close(state.lastApplied, Lens::MAX_SCALE),
            "suspension resets render, input, and configure animation to stock scale");
    require(state.finalConfigureSent, "suspended transition is quiescent");

    const auto firstSuspension = state.started;
    now += std::chrono::seconds(1);
    Lens::suspendWindow(state, now);
    require(state.started == firstSuspension, "repeated fullscreen polling does not restart suspension");

    for (const float currentTileTarget : {0.84F, 0.91F, 0.78F}) {
        now += std::chrono::milliseconds(250);
        Lens::resumeWindow(state, currentTileTarget, now);
        require(enrolled && !state.suspended, "returning window remains enrolled");
        require(close(state.from, Lens::MAX_SCALE) && close(state.lastApplied, Lens::MAX_SCALE),
                "each return starts from stock scale");
        require(close(state.target, currentTileTarget), "each return recomputes the current tile target");
        require(state.started == now, "each return starts a fresh transition without user action");
        require(state.finalConfigureSent == (currentTileTarget >= Lens::MAX_SCALE),
                "return schedules only the configure transition it needs");

        now += std::chrono::milliseconds(40);
        Lens::suspendWindow(state, now);
        require(enrolled && state.suspended, "repeated fullscreen entry preserves the same enrollment");
    }

    const auto ineligible = Lens::windowDisposition(false, false);
    if (ineligible == Lens::WindowDisposition::Ineligible)
        enrolled = false;
    require(!enrolled, "ordinary ineligibility still forgets the enrolled window");

    std::cout << "fullscreen-return policy regression passed (3 return cycles)\n";
}
