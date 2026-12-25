#pragma once
#include <array>
#include <cstdint>
#include <optional>

// One packet of the PS3 graphics command queue. The caller supplies word
// reads in RSX IO space and handles the decoded method writes.
struct RsxFifo {
    enum class Result { progress, idle, waitingForProducer, invalid };

    std::uint32_t get = 0;
    std::optional<std::uint32_t> returnAddress;

    template<class Read, class Write>
    Result step(std::uint32_t put, Read read, Write write) {
        if ((get | put) & 3) return Result::invalid;
        if (get == put) return Result::idle;
        auto word = read(get);
        if (!word) return Result::invalid;
        const std::uint32_t header = *word;
        if (header == (0x20000000 | get) || header == (get | 1))
            return Result::waitingForProducer;

        if ((header & 0xE0000003) == 0x20000000) {
            get = header & 0x1FFFFFFC;
        } else if ((header & 3) == 1) {
            get = header & ~3u;
        } else if ((header & 3) == 2) {
            if (returnAddress || get > UINT32_MAX-4) return Result::invalid;
            returnAddress = get+4;
            get = header & ~3u;
        } else if ((header & 0xFFFF0003) == 0x00020000) {
            if (!returnAddress) return Result::invalid;
            get = *returnAddress;
            returnAddress.reset();
        } else if ((header & 0xA0030003) == 0) {
            const std::uint32_t count = (header >> 18) & 0x7ff;
            const std::uint32_t method = header & 0xfffc;
            const std::uint32_t stride = (header & 0x40000000) ? 0 : 4;
            const std::uint32_t bytes = 4+count*4;
            if (get > UINT32_MAX-bytes || (count && method + stride*(count-1) > 0xfffc))
                return Result::invalid;
            std::array<std::uint32_t,0x7ff> arguments;
            for (std::uint32_t i=0; i<count; ++i) {
                auto value = read(get+4+i*4);
                if (!value) return Result::invalid;
                arguments[i] = *value;
            }
            for (std::uint32_t i=0; i<count; ++i) write(method+i*stride,arguments[i]);
            get += bytes;
        } else {
            return Result::invalid;
        }
        return Result::progress;
    }
};
