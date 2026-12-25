namespace rsx {
std::atomic<u32> watch_epoch{1}, watch_waiting{0};
std::atomic<u64> stat_write_faults{0}, stat_read_faults{0};

namespace {
constexpr u32 pageSize=4096, pageCount=1u<<20;
std::atomic<bool> gpuOwned[pageCount];
std::atomic<u32> generations[pageCount];

struct Pages {
    u32 first;
    u32 end;
};

Pages pages(u32 address,u32 size) {
    if (!size) return {};
    return {address/pageSize,u32(std::min(1ull<<32,u64(address)+size+pageSize-1)/pageSize)};
}

void changeOwnership(u32 address,u32 size,bool gpu,bool alwaysInvalidate) {
    const auto range=pages(address,size);
    bool changed=false;
    for (u32 page=range.first;page<range.end;++page) {
        if (gpuOwned[page].exchange(gpu)!=gpu || alwaysInvalidate) {
            generations[page].fetch_add(1,std::memory_order_relaxed);
            changed=true;
        }
    }
    if (changed) watch_epoch.fetch_add(1,std::memory_order_release);
}
}

void watch_init(void (*)(u32),bool (*)(u32)) {}
void watch_reclose() {}
void watch_service() {}
void watch_wake() {}
void watch_cool(u32,u32) {}

u64 watch_sum(u32 address,u32 size,bool,bool& hot) {
    // Without page protection an ordinary guest store can always change memory.
    // The texture cache compares content at each new guest command submission.
    hot=true;
    const auto range=pages(address,size);
    u64 sum=0;
    for (u32 page=range.first;page<range.end;++page)
        sum+=generations[page].load(std::memory_order_relaxed);
    return sum;
}

u32 watch_gen(u32 address) { return generations[address/pageSize].load(); }
bool watch_arm(u32,u32) { return false; }
bool watch_is_gpu_owned(u32 address,u32 size) {
    const auto range=pages(address,size);
    for (u32 page=range.first;page<range.end;++page)
        if (gpuOwned[page].load()) return true;
    return false;
}

void chores_before_write(u32 address,u32 size);
void watch_gpu_owned(u32 address,u32 size) {
    chores_before_write(address,size);
    changeOwnership(address,size,true,false);
}
void watch_guest_owned(u32 address,u32 size,bool) {
    changeOwnership(address,size,false,false);
}
void watch_write_begin(u32 address,u32 size) {
    chores_before_write(address,size);
    changeOwnership(address,size,false,true);
}
void watch_discard(u32 address,u32 size) {
    changeOwnership(address,size,false,true);
}
