from pathlib import Path
root=Path(__file__).resolve().parents[2]
src=root/'upstream/runtime/include/kz'
dst=root/'build/overlay/kz'
dst.mkdir(parents=True,exist_ok=True)
s=(src/'spu_ops.h').read_text()
s=s[:s.index('#define KZ_DP(')]+'#include "dp.inc"\n'+s[s.index('SPUOP V dfma('):]
s=s[:s.index('    KZ_DP("vcvtps2pd')]+'''    DPMode m(c);
    auto v=(uint32x2_t)vget_low_u32((uint32x4_t)x);
    auto mask=vdup_n_u32(0x7fffffff);
    v=vbic_u32(v,vand_u32(mask,vclt_u32(vand_u32(v,mask),vdup_n_u32(0x800000))));
    r=vcvt_f64_f32((float32x2_t)v); return dp_nan(r,qnan64()); }
SPUOP V frds(const SpuContext& c,V a) { DPMode m(c);
    __m128 r=_mm_cvtpd_ps(clean64(a));
'''+s[s.index('    r = _mm_blendv_ps',s.index('SPUOP V frds')):]
(dst/'spu_ops.h').write_text(s)
