#include "SpuHost.h"
#include "spurs.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <unistd.h>

namespace {
constexpr u32 memory = 0x10000000;
constexpr u32 instance = memory;
constexpr u32 attributes = memory + 0x1000;
constexpr u32 priorities = memory + 0x1200;
constexpr u32 results = memory + 0x1210;
constexpr u32 taskset = memory + 0x2000;
constexpr u32 saveArea = memory + 0x4000;
constexpr u32 elf = memory + 0x5000;
constexpr u32 pattern = memory + 0x5100;
constexpr u32 port = 17;
constexpr u32 firstMarker = 1, completeMarker = 2;

void require(bool passed, const char* message) {
    if (!passed) stop(message);
}

void import(const char* name, std::initializer_list<u64> arguments) {
    PPUContext ctx{};
    std::copy(arguments.begin(), arguments.end(), ctx.r + 3);
    if (!dispatchRegisteredImport(name,ctx,g_mem) || ctx.r[3]) {
        fprintf(stderr,"%s returned %08x\n",name,u32(ctx.r[3]));
        stop("scheduler import");
    }
}

PPUContext callKernel(u32 number,std::initializer_list<u64> arguments) {
    PPUContext ctx{};
    ctx.r[11] = number;
    std::copy(arguments.begin(), arguments.end(), ctx.r + 3);
    require(dispatchKernel(ctx) && !ctx.r[3],"scheduler kernel event queue");
    return ctx;
}

void sendEvent(kz::SpuContext& ctx,u32 marker,u32 payload) {
    kz::spu_wrch(ctx,28,payload);
    kz::spu_wrch(ctx,30,(port << 24) | marker);
    require(kz::spu_rdch(ctx,29)==0,"SPU event acknowledgement");
}

// A test-only program using the same runtime callbacks as translated SPU code.
u32 testTask(kz::SpuContext& ctx,u8* ls,u32 pc) {
    ls[LS_IMAGE+64] = 42;
    sendEvent(ctx,firstMarker,ls[LS_IMAGE+64]);
    ctx.r[0] = kz::spu_pref(pc+4);
    ctx.r[3] = kz::spu_pref(2); // wait for a task signal
    u32 next = kz::spu_extern_branch(ctx,TASK_SYSCALL);
    if (next == kz::kSpuExit) return next;
    require(next==pc+4 && !kz::spu_word0(ctx.r[3]),"SPU task resumed at its return address");
    sendEvent(ctx,completeMarker,ls[LS_IMAGE+64]);
    return TASK_RETURN;
}

constexpr u16 programIndex[] = {1};
constexpr kz::SpuFn functions[] = {testTask};
constexpr kz::SpuProgram testProgram{
    .name="scheduler check", .label="", .guest_addr=0, .link_base=LS_IMAGE,
    .image_size=16, .mem_size=128, .entry=LS_IMAGE, .pic=0,
    .guid={'K','2','X','A','p','p','l','e','T','e','s','t',1,2,3,4},
    .text_base=LS_IMAGE, .text_words=1, .index=programIndex, .fns=functions,
};

void writeElfFixture() {
    u8* file=guest(elf,128);
    st32(file,0x7f454c46);
    file[4] = 1; // ELF32
    file[5] = 2; // big endian
    st16(file+18,23); // EM_SPU
    st32(file+24,LS_IMAGE);
    st32(file+28,52); // program header offset
    st16(file+44,1);
    auto* segment=file+52;
    st32(segment,1); // PT_LOAD
    st32(segment+4,112);
    st32(segment+8,LS_IMAGE);
    st32(segment+16,sizeof testProgram.guid);
    st32(segment+20,testProgram.mem_size);
    std::memcpy(file+112,testProgram.guid,sizeof testProgram.guid);
}

bool taskHasBit(u32 field,u32 id) {
    alignas(128) std::array<u8,128> line{};
    line_read(taskset,line.data());
    return any(set_load(line.data()+field) & bit_of(id));
}

void awaitTaskBit(u32 field,u32 id,bool desired) {
    using namespace std::chrono_literals;
    const auto deadline=std::chrono::steady_clock::now()+2s;
    while (taskHasBit(field,id)!=desired) {
        if (std::chrono::steady_clock::now() >= deadline) stop("scheduler task state timeout");
        std::this_thread::sleep_for(100us);
    }
}

void receive(u32 queue,u32 marker) {
    auto event=callKernel(130,{queue,0,2000000});
    require(event.r[4]==0xffffffff53505501ull && event.r[5]>=0x04000000 &&
            event.r[5]<0x04000002 && event.r[6]==(u64(port)<<32 | marker) &&
            event.r[7]==42,"SPU completion event");
}
}

namespace kz {
const SpuProgram* const kSpuPrograms[] = {&testProgram};
const u32 kSpuProgramCount = 1;
}

// The synthetic PPU runs on the main thread.
u32 currentID() { return mainID; }

int main() {
    alarm(15);
    reserveGuest();
    mapGuest(memory,65536);

    static kz::ResWord reservationTable[1 << kz::kResBits];
    kz::res_table=reservationTable;
    kz::res_wake=[](kz::ResWord& word) { wakeReservation(&word); };
    kz::res_yield=[] { std::this_thread::yield(); };

    import("_cellSpursAttributeInitialize",{attributes,2,0x240001,2,80,600,0});
    import("cellSpursInitializeWithAttribute",{instance,attributes});
    callKernel(128,{results,0,0,8});
    const u32 queue=ld32(guest(results,4));
    *guest(results+4,1)=port;
    import("cellSpursAttachLv2EventQueue",{instance,queue,results+4,0});
    std::memset(guest(priorities,8),8,2);
    import("_cellSpursTasksetAttributeInitialize",{attributes,1,0x240001,0,priorities,2});
    import("cellSpursCreateTasksetWithAttribute",{instance,taskset,attributes});
    writeElfFixture();

    auto startTask=[] {
        import("cellSpursCreateTask",{taskset,results,elf,saveArea,0x400,pattern,0});
        const u32 id=ld32(guest(results,4));
        require(id<128,"SPU task ID");
        return id;
    };
    for (unsigned index=0; index<24; ++index) {
        const u32 id=startTask();
        receive(queue,firstMarker);
        if (index % 2 == 0) awaitTaskBit(T_WAITING,id,true);
        signal_task(taskset,id);
        receive(queue,completeMarker);
        awaitTaskBit(T_ENABLED,id,false);
    }

    const u32 waiting=startTask();
    receive(queue,firstMarker);
    awaitTaskBit(T_WAITING,waiting,true);
    import("cellSpursShutdownTaskset",{taskset});
    import("cellSpursJoinTaskset",{taskset});
    import("cellSpursDetachLv2EventQueue",{instance,port});
    import("cellSpursFinalize",{instance});
    callKernel(129,{queue,0});
    releaseGuest(memory,65536);
    fprintf(stderr,"PASS 24 scheduled SPU tasks resumed and sent completion events\n");
    fprintf(stderr,"PASS shutdown with a suspended task and joined workers\n");
}
