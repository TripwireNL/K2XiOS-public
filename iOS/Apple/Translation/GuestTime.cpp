#include <kz/ppu_context.h>
#include <chrono>
#include <mutex>

namespace {
using Clock = std::chrono::steady_clock;
std::mutex lock;
Clock::time_point pausedAt;
Clock::duration pausedTime{};
bool paused = false;

u64 guestTicks(u64 frequency) {
    std::lock_guard guard(lock);
    auto now = paused ? pausedAt : Clock::now();
    auto elapsed = now.time_since_epoch() - pausedTime;
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    return ns / 1000000000 * frequency + (ns % 1000000000) * frequency / 1000000000;
}
}

void kz_clock_stop(bool stop) {
    std::lock_guard guard(lock);
    if (paused == stop) return;
    if (stop) pausedAt = Clock::now();
    else pausedTime += Clock::now() - pausedAt;
    paused = stop;
}
u64 kz_guest_us() { return guestTicks(1000000); }
u64 kz_timebase() { return guestTicks(79800000); }
