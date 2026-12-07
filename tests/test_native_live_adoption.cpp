#include "../native/lens_policy.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
struct EnrollmentState {
    std::weak_ptr<int> window;
    std::chrono::steady_clock::time_point started{};
    float target = Lens::MAX_SCALE;
    int starts = 0;
    bool suspended = false;
};

struct AnimationState {
    float from = 0.82F;
    float target = 0.76F;
    float lastApplied = 0.82F;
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
} // namespace

int main() {
    using Clock = std::chrono::steady_clock;
    std::unordered_map<int*, EnrollmentState> enrolled;

    // A startup snapshot and an openLate callback can report the same object.
    // The second enrollment must leave its transition intact.
    auto liveOwner = std::make_shared<int>(1);
    auto liveWindow = std::shared_ptr<int>(liveOwner, liveOwner.get());
    const auto originalStart = Clock::time_point{} + std::chrono::seconds(3);
    EnrollmentState liveState;
    liveState.window = liveWindow;
    liveState.started = originalStart;
    liveState.target = 0.78F;
    liveState.starts = 1;
    enrolled.emplace(liveWindow.get(), liveState);

    const bool duplicate = Lens::hasLiveEnrollment(enrolled, liveWindow);
    if (!duplicate) {
        ++enrolled[liveWindow.get()].starts;
        enrolled[liveWindow.get()].started = Clock::now();
        enrolled[liveWindow.get()].target = Lens::MAX_SCALE;
    }
    require(duplicate, "the same live window is already enrolled");
    require(enrolled.size() == 1 && enrolled.at(liveWindow.get()).starts == 1,
            "duplicate enrollment does not restart the animation");
    require(enrolled.at(liveWindow.get()).started == originalStart && enrolled.at(liveWindow.get()).target == 0.78F,
            "duplicate enrollment preserves transition state");

    // Reuse one raw address after the old object's weak reference expires.
    // A stale map entry must be removed before the new object is admitted.
    int addressToken = 0;
    auto oldOwner = std::make_shared<int>(2);
    auto oldWindow = std::shared_ptr<int>(oldOwner, &addressToken);
    EnrollmentState oldState;
    oldState.window = oldWindow;
    oldState.starts = 1;
    std::unordered_map<int*, EnrollmentState> reusedAddress;
    reusedAddress.emplace(&addressToken, oldState);
    oldWindow.reset();
    oldOwner.reset();

    auto replacementOwner = std::make_shared<int>(3);
    auto replacement = std::shared_ptr<int>(replacementOwner, &addressToken);
    require(!Lens::hasLiveEnrollment(reusedAddress, replacement), "an expired enrollment is not treated as a duplicate");
    require(reusedAddress.empty(), "the expired entry is erased before address reuse");

    // An otherwise eligible window first seen fullscreen remains enrolled at
    // stock scale without entering an active configure transition.
    auto now = Clock::time_point{} + std::chrono::seconds(5);
    AnimationState fullscreen;
    fullscreen.started = now - std::chrono::seconds(1);
    Lens::suspendWindow(fullscreen, now);
    require(fullscreen.suspended && fullscreen.finalConfigureSent, "fullscreen enrollment is suspended and quiescent");
    require(fullscreen.from == Lens::MAX_SCALE && fullscreen.target == Lens::MAX_SCALE && fullscreen.lastApplied == Lens::MAX_SCALE,
            "fullscreen enrollment remains at stock 100 percent");
    require(fullscreen.started == now, "fullscreen enrollment starts no stale animation");

    // Disable cleanup must request stock sizing and repaint in that order for
    // adjusted windows, while a never-adjusted fullscreen window stays quiet.
    std::vector<std::string> effects;
    Lens::restoreWindow(liveWindow, false,
                        [&](const auto&) { effects.emplace_back("configure"); },
                        [&](const auto&) { effects.emplace_back("repaint"); });
    require(effects == std::vector<std::string>{"configure", "repaint"},
            "off restoration configures stock geometry before repaint");
    effects.clear();
    Lens::restoreWindow(liveWindow, true,
                        [&](const auto&) { effects.emplace_back("configure"); },
                        [&](const auto&) { effects.emplace_back("repaint"); });
    require(effects.empty(), "off cleanup does not reconfigure an untouched fullscreen window");

    std::cout << "live-adoption policy regression passed (duplicate, expired address, fullscreen, off restoration)\n";
}
