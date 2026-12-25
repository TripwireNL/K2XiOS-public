#pragma once
#include "Host.h"
#include <map>

struct GuestHeap {
    static constexpr u32 start=0x20000000, capacity=0x10000000;
    std::map<u32,u32> blocks, containers;
    u32 available=capacity;

    u32 allocate(u32 size, u32 alignment) {
        if (!size || size>available || size%alignment) return 0;
        auto align = [alignment](u32 a) { return (a+alignment-1)&~(alignment-1); };
        u32 at=start;
        for (auto [addr,n]:blocks) {
            if (at+size<=addr) break;
            at=align(addr+n);
        }
        if (at+size>start+capacity) return 0;
        mapGuest(at,size);
        blocks.emplace(at,size);
        available-=size;
        return at;
    }
    bool release(u32 addr) {
        auto i=blocks.find(addr);
        if (i==blocks.end()) return false;
        releaseGuest(addr,i->second);
        available+=i->second;
        blocks.erase(i);
        return true;
    }
};
