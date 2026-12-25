#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace rsx {
enum class BlockTexture { bc1, bc2, bc3 };

inline void decodeBlocks(const uint8_t* source, uint8_t* destination, unsigned width,
                         unsigned height, unsigned depth, BlockTexture format) {
    using Pixel = std::array<uint8_t, 4>;
    const auto rgb565 = [](unsigned value) {
        const unsigned r = value >> 11, g = (value >> 5) & 63, b = value & 31;
        return Pixel{uint8_t((b << 3) | (b >> 2)), uint8_t((g << 2) | (g >> 4)),
                     uint8_t((r << 3) | (r >> 2)), 255};
    };
    const bool bc1 = format == BlockTexture::bc1;
    for (unsigned z = 0; z < depth; ++z) {
        for (unsigned y = 0; y < height; y += 4) {
            for (unsigned x = 0; x < width; x += 4) {
                const auto* colors = source + (bc1 ? 0 : 8);
                const unsigned c0 = colors[0] | unsigned(colors[1]) << 8;
                const unsigned c1 = colors[2] | unsigned(colors[3]) << 8;
                std::array<Pixel, 4> palette{rgb565(c0), rgb565(c1)};
                if (bc1 && c0 <= c1) {
                    for (unsigned channel = 0; channel < 3; ++channel)
                        palette[2][channel] = (palette[0][channel] + palette[1][channel]) / 2;
                    palette[2][3] = 255;
                } else {
                    for (unsigned channel = 0; channel < 3; ++channel) {
                        palette[2][channel] = (2 * palette[0][channel] + palette[1][channel]) / 3;
                        palette[3][channel] = (palette[0][channel] + 2 * palette[1][channel]) / 3;
                    }
                    palette[2][3] = palette[3][3] = 255;
                }
                std::array<uint8_t, 8> alpha{};
                uint64_t alphaIndices = 0;
                if (format == BlockTexture::bc3) {
                    alpha[0] = source[0];
                    alpha[1] = source[1];
                    const unsigned last = alpha[0] > alpha[1] ? 7 : 5;
                    for (unsigned i = 1; i < last; ++i)
                        alpha[i + 1] = ((last - i) * alpha[0] + i * alpha[1]) / last;
                    if (last == 5) alpha[7] = 255;
                    for (unsigned i = 0; i < 6; ++i) alphaIndices |= uint64_t(source[i + 2]) << (8 * i);
                }
                for (unsigned dy = 0; dy < std::min(4u, height - y); ++dy) {
                    for (unsigned dx = 0; dx < std::min(4u, width - x); ++dx) {
                        const unsigned index = dy * 4 + dx;
                        Pixel p = palette[(colors[4 + dy] >> (2 * dx)) & 3];
                        if (format == BlockTexture::bc2) p[3] = ((source[index / 2] >> (4 * (index % 2))) & 15) * 17;
                        if (format == BlockTexture::bc3) p[3] = alpha[(alphaIndices >> (3 * index)) & 7];
                        auto* dst = destination + ((size_t(z) * height + y + dy) * width + x + dx) * 4;
                        std::copy(p.begin(), p.end(), dst);
                    }
                }
                source += bc1 ? 8 : 16;
            }
        }
    }
}
}
