#include "Host.h"
#include "runtime.h"
#include <mutex>

// K2XPC reserves the unused word after each import stub for native callbacks.
u32 installNativeCallback(u32 descriptor, PPUFunc* fn) {
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    for (u32 index=0; index<kz_import_count; ++index) {
        const u32 code=kz_imports[index].stub+4;
        if (code<kz_text_begin || code>=kz_text_end || code%4) continue;
        auto& slot=kz_func_table[(code-kz_text_begin)/4];
        if (slot) continue;
        slot=fn;
        auto* entry=guest(descriptor,8);
        st32(entry,code);
        st32(entry+4,0);
        return descriptor;
    }
    stop("no native callback slot");
}

void guest_call(PPUContext& ctx,u32 descriptor) {
    auto* entry=guest(descriptor,8);
    const u32 code=ld32(entry);
    if (code<kz_text_begin || code>=kz_text_end || code%4)
        stop("bad guest callback address");
    auto* fn=kz_func_table[(code-kz_text_begin)/4];
    if (!fn) stop("unmapped guest callback");
    const u64 toc=ctx.r[2];
    ctx.r[2]=ld32(entry+4);
    fn(ctx,g_mem);
    ctx.r[2]=toc;
}
