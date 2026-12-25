#pragma once
#include "Heap.h"
#include <algorithm>
#include <sys/mman.h>
#include <unistd.h>

// Separate object lifetime from guest virtual addresses. An unlinked file
// backs all views, so a second mapping sees writes through the first.
struct Mapper {
    static constexpr u32 invalid=0x80010002, noMemory=0x80010004, missing=0x80010005,
                         busy=0x8001000a, badAlignment=0x80010010;
    struct Object { int fd; u32 size, views; };
    std::map<u32,Object> objects;
    std::map<u32,u32> areas, views;
    GuestHeap& heap;
    u32& nextID;
    Mapper(GuestHeap& heap, u32& nextID):heap(heap),nextID(nextID) {}
    ~Mapper() { for (auto& [id,obj]:objects) close(obj.fd); }

    u32 reserve(u32 size, u32 alignment, u32 out) {
        alignment=std::max(alignment,0x10000000u);
        if (!size || size%0x10000000 || (alignment & (alignment-1))) return badAlignment;
        auto align=[alignment](u64 a) { return (a+alignment-1)&~u64(alignment-1); };
        u64 at=align(0x30000000);
        for (auto [addr,len]:areas) {
            if (at+size<=addr) break;
            at=align(u64(addr)+len);
        }
        if (at+size>0xc0000000) return noMemory;
        areas[at]=size;
        st32(guest(out,4),at);
        return 0;
    }
    u32 release(u32 addr) {
        if (!areas.count(addr)) return invalid;
        auto v=views.lower_bound(addr);
        if (v!=views.end() && v->first<addr+areas.at(addr)) return busy;
        areas.erase(addr);
        return 0;
    }
    u32 create(u32 size,u32 flags,u32 out) {
        if (!size || size%((flags&0xf00)==0x200 ? 0x10000 : 0x100000)) return badAlignment;
        if (size>heap.available) return noMemory;
        char path[]="memory-XXXXXX";
        int fd=mkstemp(path);
        if (fd<0) return noMemory;
        if (unlink(path) || ftruncate(fd,size)) { close(fd); return noMemory; }
        heap.available-=size;
        objects.emplace(nextID,Object{fd,size,0});
        st32(guest(out,4),nextID);
        nextID+=0x100;
        return 0;
    }
    u32 attach(u32 addr, u32 id, u32 flags) {
        if (!objects.count(id)) return missing;
        auto& obj=objects.at(id);
        auto a=areas.upper_bound(addr);
        if (addr%0x10000 || a==areas.begin() || (flags&0xc0000)==0xc0000) return invalid;
        --a;
        if (u64(addr)+obj.size>u64(a->first)+a->second) return invalid;
        for (auto [v,key]:views)
            if (v<addr+obj.size && addr<v+objects.at(key).size) return busy;
        mapGuest(addr,obj.size);
        u8* p=guest(addr,obj.size);
        int prot=PROT_READ | ((flags&0x80000) ? 0 : PROT_WRITE);
        if (mmap(p,obj.size,prot,MAP_SHARED|MAP_FIXED,obj.fd,0)==MAP_FAILED) {
            releaseGuest(addr,obj.size);
            return noMemory;
        }
        ++obj.views;
        views[addr]=id;
        return 0;
    }
    u32 detach(u32 addr, u32 out) {
        if (!views.count(addr)) return invalid;
        u32 id=views.at(addr);
        auto& obj=objects.at(id);
        releaseGuest(addr,obj.size);
        --obj.views;
        views.erase(addr);
        if (out) st32(guest(out,4),id);
        return 0;
    }
    u32 destroy(u32 id) {
        if (!objects.count(id)) return missing;
        auto& obj=objects.at(id);
        if (obj.views) return busy;
        close(obj.fd);
        heap.available+=obj.size;
        objects.erase(id);
        return 0;
    }
};
