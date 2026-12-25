// DP consumes signed zero for denormal inputs, but preserves denormal results.
struct DPMode {
    uint32_t old = guestCSR();
    explicit DPMode(const SpuContext &c) { setGuestCSR(c.dp_csr); }
    ~DPMode() { setGuestCSR(old); }
};
inline __m128d clean64(V x) {
    auto bits = vreinterpretq_u64_s64((int64x2_t)x);
    auto small = vcltq_u64(vandq_u64(bits, vdupq_n_u64(INT64_MAX)), vdupq_n_u64(1ull << 52));
    return (__m128d)vbicq_u64(bits, vandq_u64(small, vdupq_n_u64(INT64_MAX)));
}
SPUOP V dfa(const SpuContext &c, V a, V b) {
    DPMode m(c);
    return dp_nan(_mm_add_pd(clean64(a), clean64(b)), qnan64());
}
SPUOP V dfs(const SpuContext &c, V a, V b) {
    DPMode m(c);
    return dp_nan(_mm_sub_pd(clean64(a), clean64(b)), qnan64());
}
SPUOP V dfm(const SpuContext &c, V a, V b) {
    DPMode m(c);
    return dp_nan(_mm_mul_pd(clean64(a), clean64(b)), qnan64());
}
SPUOP __m128d dp_fma(const SpuContext &c, V a, V b, V t) {
    DPMode m(c);
    return vfmaq_f64(clean64(t), clean64(a), clean64(b));
}
SPUOP __m128d dp_fms(const SpuContext &c, V a, V b, V t) {
    DPMode m(c);
    return vfmaq_f64(vnegq_f64(clean64(t)), clean64(a), clean64(b));
}
