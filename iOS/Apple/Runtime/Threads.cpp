#include "Host.h"
#include <pthread.h>
#include <cstring>
#include <memory>
#include <map>
#include <mutex>

namespace {
enum class WorkerState { joinable, joining, detached };

struct Thread {
    u32 id=mainID, stack=stackBase, size=stackSize, tls=0;
    s32 priority=1001;
    u8* base=nullptr;
    PPUFunc* fn=nullptr;
    PPUContext ctx{};
    pthread_t handle{};
    WorkerState state=WorkerState::detached;
    bool finished=false;
    u64 status=0;
};
Thread mainThread;
thread_local Thread* current=&mainThread;
std::mutex registry;
std::map<u32,std::unique_ptr<Thread>> workers;
Thread* findThread(u64 id) {
    if (id==mainID) return &mainThread;
    if (id>UINT32_MAX) return nullptr;
    auto it=workers.find(u32(id));
    return it==workers.end() ? nullptr : it->second.get();
}
std::map<u32,u32> stackAreas;
u32 nextWorkerID=mainID+1;
u32 tlsSource=0,tlsSize=0;
constexpr u32 stackPage=65536;
u32 allocateStack(u32 bytes) {
    if (!bytes || bytes>0x1000000) stop("invalid guest stack size");
    const u32 size=(bytes+stackPage-1)&~(stackPage-1);
    u32 addr=stackBase+stackSize+stackPage;
    for (auto [used,length]:stackAreas) {
        if (addr+size+stackPage<=used) break;
        addr=used+length+stackPage;
    }
    if (addr+size>0xe0000000) stop("out of guest stack space");
    mapGuest(addr,size);
    stackAreas.emplace(addr,size);
    return addr;
}
void releaseStack(u32 addr) {
    releaseGuest(addr,stackAreas.at(addr));
    stackAreas.erase(addr);
}
void setup(Thread& t,PPUContext& ctx) {
    ctx.thread=&t;
    t.tls=allocateStack(stackPage);
    const u32 tls=t.tls+48;
    memcpy(guest(tls,tlsSize),guest(tlsSource,tlsSize),tlsSize);
    ctx.r[13]=tls+0x7000;
}
void finishWorker(void* arg) {
    auto& t=*static_cast<Thread*>(arg);
    std::lock_guard lock(registry);
    releaseStack(t.stack);
    releaseStack(t.tls);
    t.finished=true;
    if (t.state==WorkerState::detached) workers.erase(t.id);
}
void* run(void* arg) {
    current=static_cast<Thread*>(arg);
    fprintf(stderr,"WORKER %08x entered\n",current->id);
    pthread_cleanup_push(finishWorker,arg);
    current->fn(current->ctx,current->base);
    current->status=current->ctx.r[3];
    pthread_cleanup_pop(1);
    return nullptr;
}
}
u32 currentID() { return current->id; }
void currentStack(u8* p) { st32(p,current->stack); st32(p+4,current->size); }
u32 getWorkerPriority(u64 id,u32 out) {
    std::lock_guard lock(registry);
    const Thread* thread=findThread(id);
    if (!thread) return 0x80010005;
    if (!mappedGuest(out,4)) return 0x8001000d;
    st32(guest(out,4),u32(thread->priority));
    return 0;
}
u32 setWorkerPriority(u64 id,s32 priority) {
    if (priority<0 || priority>3071) return 0x80010002;
    std::lock_guard lock(registry);
    Thread* thread=findThread(id);
    if (!thread) return 0x80010005;
    // The guest priority is observable through LV2. Host pthread scheduling
    // continues to use the platform's scheduling policy.
    thread->priority=priority;
    return 0;
}
void setTLS(PPUContext& ctx) {
    std::lock_guard lock(registry);
    tlsSource=ctx.r[4]; tlsSize=ctx.r[5];
    setup(mainThread,ctx);
}
u32 createWorker(PPUContext& c,u8* base) {
    std::lock_guard lock(registry);
    u32 opd=c.r[4], code=ld32(guest(opd,8));
    if (code<kz_text_begin || code>=kz_text_end || code%4 ||
        !kz_func_table[(code-kz_text_begin)/4]) stop("bad worker entry");
    if (workers.size()>=64 || !tlsSource) stop("worker limit or missing TLS");
    const u32 id=nextWorkerID++;
    auto& t=*(workers[id]=std::make_unique<Thread>());
    t.id=id;
    t.priority=s32(c.r[6]);
    t.base=base;
    t.fn=kz_func_table[(code-kz_text_begin)/4];
    t.size=std::max(0x4000u,u32(c.r[7]));
    t.stack=allocateStack(t.size);
    t.ctx.r[1]=t.stack+((t.size+65535)&~65535u)-512;
    t.ctx.r[2]=ld32(guest(opd+4,4));
    t.ctx.r[3]=c.r[5];
    setup(t,t.ctx);
    if (c.r[8]&1) t.state=WorkerState::joinable;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) || pthread_attr_setstacksize(&attr,64ull<<20))
        stop("worker host stack");
    if (t.state==WorkerState::detached && pthread_attr_setdetachstate(&attr,PTHREAD_CREATE_DETACHED))
        stop("worker detach attribute");
    st64(guest(c.r[3],8),id);
    fprintf(stderr,"WORKER %08x code=%08x stack=%08x tls=%08x\n",id,code,t.stack,u32(t.ctx.r[13]));
    int error=pthread_create(&t.handle,&attr,run,&t);
    pthread_attr_destroy(&attr);
    if (error) stop("pthread_create");
    return 0;
}
[[noreturn]] void exitWorker(u64 code) {
    if (current==&mainThread) stop("main thread exit");
    current->status=code;
    pthread_exit(nullptr);
}
u32 joinWorker(u32 id,u32 out) {
    std::unique_lock lock(registry);
    if (id==currentID()) return 0x80010008;
    if (!workers.count(id)) return 0x80010005;
    auto& t=*workers.at(id);
    if (t.state!=WorkerState::joinable) return 0x80010002;
    t.state=WorkerState::joining;
    lock.unlock();
    if (pthread_join(t.handle,nullptr)) stop("pthread_join");
    if (out) st64(guest(out,8),t.status);
    lock.lock();
    workers.erase(id);
    return 0;
}
u32 detachWorker(u32 id) {
    std::lock_guard lock(registry);
    auto it=workers.find(id);
    if (it==workers.end()) return 0x80010005;
    auto& t=*it->second;
    if (t.state!=WorkerState::joinable) return 0x80010002;
    if (pthread_detach(t.handle)) stop("pthread_detach");
    t.state=WorkerState::detached;
    if (t.finished) workers.erase(it);
    return 0;
}
