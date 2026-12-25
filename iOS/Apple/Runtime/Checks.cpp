#include "Mapper.h"
#include "SpuHost.h"
#include "spu.h"
#include "TaskExecution.h"
#include <chrono>
#include <cstring>
#include <thread>

void checkServices(bool hasUpdate) {
    constexpr u32 unit=65536, out=0x10000000;
    auto require=[](bool pass,const char* msg){ if (!pass) stop(msg); };
    mapGuest(out,unit);
    auto* p=guest(out,unit);
    GuestHeap heap;
    u32 a=heap.allocate(unit,unit);
    require(a==GuestHeap::start,"heap allocation");
    st32(guest(a,4),42);
    require(heap.release(a) && !mappedGuest(a,4) && !heap.release(a),"heap release");
    require(heap.allocate(unit,unit)==a && !ld32(guest(a,4)) && heap.release(a),"zero fill");
    u32 next=1;
    Mapper m(heap,next);
    require(!m.reserve(0x10000000,0x10000000,out) && !m.create(unit,0x200,out+4),"reserve");
    u32 view=ld32(p), id=ld32(p+4);
    require(!m.attach(view,id,0) && !m.attach(view+unit,id,0),"alias");
    st32(guest(view,4),42);
    st32(guest(view+unit-4,4),17);
    auto* spanning=guest(view+unit-4,8);
    require(ld32(spanning)==17 && ld32(spanning+4)==42 &&
            !mappedGuest(view+2*unit-4,8),"contiguous alias range");
    require(ld32(guest(view+unit,4))==42 && m.destroy(id)==Mapper::busy &&
            m.release(view)==Mapper::busy,"shared lifetime");
    require(!m.detach(view,out) && ld32(p)==id && !m.detach(view+unit,0) &&
            !m.destroy(id) && !m.release(view) && heap.available==heap.capacity,"cleanup");
    fprintf(stderr,"PASS heap and shared mappings\n");

    PPUContext priority{};
    auto priorityCall=[&](u32 number,u64 id,u32 arg) {
        priority.r[11]=number;
        priority.r[3]=id;
        priority.r[4]=arg;
        kz_syscall(priority,g_mem);
        return u32(priority.r[3]);
    };
    require(!priorityCall(48,mainID,out) && ld32(p)==1001,"main thread priority");
    require(!priorityCall(47,mainID,200) && !priorityCall(48,mainID,out) && ld32(p)==200,
            "guest thread priority update");
    require(priorityCall(47,mainID,3072)==0x80010002 &&
            priorityCall(48,0,out)==0x80010005 && !priorityCall(47,mainID,1001),
            "guest thread priority validation and restore");
    fprintf(stderr,"PASS PPU thread priority syscalls\n");

    PPUContext tls{};
    tls.r[4]=out+0x200;
    tls.r[5]=8;
    setTLS(tls);
    const u32 workerEntry=installNativeCallback(out+16,[](PPUContext& ctx,u8*) {
        const u32 result=ctx.r[3];
        currentStack(guest(result,8));
        st32(guest(result+8,4),ctx.r[13]-0x7030);
        exitWorker(42);
    });
    u32 stackAddress=0, previousID=0;
    auto spawn=[&] {
        PPUContext worker{};
        worker.r[3]=out;
        worker.r[4]=workerEntry;
        worker.r[5]=out+0x220;
        worker.r[7]=unit;
        worker.r[8]=1;
        require(!createWorker(worker,g_mem),"worker create");
        const u32 workerID=ld64(p);
        require(workerID>previousID,"worker ids are distinct");
        previousID=workerID;
        return workerID;
    };
    for (unsigned n=0;n<80;++n) {
        const u32 workerID=spawn();
        require(!joinWorker(workerID,out+8) && ld64(p+8)==42,"worker join status");
        if (!stackAddress) stackAddress=ld32(p+0x220);
        require(ld32(p+0x220)==stackAddress && !mappedGuest(stackAddress,4) &&
                !mappedGuest(ld32(p+0x228),4),"worker stack and TLS reclaimed");
        require(joinWorker(workerID,0)==0x80010005,"joined worker is removed");
    }
    const u32 detached=spawn();
    require(!detachWorker(detached),"worker detach");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while (joinWorker(detached,0)!=0x80010005 && std::chrono::steady_clock::now()<deadline)
        std::this_thread::yield();
    require(!mappedGuest(stackAddress,4) && !mappedGuest(ld32(p+0x228),4) &&
            joinWorker(detached,0)==0x80010005,"detached worker reclaimed");
    fprintf(stderr,"PASS PPU worker join, detach and guest stack reuse\n");

    PPUContext c{};
    auto openPath=[&](const char* path,u32 flags) {
        strcpy((char*)p+64,path);
        c.r[3]=out+64; c.r[4]=flags; c.r[5]=out;
        return fileCall(c,801);
    };
    auto checkArchive = [&](const char* path) {
        require(openPath(path,1)==0x80010026 && !openPath(path,0),"read-only open");
        u32 fd=ld32(p);
        c.r[3]=fd; c.r[4]=out+4; c.r[5]=4; c.r[6]=out+8;
        require(!fileCall(c,802) && ld64(p+8)==4 && !memcmp(p+4,"PSAR",4),"archive read");
        require(!fileCall(c,804) && fileCall(c,804)==0x8001002a,"close");
    };
    checkArchive("/dev_bdvd/PS3_GAME/USRDIR/data_ps3.psarc");
    constexpr const char* updateArchive = "/dev_hdd0/game/BCES00081/USRDIR/added_data_ps3.psarc";
    if (hasUpdate) checkArchive(updateArchive);
    else require(openPath(updateArchive,0)==0x80010006,"disc mount excludes update content");
    require(openPath("/app_home/../PARAM.SFO",0)==0x80010006,"parent traversal");
    c.r[3]=106; c.r[4]=out; c.r[5]=16;
    require(!gameParam(c,false) && !strcmp((char*)p,hasUpdate ? "01.29" : "01.01"),"title metadata");
    memset(p,0,1087);
    strcpy(reinterpret_cast<char*>(p),"../escape");
    c.r[3]=out;
    require(mountCache(c)==0x8002bc01,"cache id validation");
    strcpy(reinterpret_cast<char*>(p),"checks");
    require(mountCache(c)==0 && !strcmp(reinterpret_cast<char*>(p+32),"/dev_hdd1/checks") &&
            mountCache(c)==1,"cache mount and remount");
    strcpy(reinterpret_cast<char*>(p),"/dev_hdd1/checks/subdir");
    require(fileCall(c,811)==0 && fileCall(c,811)==0x80010014,"cache directory creation");
    strcpy(reinterpret_cast<char*>(p),"/dev_bdvd/PS3_GAME/USRDIR/runtime-check");
    require(fileCall(c,811)==0x80010026,"cache cannot write to disc");
    fprintf(stderr,"PASS private cache mount and directory permissions\n");

    // Exercise the runtime channels used by translated SPU code.
    auto* spu=spu_new("checks");
    constexpr u32 ea=out+256;
    st32(guest(ea,4),42);
    spu->c.mfc={0,0,ea,128,0};
    kz::spu_mfc_command(spu->c,0x40); // GET
    require(ld32(spu->ls)==42,"SPU DMA fetch");
    st32(spu->ls,43);
    kz::spu_mfc_command(spu->c,0x20); // PUT
    require(ld32(guest(ea,4))==43,"SPU DMA write");

    kz::spu_mfc_command(spu->c,0xd0); // GETLLAR
    require(kz::spu_rdch(spu->c,27)==4,"SPU reserve");
    st32(spu->ls,44);
    st32(spu->ls+12,45);
    kz::spu_mfc_command(spu->c,0xb4); // PUTLLC
    require(kz::spu_rdch(spu->c,27)==0 && ld32(guest(ea,4))==44 &&
            ld32(guest(ea+12,4))==45,"SPU conditional quadword store");

    kz::spu_mfc_command(spu->c,0xd0);
    require(kz::spu_rdch(spu->c,27)==4,"SPU reserve again");
    line_update(ea,[](u8* address) { st32(address,46); return true; });
    st32(spu->ls,47);
    kz::spu_mfc_command(spu->c,0xb4);
    require(kz::spu_rdch(spu->c,27)==1 && ld32(guest(ea,4))==46,
            "SPU and PPU share reservation invalidation");
    spu_delete(spu);
    fprintf(stderr,"PASS SPU DMA, conditional quadword store and shared reservation invalidation\n");
    struct TaskProbe { TaskExecution* task=nullptr; int value=0; };
    TaskProbe probe;
    auto taskEntry=[](void* data) {
        auto& current=*static_cast<TaskProbe*>(data);
        int stackValue=42;
        current.value=1;
        if (!current.task->suspend()) { current.value=-1; return; }
        current.value=stackValue;
    };
    {
        TaskExecution task(taskEntry,&probe);
        probe.task=&task;
        task.resume();
        require(!task.finished() && probe.value==1,"SPU task suspension");
        task.resume();
        require(task.finished() && probe.value==42,"SPU task resumed with its stack");
    }
    {
        TaskExecution task(taskEntry,&probe);
        probe.task=&task;
        task.resume();
    }
    require(probe.value==-1,"SPU task shutdown while suspended");
    fprintf(stderr,"PASS SPU task suspension, resumption and shutdown\n");
    releaseGuest(out,unit);
    fprintf(stderr,"PASS archive reads, write and traversal rejection, title metadata\n");
}
