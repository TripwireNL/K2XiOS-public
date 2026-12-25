#include "Host.h"
#include <algorithm>
#include <iterator>
#include <sys/mman.h>
#include <unistd.h>
#include <mutex>
#include <vector>

u8* g_mem;
namespace {
constexpr u64 space = 1ull << 32;
std::mutex mapLock;
struct Mapping { u32 start, size; };
std::vector<Mapping> mapped;

bool mappedRange(u32 address,u32 size) {
    const u64 requestedEnd=u64(address)+size;
    if (requestedEnd>space) return false;
    auto it=std::upper_bound(mapped.begin(),mapped.end(),address,
        [](u32 value,const Mapping& region) { return value<region.start; });
    if (it==mapped.begin()) return false;
    --it;
    u64 end=u64(it->start)+it->size;
    if (address>end) return false;
    while (requestedEnd>end) {
        if (++it==mapped.end() || it->start!=end) return false;
        end+=it->size;
    }
    return true;
}

}
void reserveGuest() {
    g_mem = static_cast<u8*>(mmap(nullptr, space+65536, PROT_NONE,
                                  MAP_ANON|MAP_PRIVATE, -1, 0));
    if (g_mem == MAP_FAILED) stop("guest reservation");
}
[[noreturn]] void stop(const char* reason) {
    fprintf(stderr, "STOP %s\n", reason);
    std::_Exit(3);
}
void mapGuest(u32 addr, u32 size) {
    std::lock_guard guard(mapLock);
    if (!addr || !size || u64(addr) + size > space) stop("invalid guest range");
    const auto where=std::lower_bound(mapped.begin(),mapped.end(),addr,
        [](const Mapping& region,u32 value) { return region.start<value; });
    if ((where!=mapped.end() && where->start<u64(addr)+size) ||
        (where!=mapped.begin() && u64(std::prev(where)->start)+std::prev(where)->size>addr))
        stop("guest range overlap");
    const u32 page = getpagesize(), start = addr & ~(page - 1);
    if (mprotect(g_mem + start, u64(addr) + size - start, PROT_READ | PROT_WRITE))
        stop("mprotect");
    mapped.insert(where,{addr,size});
}
u8* guest(u32 addr, u32 size) {
    std::lock_guard guard(mapLock);
    if (mappedRange(addr,size)) return g_mem+addr;
    fprintf(stderr, "invalid guest pointer %08x size %u\n", addr, size);
    stop("guest memory");
}
bool mappedGuest(u32 addr, u32 size) {
    std::lock_guard guard(mapLock);
    return mappedRange(addr,size);
}
void releaseGuest(u32 addr, u32 size) {
    std::lock_guard guard(mapLock);
    for (auto it=mapped.begin(); it!=mapped.end(); ++it) {
        if (it->start!=addr || it->size!=size) continue;
        // Only replace pages inside our own aligned anonymous reservation.
        if (addr%getpagesize() || size%getpagesize() ||
            mmap(g_mem+addr,size,PROT_NONE,MAP_FIXED|MAP_PRIVATE|MAP_ANON,-1,0) == MAP_FAILED)
            stop("guest decommit");
        mapped.erase(it);
        return;
    }
    stop("unknown guest allocation");
}
