#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>

struct AudioStartupTrace {
    static constexpr unsigned window = 375;
    using Clock = std::chrono::steady_clock;

    void observe(int port, unsigned slot, const std::uint8_t* samples, unsigned bytes) {
        if (count == window) return;
        const auto now = Clock::now();
        if (count) {
            const auto gap = std::chrono::duration<double, std::milli>(now - previous).count();
            longestGap = std::max(longestGap, gap);
        }
        previous = now;

        std::uint32_t signature = 2166136261;
        bool hasSignal = false;
        for (unsigned i = 0; i < bytes; ++i) {
            signature = (signature ^ samples[i]) * 16777619;
            // Ignore the sign bit so negative zero counts as silence.
            hasSignal |= (samples[i] & (i % 4 == 0 ? 0x7f : 0xff)) != 0;
        }
        if (hasSignal) {
            if (!firstSignal) firstSignal = count + 1;
            if (seen[slot] && signatures[slot] == signature) ++repeated;
        } else {
            ++silent;
        }
        seen[slot] = true;
        signatures[slot] = signature;
        if (++count == window) {
            std::fprintf(stderr, "audio: port %d first %u blocks, first signal at block %u, %u silent, "
                         "%u repeated from previous ring cycle, longest mixer gap %.1f ms\n",
                         port, count, firstSignal, silent, repeated, longestGap);
        }
    }

private:
    Clock::time_point previous;
    std::array<std::uint32_t, 32> signatures{};
    std::array<bool, 32> seen{};
    unsigned count = 0, firstSignal = 0, silent = 0, repeated = 0;
    double longestGap = 0;
};
