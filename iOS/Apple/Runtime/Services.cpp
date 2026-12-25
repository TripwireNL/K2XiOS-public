#include "Mapper.h"
#include "Graphics.h"

#include <cstring>
#include <algorithm>
#include <deque>
#include <ctime>
#include <thread>
#include <chrono>
#include <atomic>
#include <condition_variable>
static GuestHeap heap;
static std::mutex serviceLock;
u32 mem_alloc(u32 size,u32 alignment) {
    std::lock_guard lock(serviceLock);
    return heap.allocate(size,alignment);
}
bool mem_free(u32 address) {
    std::lock_guard lock(serviceLock);
    return heap.release(address);
}
static std::condition_variable mutexChanged;
static std::map<u32,u32> modules;
static u32 moduleContainer;
struct Callback { u32 function, argument; };
static Callback callbacks[4]{};
static bool patchRequested, padInitialized;
static bool npInitialized, netControlInitialized;
static std::map<u32,std::pair<u32,u32>> netCallbacks;
static std::atomic<bool> localPadConnected;
static std::atomic<u64> localPadState{0x0000808080800000};

extern "C" void setLocalPadState(u16 buttons, u8 rightX, u8 rightY, u8 leftX, u8 leftY, u8 leftTrigger, u8 rightTrigger) {
    const u64 state = u64(buttons) | (u64(rightX) << 16) | (u64(rightY) << 24) |
                      (u64(leftX) << 32) | (u64(leftY) << 40) |
                      (u64(leftTrigger) << 48) | (u64(rightTrigger) << 56);
    const auto previous = localPadState.exchange(state, std::memory_order_relaxed);
    if (buttons && buttons != u16(previous)) fprintf(stderr,"PAD local buttons %04x\n",unsigned(buttons));
    localPadConnected.store(true, std::memory_order_release);
}
static u32 portSettings[7];
static void contentSize(u32 address) {
    if (!address) return;
    auto* out=guest(address,12);
    st32(out,20u<<20); st32(out+4,0); st32(out+8,4);
}
struct ConditionWaiter {
    std::condition_variable changed;
    bool signalled=false;
};
static std::map<u32,std::deque<ConditionWaiter*>> conditions;
u32 nextObject = 0x8d000100;
static Mapper mapper(heap,nextObject);
static constexpr u32 invalid=0x80010002, missing=0x80010005, deadlock=0x80010008,
                     permission=0x80010009, busy=0x8001000a;
static void result(PPUContext& c, u32 v) { c.r[3] = (s64)(s32)v; }

static u32 mutexCall(u32 id, u32 address, u64 attr, std::unique_lock<std::mutex>& lock) {
    constexpr u32 freeOwner=0xffffffff, dead=0xfffffffe;
    u8* m = guest(address,24);
    auto owner=std::atomic_ref<u32>(*reinterpret_cast<u32*>(m));
    switch (id) {
    case 0x2f85c0ef: {
        u8* a = guest(attr,8);
        u32 recursion=ld32(a+4), protocol=ld32(a);
        if (recursion != 0x10 && recursion != 0x20) return invalid;
        memset(m,0,24);
        st32(m+8,protocol | recursion);
        owner.store(bs(freeOwner));
        return 0;
    }
    case 0xc3476d0c: {
        u32 expected=bs(freeOwner);
        return owner.compare_exchange_strong(expected,bs(dead)) ? 0 : busy;
    }
    case 0x1bc200f4: {
        if (owner.load()!=bs(currentID())) return permission;
        u32 count=ld32(m+12);
        if (!count) return permission;
        st32(m+12,count-1);
        if (count==1) {
            owner.store(bs(freeOwner));
            mutexChanged.notify_all();
        }
        return 0;
    }
    default:
        if (owner.load()==bs(currentID())) {
            if (!(ld32(m+8)&0x10)) return deadlock;
            st32(m+12,ld32(m+12)+1);
            return 0;
        }
        auto end=std::chrono::steady_clock::time_point::max();
        if (attr && attr<86400000000ull)
            end=std::chrono::steady_clock::now()+std::chrono::microseconds(attr);
        for (;;) {
            u32 expected=bs(freeOwner);
            if (owner.compare_exchange_strong(expected,bs(currentID()))) {
                st32(m+12,1);
                return 0;
            }
            if (expected==bs(dead)) return invalid;
            if (id==0xaeb78725) return busy;
            if (!ld32(m+8)) return missing;
            auto now=std::chrono::steady_clock::now();
            if (now>=end) return 0x8001000b;
            // Guest fast paths can clear the owner without going through the host.
            mutexChanged.wait_until(lock,std::min(end,now+std::chrono::milliseconds(1)));
        }
    }
}

static u32 waitCondition(PPUContext& c,std::unique_lock<std::mutex>& lock) {
    u8* cv=guest(c.r[3],8);
    u32 address=ld32(cv);
    auto it=conditions.find(ld32(cv+4));
    if (it==conditions.end()) return missing;
    auto& waiters=it->second;
    u8* mutex=guest(address,24);
    auto owner=std::atomic_ref<u32>(*reinterpret_cast<u32*>(mutex));
    if (owner.load()!=bs(currentID())) return permission;
    u32 depth=ld32(mutex+12);
    if (!depth) return permission;
    ConditionWaiter waiter;
    waiters.push_back(&waiter);
    st32(mutex+12,1);
    auto code=mutexCall(0x1bc200f4,address,0,lock);
    if (code) stop("condition mutex release");
    if (c.r[4] && c.r[4]<86400000000ull)
        waiter.changed.wait_for(lock,std::chrono::microseconds(c.r[4]),[&]{ return waiter.signalled; });
    else
        waiter.changed.wait(lock,[&]{ return waiter.signalled; });
    waiters.erase(std::find(waiters.begin(),waiters.end(),&waiter));
    code=mutexCall(0x1573dc3f,address,0,lock);
    if (code) return code;
    st32(mutex+12,depth);
    return waiter.signalled ? 0 : 0x8001000b;
}

static constexpr struct {
    u32 nid;
    const char* name;
} names[] = {
#include "nid_names.inc"
};
static void trace(PPUContext& c, const char* name, u32 id) {
    static thread_local std::map<u32,unsigned> calls;
    auto& count=calls[id];
    if (count>=20) return;
    ++count;
    fprintf(stderr,"T%08x %s [%08x] lr=%08x args=%llx,%llx,%llx,%llx,%llx,%llx\n",
        currentID(),name,id,(u32)c.lr,c.r[3],c.r[4],c.r[5],c.r[6],c.r[7],c.r[8]);
}
void kz_import(PPUContext& c, u8* base, u32 index) {
    if (index >= kz_import_count) stop("bad import index");
    auto e = kz_imports[index];
    const char* name = "unknown";
    for (auto n : names) if (n.nid == e.nid) name = n.name;
    trace(c,name,e.nid);
    if (dispatchRegisteredImport(name,c,base) || dispatchGraphics(name,c,base)) return;
    if (e.nid==0xaff080a4) exitWorker(c.r[3]);
    std::unique_lock lock(serviceLock);
    switch (e.nid) {
    // Headless startup uses the same disconnected network state as K2XPC.
    case 0xbd28fdbf:
        if (npInitialized) return result(c,0x8002aa02);
        npInitialized=true;
        return result(c,0);
    case 0x4885aa18:
        if (!npInitialized) return result(c,0x8002aa01);
        npInitialized=false;
        return result(c,0);
    case 0xe7dcd3b4: case 0x52a6b523:
    case 0x4026eac5: case 0xacb9ee8e:
        return result(c,npInitialized ? 0 : 0x8002aa01);
    case 0xbd5a59fc:
        if (netControlInitialized) return result(c,0x80130102);
        netControlInitialized=true;
        return result(c,0);
    case 0x105ee2cb:
        if (!netControlInitialized) return result(c,0x80130101);
        netControlInitialized=false;
        netCallbacks.clear();
        return result(c,0);
    case 0x8b3eba69:
        if (!netControlInitialized) return result(c,0x80130101);
        if (!c.r[3]) return result(c,0x80130107);
        st32(guest(c.r[3],4),0);
        return result(c,0);
    case 0x0ce13c6b:
        if (!netControlInitialized) return result(c,0x80130101);
        for (u32 slot=0;slot<4;++slot) {
            if (netCallbacks.contains(slot)) continue;
            netCallbacks.emplace(slot,std::pair<u32,u32>{c.r[3],c.r[4]});
            if (c.r[5]) st32(guest(c.r[5],4),slot);
            return result(c,0);
        }
        return result(c,0x80130103);
    case 0x901815c3:
        if (!netControlInitialized) return result(c,0x80130101);
        return result(c,netCallbacks.erase(c.r[3]) ? 0 : 0x80130104);
    case 0x1e7bff94: return result(c,mountCache(c));
    case 0x24a1ea07: return result(c,createWorker(c,base));
    case 0x3a5d726a: return result(c,gameParam(c,false));
    case 0xb7a45caf: return result(c,gameParam(c,true));
    case 0x718bf5f8: return result(c,fileCall(c,801));
    case 0xba901fe6: return result(c,fileCall(c,811));
    case 0x4d5ff8e2: return result(c,fileCall(c,802));
    case 0x2cb51f0d: return result(c,fileCall(c,804));
    case 0x3f61245c: return result(c,fileCall(c,805));
    case 0x5c74903d: return result(c,fileCall(c,806));
    case 0xff42dcc3: return result(c,fileCall(c,807));
    case 0x7de6dced: return result(c,fileCall(c,808));
    case 0xef3efa34: return result(c,fileCall(c,809));
    case 0xa397d042: return result(c,fileCall(c,818));
    // The platform can attach one local pad. The remaining ports stay disconnected.
    case 0x1cf98800:
        if (padInitialized) return result(c,0x80121101);
        padInitialized=true; return result(c,0);
    case 0x4d9b75d5: padInitialized=false; return result(c,0);
    case 0xa703a51d: {
        if (!padInitialized) return result(c,0x80121103);
        auto p=guest(c.r[3],124);
        memset(p,0,124); st32(p,7);
        if (localPadConnected.load(std::memory_order_acquire)) {
            st32(p+4,1); st32(p+12,1); st32(p+40,portSettings[0]);
            st32(p+68,7); // Standard pad report with pressure and neutral sensor values.
        }
        return result(c,0);
    }
    case 0x578e3c98: case 0x8b72cda1: case 0xf65544ee: {
        if (!padInitialized) return result(c,0x80121103);
        if (c.r[3]>6) return result(c,0x80121104);
        if (e.nid==0x578e3c98) { portSettings[c.r[3]]=c.r[4]; return result(c,0); }
        if (!c.r[4]) return result(c,0x80121104);
        const bool present = c.r[3]==0 && localPadConnected.load(std::memory_order_acquire);
        if (e.nid==0x8b72cda1) {
            if (!present) {
                st32(guest(c.r[4],4),0);
                return result(c,0x80121107);
            }
            const auto state = localPadState.load(std::memory_order_relaxed);
            const auto digital1 = u8(state), digital2 = u8(state>>8);
            auto pressure = [](u16 value) -> u16 { return value ? 255 : 0; };
            const u16 data[24] = {0,0,digital1,digital2,u8(state>>16),u8(state>>24),u8(state>>32),u8(state>>40),
                pressure(digital1&0x20),pressure(digital1&0x80),pressure(digital1&0x10),pressure(digital1&0x40),
                pressure(digital2&0x10),pressure(digital2&0x20),pressure(digital2&0x40),pressure(digital2&0x80),
                pressure(digital2&4),pressure(digital2&8),u8(state>>48),u8(state>>56),
                512,512,512,512};
            auto* p=guest(c.r[4],sizeof(data)+4);
            st32(p,std::size(data));
            for (unsigned i=0;i<std::size(data);++i) st16(p+4+i*2,data[i]);
            return result(c,0);
        }
        return result(c,present ? 0 : 0x80121107);
    }
    case 0x938013a0: {
        if (c.r[3]!=0x113 && c.r[3]!=0x131) stop("unknown system string");
        if (!c.r[4] || !c.r[5] || c.r[5]>0x10000) return result(c,0x8002b102);
        auto p=guest(c.r[4],c.r[5]);
        memset(p,0,c.r[5]);
        snprintf((char*)p,c.r[5],"Player");
        return result(c,0);
    }
    case 0x40e895d3: {
        // Local offline test profile, using the upstream English locale.
        u32 value=0;
        switch (u32(c.r[3])) {
        case 0x111: case 0x112: case 0x114: case 0x115: value=1; break;
        case 0x121: value=11; break;
        case 0x141: value=10; break;
        case 0x116: case 0x117: case 0x123: case 0x131: case 0x151: case 0x156:
        case 0x157: case 0x158: case 0x159: case 0x163: break;
        default: stop("unknown system parameter");
        }
        st32(guest(c.r[4],4),value);
        return result(c,0);
    }
    case 0x9d98afa0: case 0x02ff3c1b: {
        u32 slot=c.r[3];
        if (slot>3) return result(c,0x8002b102);
        callbacks[slot]=e.nid==0x9d98afa0 ? Callback{u32(c.r[4]),u32(c.r[5])} : Callback{};
        return result(c,0);
    }
    case 0x189a74da: return result(c,0); // No UI events queued during headless startup.
    case 0xf52639ea:
        if (c.r[3]) st32(guest(c.r[3],4),1);
        if (c.r[4]) st32(guest(c.r[4],4),1);
        contentSize(c.r[5]);
        if (c.r[6]) *guest(c.r[6],1)=0;
        patchRequested=false;
        return result(c,0);
    case 0xce4374f6:
        contentSize(c.r[3]);
        patchRequested=true;
        return result(c,0);
    case 0x70acec67: {
        const char* root=patchRequested ? "/dev_hdd0/game/BCES00081" : "/dev_bdvd/PS3_GAME";
        if (c.r[3]) snprintf((char*)guest(c.r[3],128),128,"%s",root);
        if (c.r[4]) snprintf((char*)guest(c.r[4],128),128,"%s/USRDIR",root);
        return result(c,0);
    }
    case 0xa9072dee: case 0x91f2b7b0: case 0xd06918c4: {
        u32 a=c.r[3];
        if (!a) return result(c,0x80410104);
        if (a&3) return result(c,0x80410110);
        auto* p=guest(a,4);
        if (e.nid==0xa9072dee) { st32(p,0); return result(c,0); }
        auto word=std::atomic_ref<u32>(*reinterpret_cast<u32*>(p));
        u32 raw=word.load();
        for (;;) {
            u32 value=bs(raw), next=value+0x10000;
            if (e.nid==0xd06918c4) {
                if ((value>>16)!=(value&0xffff)) return result(c,0x8041010a);
                next=(value&0xffff0000) | ((value+1)&0xffff);
            }
            auto& line=kz::res_word(a);
            auto version=kz::res_lock(line);
            bool updated=word.compare_exchange_strong(raw,bs(next));
            kz::res_unlock(line,version,updated);
            if (updated) return result(c,0);
        }
    }
    // Track module references. Calls into absent services still stop here.
    case 0x63ff6ff9: return result(c,0);
    case 0x96c07adf: modules.clear(); moduleContainer=0; return result(c,0);
    case 0xa193143c: moduleContainer=c.r[3]; return result(c,0);
    case 0x32267a31: ++modules[c.r[3]]; return result(c,0);
    case 0x112a5ee9: {
        auto i=modules.find(c.r[3]);
        if (i==modules.end()) return result(c,0x80012002);
        if (!--i->second) modules.erase(i);
        return result(c,0);
    }
    case 0xb257540b: return result(c,mapper.create(c.r[3],c.r[4],c.r[5]));
    case 0xdc578057: return result(c,mapper.attach(c.r[3],c.r[4],c.r[5]));
    case 0x4643ba6e: return result(c,mapper.detach(c.r[3],c.r[4]));
    case 0x409ad939: return result(c,mapper.destroy(c.r[3]));
    case 0x2f85c0ef: case 0xc3476d0c: case 0x1bc200f4:
    case 0x1573dc3f: case 0xaeb78725:
        return result(c,mutexCall(e.nid,c.r[3],c.r[4],lock));
    case 0xda0eb71a: {
        u8* cv=guest(c.r[3],8);
        guest(c.r[4],24);
        conditions.try_emplace(nextObject);
        st32(cv,c.r[4]); st32(cv+4,nextObject);
        nextObject+=0x100;
        return result(c,0);
    }
    case 0x2a6d9d51: return result(c,waitCondition(c,lock));
    case 0x1c9a942c: case 0xe9a1bd84: case 0xef87a695: {
        auto condition=conditions.find(ld32(guest(c.r[3],8)+4));
        if (condition==conditions.end()) return result(c,missing);
        if (e.nid==0x1c9a942c) {
            if (!condition->second.empty()) return result(c,busy);
            conditions.erase(condition);
        } else {
            for (auto* waiter:condition->second) {
                if (waiter->signalled) continue;
                waiter->signalled=true;
                waiter->changed.notify_one();
                if (e.nid==0xef87a695) break;
            }
        }
        return result(c,0);
    }
    case 0x4f7172c9: return result(c,u32(c.r[3])>=0xd0000000 && u32(c.r[3])<0xe0000000);
    case 0x2c847572: case 0x96328741: // Exitspawn notifications, like upstream system.cpp
        return result(c,0);
    case 0x744680a2: { // sys_initialize_tls
        if (c.r[13]) return;
        if (c.r[3] != mainID || c.r[5] > c.r[6] || c.r[6] > 65536-48) stop("unexpected TLS");
        setTLS(c);
        return;
    }
    case 0x350d454e: st64(guest(c.r[3],8), currentID()); c.r[3]=0; return;
    case 0x8461e528: c.r[3] = kz_guest_us(); return;
    default: stop(name);
    }
}
void kz_syscall(PPUContext& c, u8*) {
    trace(c,"syscall",c.r[11]);
    if (dispatchKernel(c) || spu_syscall(c,c.r[11])) return;
    if (c.r[11] == 1) return result(c,1);
    if (c.r[11] == 49) {
        u8* out = guest(c.r[3],8);
        currentStack(out);
        return result(c,0);
    }
    if (c.r[11] == 147) { c.r[3]=79800000; return; }
    if (c.r[11]==41) exitWorker(c.r[3]);
    if (c.r[11]==44) return result(c,joinWorker(c.r[3],c.r[4]));
    if (c.r[11]==45) return result(c,detachWorker(c.r[3]));
    if (c.r[11]==47) return result(c,setWorkerPriority(c.r[3],s32(c.r[4])));
    if (c.r[11]==48) return result(c,getWorkerPriority(c.r[3],u32(c.r[4])));
    std::unique_lock lock(serviceLock);
    constexpr u32 noMemory=0x80010004, badAlignment=0x80010010;
    switch (u32(c.r[11])) {
    case 169:
        if (c.r[4]) stop("raw SPUs unsupported");
        if (c.r[3]>6) return result(c,invalid);
        fprintf(stderr,"SPU requested %u managed slots, no raw SPUs\n",u32(c.r[3]));
        return result(c,0);
    case 43: std::this_thread::yield(); return result(c,0);
    case 141: lock.unlock(); std::this_thread::sleep_for(std::chrono::microseconds(c.r[3])); return result(c,0);
    case 142: lock.unlock(); std::this_thread::sleep_for(std::chrono::seconds(u32(c.r[3]))); return result(c,0);
    case 144: {
        time_t now=time(nullptr);
        tm local{};
        if (!localtime_r(&now,&local)) stop("cannot get time zone");
        auto offset=local.tm_gmtoff;
        bool dst=local.tm_isdst>0;
        local.tm_isdst=0;
        long summer=dst ? long(difftime(mktime(&local),now)) : 0;
        st32(guest(c.r[3],4),(offset-summer)/60);
        st32(guest(c.r[4],4),summer/60);
        return result(c,0);
    }
    case 145: {
        timespec now{};
        if (clock_gettime(CLOCK_REALTIME,&now)) stop("clock_gettime");
        st64(guest(c.r[3],8),now.tv_sec);
        st64(guest(c.r[4],8),now.tv_nsec);
        return result(c,0);
    }
    case 801: case 802: case 804: case 808: case 811: case 818: return result(c,fileCall(c,c.r[11]));
    case 330: return result(c,mapper.reserve(c.r[3],c.r[5],c.r[6]));
    case 331: return result(c,mapper.release(c.r[3]));
    case 332: return result(c,mapper.create(c.r[4],c.r[5],c.r[6]));
    case 329: return result(c,mapper.destroy(c.r[3]));
    case 334: return result(c,mapper.attach(c.r[3],c.r[4],c.r[5]));
    case 335: return result(c,mapper.detach(c.r[3],c.r[4]));
    case 348: {
        u32 size=c.r[3], page=c.r[4]==0x200 ? 0x10000 : 0x100000;
        if (!size || size%page) return result(c,badAlignment);
        u32 address=heap.allocate(size,page);
        if (!address) return result(c,noMemory);
        st32(guest(c.r[5],4),address);
        fprintf(stderr,"memory_allocate %u KiB at %08x\n",size/1024,address);
        return result(c,0);
    }
    case 349: return result(c,heap.release(c.r[3]) ? 0 : invalid);
    case 352: {
        auto* p=guest(c.r[3],8);
        st32(p,heap.capacity); st32(p+4,heap.available);
        return result(c,0);
    }
    case 341: {
        u32 size=u32(c.r[4])&~0xfffffu;
        if (!size || size>heap.available) return result(c,noMemory);
        heap.available-=size;
        heap.containers.emplace(nextObject,size);
        st32(guest(c.r[3],4),nextObject);
        nextObject+=0x100;
        return result(c,0);
    }
    case 342: {
        auto i=heap.containers.find(c.r[3]);
        if (i==heap.containers.end()) return result(c,missing);
        heap.available+=i->second;
        heap.containers.erase(i);
        return result(c,0);
    }
    case 351: {
        if (!mappedGuest(c.r[3],1)) return result(c,invalid);
        u8* p=guest(c.r[4],24);
        st64(p,0x40000); st64(p+8,15); st32(p+16,65536); st32(p+20,0);
        return result(c,0);
    }
    case 402: if (c.r[6]) st32(guest(c.r[6],4),0); return result(c,0);
    case 403: {
        u32 size=c.r[5];
        if (size) fwrite(guest(c.r[4],size),1,size,stderr);
        if (c.r[6]) st32(guest(c.r[6],4),size);
        return result(c,0);
    }
    }
    fprintf(stderr,"unhandled syscall %u\n",u32(c.r[11]));
    stop("syscall");
}
