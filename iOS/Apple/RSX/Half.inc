    // Emit binary16 bits directly. On the M1 Pro the native pack truncated
    // dynamic inputs, while constant folding used round-to-nearest-even.
    Id apple_half(Id value) {
        float c;
        if (kf(value, c)) return u(to_half(c));
        auto shr = [&](Id x, u32 n) { return op(spv::OpShiftRightLogical, t_u32, {x, u(n)}); };
        auto mask = [&](Id x, u32 m) { return op(spv::OpBitwiseAnd, t_u32, {x, u(m)}); };
        auto plus = [&](Id x, Id y) { return op(spv::OpIAdd, t_u32, {x, y}); };
        Id bits = op(spv::OpBitcast, t_u32, {value});
        Id mag = mask(bits, 0x7fffffff);
        auto below = [&](u32 limit, Id lo, Id hi) {
            Id test = op(spv::OpULessThan, t_bool, {mag, u(limit)});
            return op(spv::OpSelect, t_u32, {test, lo, hi});
        };
        // Rebase the exponent, add half a step minus one, then the retained low bit.
        Id bias = plus(u(0xfffu - 0x38000000u), mask(shr(mag, 13), 1));
        Id normal = shr(plus(mag, bias), 13);
        // Spacing at 0.5f equals one binary16 subnormal step (2^-24).
        Id small = op(spv::OpFAdd, t_f32, {op(spv::OpBitcast, t_f32, {mag}), f(0.5f)});
        Id tiny = op(spv::OpISub, t_u32, {op(spv::OpBitcast, t_u32, {small}), u(0x3f000000)});
        Id nanBits = op(spv::OpBitwiseOr, t_u32, {u(0x7e00), mask(shr(mag, 13), 0x3ff)});
        Id large = below(0x7f800001, u(0x7c00), nanBits);
        Id result = below(0x38800000, tiny, below(0x47800000, normal, large));
        return op(spv::OpBitwiseOr, t_u32, {mask(shr(bits, 16), 0x8000), result});
    }
    Id pack_half(Id lo, Id hi) {
        float a, b;
        if (kf(lo, a) && kf(hi, b)) return u((u32)to_half(a) | (u32)to_half(b) << 16);
        Id low = apple_half(lo), high = apple_half(hi);
        return op(spv::OpBitwiseOr, t_u32, {low, op(spv::OpShiftLeftLogical, t_u32, {high, u(16)})});
    }
