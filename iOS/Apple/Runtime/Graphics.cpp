#include "Graphics.h"
#include "SpuHost.h"
#include "spu.h"
#include "Fifo.h"
#include "MacWindow.h"
#include "gcm.h"
#include "gpu/state.h"
#include "gpu/vk.h"
#include "gpu/watch.h"
#include "gpu/counter.h"
#include "port_settings.h"
#include "rsx_backend.h"
#include <algorithm>
#include <array>
#include <initializer_list>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <numeric>
#include <thread>
#include <string_view>
#include <utility>

namespace {
constexpr u32 local = 0xc0000000, localSize = 0x0f900000;
constexpr u32 driver = 0xe0000000, driverSize = 0x40000;
constexpr u32 control = driver+0x40, context = driver+0x100;
constexpr u32 labels = driver+0x10000, reports = labels+0x1400;
constexpr u32 ioTable = driver+0x20000, eaTable = driver+0x24000;
constexpr u32 segmentCallback = driver+0x28000, interruptEntry = segmentCallback+8;
constexpr u32 interruptID = interruptEntry+8;
constexpr u32 flipMethod = 0xe944, invalid = 0x802100ff, noIoSpace = 0x802100fb;
constexpr u32 megabyte = 1u << 20;
constexpr unsigned ioPages = 512;

struct DisplayBuffer { u32 offset, pitch, width, height; };
std::array<DisplayBuffer,8> buffers{};
// Vulkan images hold the decoded surfaces. Track console bindings for GCM.
struct Tile { u32 location, offset, size, pitch, compression, base, bank; bool bound; };
struct Zcull { u32 offset, width, height, start; bool bound; };
std::array<Tile,15> tiles{};
std::array<Zcull,8> zculls{};
std::array<u16,ioPages> mappingLengths{};
std::mutex ioMutex;
u32 semaphoreDma=0x66616661, semaphoreOffset, renderSemaphoreOffset;
std::mutex graphicsMutex;
bool initialized, graphicsWindow;
u32 commandStart, commandSize, ioSize;
std::atomic<u64> flips;
std::jthread reader, blankThread;
struct DmaRequest {
    u32 address;
    u32 size;
    bool write;
    bool started=false;
    bool completed=false;
    std::condition_variable done;
};
std::mutex dmaMutex;
std::deque<DmaRequest*> dmaRequests;
std::atomic<bool> dmaPending;
std::atomic<u64> blankCount;
std::atomic<u32> flipMode{2}, immediateFlip;
std::atomic<u32> flipHandler, blankHandler, userHandler;
struct GraphicsInterrupt { u32 descriptor, argument; };
std::mutex interruptMutex;
std::condition_variable interruptReady;
std::deque<GraphicsInterrupt> interrupts;
bool stopInterrupts;

RsxFifo fifo;

std::atomic_ref<u32> word(u32 addr) {
    if (addr%4) stop("GCM unaligned word");
    return std::atomic_ref<u32>(*reinterpret_cast<u32*>(guest(addr,4)));
}

u32 ioAddress(u32 offset) {
    const auto page=offset/megabyte;
    if (page>=ioPages) return 0;
    const auto address=ld16(guest(eaTable+page*2,2));
    return address==0xffff ? 0 : address*megabyte+(offset & (megabyte-1));
}

void releaseWord(u32 address,u32 value) {
    if (!mappedGuest(address,4) || address%4) stop("GCM invalid release address");
    if (!rsx_vulkan.release(address,value)) word(address).store(bs(value));
}

u32 labelAddress(u32 dma,u32 offset) {
    if (dma==0xfeed0001) {
        const u32 address=gcm_io_to_ea(offset);
        if (!address) stop("GCM unmapped main memory semaphore");
        return address;
    }
    if (dma==0xfeed0000 && offset<localSize) return local+offset;
    if (dma==0x66616661 && offset<0x1000) return labels+offset;
    stop("GCM invalid semaphore");
}

void queueInterrupt(u32 descriptor,u32 argument) {
    if (!descriptor) return;
    {
        std::lock_guard lock(interruptMutex);
        if (interrupts.size()>=1024) stop("GCM interrupt queue overflow");
        interrupts.push_back({descriptor,argument});
    }
    interruptReady.notify_one();
}

PPU_FUNC(handleGraphicsInterrupts) {
    for (;;) {
        GraphicsInterrupt event;
        {
            std::unique_lock lock(interruptMutex);
            interruptReady.wait(lock,[] { return stopInterrupts || !interrupts.empty(); });
            if (interrupts.empty()) return;
            event=interrupts.front();
            interrupts.pop_front();
        }
        ctx.r[3]=event.argument;
        guest_call(ctx,event.descriptor);
    }
}

void sendVBlanks(std::stop_token cancel) {
    using namespace std::chrono;
    constexpr auto interval=nanoseconds(1001000000000ull/60000);
    auto next=steady_clock::now()+interval;
    while (!cancel.stop_requested()) {
        std::this_thread::sleep_until(next);
        if (cancel.stop_requested()) break;
        ++blankCount;
        blankCount.notify_all();
        queueInterrupt(blankHandler.load(),1);
        next=std::max(next+interval,steady_clock::now());
    }
}

void reportFlipCadence(u64 completed) {
    using Clock = std::chrono::steady_clock;
    constexpr size_t window = 300;
    static std::array<double, window> intervals;
    static Clock::time_point previous;
    static size_t count = 0;
    const auto now = Clock::now();
    const auto before = std::exchange(previous, now);
    if (before == Clock::time_point{}) return;
    intervals[count++] = std::chrono::duration<double, std::milli>(now - before).count();
    if (count < window) return;

    const auto total = std::accumulate(intervals.begin(), intervals.end(), 0.0);
    std::sort(intervals.begin(), intervals.end());
    const auto gaps = intervals.end() - std::upper_bound(intervals.begin(), intervals.end(), 50.0);
    fprintf(stderr, "GCM cadence at flip %llu: %.1f flips/s, p95 %.1f ms, max %.1f ms, %td gaps above 50 ms over %zu flips\n",
            static_cast<unsigned long long>(completed), 1000.0 * window / total,
            intervals[window * 95 / 100 - 1], intervals.back(), gaps, window);
    count = 0;
}

void displayFlip(u32 id) {
    DisplayBuffer buffer;
    {
        std::lock_guard lock(graphicsMutex);
        if (id>=buffers.size() || !buffers[id].width) stop("GCM invalid flip buffer");
        buffer=buffers[id];
    }
    if (flipMode.load()==1) blankCount.wait(blankCount.load());
    rsx::backend_flip(buffer.offset,buffer.pitch,buffer.width,buffer.height);
    releaseWord(labels+0x10,0);
    const u64 completed=++flips;
    reportFlipCadence(completed);
    if (completed<=3) fprintf(stderr,"GCM flip %llu buffer %u %ux%u\n",
                             static_cast<unsigned long long>(completed),id,buffer.width,buffer.height);
    queueInterrupt(flipHandler.load(),1);
}

void synchronizeGpuDma(u32 address,u32 size,bool write) {
    using namespace std::chrono_literals;
    if (!rsx::watch_is_gpu_owned(address,size)) return;
    DmaRequest request{address,size,write};
    std::unique_lock lock(dmaMutex);
    dmaRequests.push_back(&request);
    dmaPending.store(true,std::memory_order_release);
    // Servicing a readback may flush a batch and wait for Vulkan's 10-second
    // fence deadline. Give the graphics thread time to finish that work.
    if (!request.done.wait_for(lock,15s,[&] { return request.completed; })) {
        fprintf(stderr,"GCM DMA %s %08x bytes=%u timed out while %s\n",
                write ? "write" : "read",address,size,
                request.started ? "servicing readback" : "waiting for the FIFO reader");
        stop("GCM DMA readback timeout");
    }
}

void serviceGpuDma() {
    if (!dmaPending.load(std::memory_order_acquire)) return;
    std::deque<DmaRequest*> pending;
    {
        std::lock_guard lock(dmaMutex);
        pending.swap(dmaRequests);
        dmaPending.store(false,std::memory_order_relaxed);
        for (auto* request:pending) request->started=true;
    }
    for (auto* request:pending) {
        if (request->write) rsx::guest_write(request->address,request->size);
        else rsx::guest_read(request->address,request->size);
        std::lock_guard lock(dmaMutex);
        request->completed=true;
        request->done.notify_one();
    }
}

void submitMethod(u32 method,u32 value,std::stop_token cancel) {
    switch (method) {
    case 0x50: return releaseWord(control+8,value);
    case 0x60: semaphoreDma=value; return;
    case 0x64: semaphoreOffset=value; return;
    case 0x68: {
        auto label=word(labelAddress(semaphoreDma,semaphoreOffset));
        while (label.load(std::memory_order_acquire)!=bs(value) && !cancel.stop_requested()) {
            serviceGpuDma();
            rsx::backend_tick(RSX_IDLE);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        rsx::backend_tick(RSX_ACQUIRED);
        return;
    }
    case 0x6c: return releaseWord(labelAddress(semaphoreDma,semaphoreOffset),value);
    case 0x1d6c: renderSemaphoreOffset=value; return;
    case 0x1d70:
        return releaseWord(labelAddress(0x66616661,renderSemaphoreOffset),
                           (value & 0xff00ff00) | ((value>>16)&255) | ((value&255)<<16));
    case 0x1d74: return releaseWord(labelAddress(0x66616661,renderSemaphoreOffset),value);
    }
    if (method==flipMethod) return displayFlip(value);
    if (method==0xeb00 || method==0xe948) {
        if (!rsx_vulkan.release(RSX_USER_SIGNAL,value)) rsx_user_signal(value);
        return;
    }
    rsx::backend_method(method,value);
}

void readQueue(std::stop_token cancel) {
    using namespace std::chrono_literals;
    // The initial command ring and GCM control block stay mapped for the lifetime
    // of the queue. Calls into other IO mappings still go through their checks.
    auto* ring=reinterpret_cast<u32*>(guest(commandStart,commandSize));
    const auto putWord=word(control), getWord=word(control+4);
    u32 lastPut=~0u;
    while (!cancel.stop_requested()) {
        serviceGpuDma();
        if (const u32 immediate=immediateFlip.exchange(0)) displayFlip(immediate-1);
        const u32 put=bs(putWord.load(std::memory_order_acquire));
        if (put!=lastPut) {
            lastPut=put;
            rsx::backend_tick(RSX_NEW_COMMANDS);
        }
        auto result=fifo.step(put,[ring](u32 offset) -> std::optional<u32> {
            if (offset<commandSize) return bs(std::atomic_ref<u32>(ring[offset/4]).load());
            auto address=gcm_io_to_ea(offset);
            if (!address || !mappedGuest(address,4)) return std::nullopt;
            return bs(word(address).load(std::memory_order_acquire));
        },[&](u32 method,u32 value) { submitMethod(method,value,cancel); });
        switch (result) {
        case RsxFifo::Result::invalid:
            kz_fatal(nullptr,"GCM invalid FIFO packet at %08X, put %08X",fifo.get,put);
        case RsxFifo::Result::progress:
            getWord.store(bs(fifo.get),std::memory_order_release);
            break;
        case RsxFifo::Result::idle:
        case RsxFifo::Result::waitingForProducer:
            rsx::backend_tick(RSX_IDLE);
            std::this_thread::sleep_for(100us);
            break;
        }
    }
}

void writeMapping(u32 address,u32 first,u32 pages) {
    mappingLengths[first]=pages;
    for (u32 i=0;i<pages;++i) {
        st16(guest(ioTable+(address/megabyte+i)*2,2),first+i);
        st16(guest(eaTable+(first+i)*2,2),address/megabyte+i);
    }
}

u32 mapMain(u32 address,u32 size,u32 output) {
    if (!size || (size | address) & (megabyte-1) ||
        u64(address)+size>0x100000000ull || !mappedGuest(address,size)) return invalid;
    std::lock_guard lock(ioMutex);
    const u32 pages=size/megabyte;
    for (u32 page=0;page<pages;++page)
        if (ld16(guest(ioTable+(address/megabyte+page)*2,2))!=0xffff) return invalid;
    u32 available=0;
    for (u32 page=0;page<256;++page) {
        available=ld16(guest(eaTable+page*2,2))==0xffff ? available+1 : 0;
        if (available==pages) {
            const u32 first=page+1-pages;
            writeMapping(address,first,pages);
            st32(guest(output,4),first*megabyte);
            return 0;
        }
    }
    return noIoSpace;
}

u32 unmapIo(u32 offset,bool byAddress) {
    if (offset & (megabyte-1)) return invalid;
    std::lock_guard lock(ioMutex);
    const u32 first=byAddress ? ld16(guest(ioTable+(offset/megabyte)*2,2)) : offset/megabyte;
    // The initial mapping stays attached to the active FIFO.
    if (!first || first>=ioPages || !mappingLengths[first]) return invalid;
    const u32 pages=mappingLengths[first];
    for (u32 page=first;page<first+pages;++page) {
        auto* entry=guest(eaTable+page*2,2);
        st16(guest(ioTable+ld16(entry)*2,2),0xffff);
        st16(entry,0xffff);
    }
    mappingLengths[first]=0;
    return 0;
}

// The guest owns the current half. Publishing its final jump transfers the
// old half to the reader. Wait for GET to reach the new half before reusing it.
PPU_FUNC(rollCommandSegment) {
    using namespace std::chrono_literals;
    const u32 descriptor=ctx.r[3], needed=ctx.r[4];
    const u32 half=commandSize/2;
    ctx.r[3]=s64(s32(invalid));
    if (!mappedGuest(descriptor,16) || (descriptor&3) || !needed || u64(needed)*4>half-4) return;

    const u32 cursor=ld32(guest(descriptor+8,4));
    const u32 begin=ld32(guest(descriptor,4));
    const u32 end=ld32(guest(descriptor+4,4));
    if (cursor<begin || cursor>end || cursor%4) return;
    if (begin!=commandStart && begin!=commandStart+0x1000 && begin!=commandStart+half)
        return;
    const u32 expectedEnd=commandStart+(begin==commandStart+half ? commandSize : half)-4;
    if (end!=expectedEnd) return;

    const u32 nextOffset=begin==commandStart+half ? 0 : half;
    const u32 next=commandStart+nextOffset;
    st32(guest(cursor,4),0x20000000 | nextOffset);
    word(control).store(bs(nextOffset),std::memory_order_release);
    const auto deadline=std::chrono::steady_clock::now()+2s;
    while (bs(word(control+4).load(std::memory_order_acquire))!=nextOffset) {
        if (std::chrono::steady_clock::now()>=deadline) stop("GCM segment rollover timeout");
        std::this_thread::sleep_for(100us);
    }
    st32(guest(descriptor,4),next);
    st32(guest(descriptor+4,4),next+half-4);
    st32(guest(descriptor+8,4),next);
    ctx.r[3]=0;
}
u32 initialize(u32 output,u32 commands,u32 size,u32 address,bool window,bool loadPrograms) {
    if (initialized || commands%8 || size<megabyte || ((size | address) & (megabyte-1)) ||
        size>ioPages*megabyte || commands<0x4000 || commands>size ||
        !mappedGuest(address,size)) return invalid;
    mapGuest(local,localSize);
    mapGuest(driver,driverSize);
    std::memset(guest(ioTable,0x4000+ioPages*2),0xff,0x4000+ioPages*2);
    writeMapping(address,0,size/megabyte);
    commandStart=address;
    commandSize=commands;
    ioSize=size;
    for (u32 i=0;i<256;++i) {
        for (u32 j=0;j<4;++j)
            st32(guest(labels+i*16+j*4,4),j&1 ? 0x1337babe : j ? 0x1337f001 : 0x1337c0d3);
    }
    st32(guest(context,16),address+0x1000);
    st32(guest(context+4,4),address+commands/2-4);
    st32(guest(context+8,4),address+0x1000);
    st32(guest(context+12,4),installNativeCallback(segmentCallback,rollCommandSegment));
    word(control+8).store(~0u);
    st32(guest(address,4),0x20001000);
    word(control).store(bs(0x1000u));
    st32(guest(output,4),context);

    const char* height=std::getenv("K2X_RENDER_HEIGHT");
    const bool reducedResolution=window && height && std::string_view(height)=="540";
    rsx::backend_start({.window=window, .load_programs=loadPrograms, .height=reducedResolution ? 540u : 720u});
    fprintf(stderr,"GCM internal resolution %s\n",reducedResolution ? "960x540" : "1280x720");
    rsx_user_signal=[](u32 value) { queueInterrupt(userHandler.load(),value); };
    PPUContext worker{};
    worker.r[3]=interruptID;
    worker.r[4]=installNativeCallback(interruptEntry,handleGraphicsInterrupts);
    worker.r[7]=0x10000;
    worker.r[8]=1;
    if (createWorker(worker,g_mem)) stop("GCM interrupt worker");
    blankThread=std::jthread(sendVBlanks);
    initialized=true;
    reader=std::jthread(readQueue);
    spuMemorySync.store(synchronizeGpuDma,std::memory_order_release);
    fprintf(stderr,"GCM initialized, IO %08x size %08x\n",address,size);
    return 0;
}

u32 registerBuffer(u32 id,u32 offset,u32 pitch,u32 width,u32 height) {
    if (id>=buffers.size() || !width || !height || width>8192 || height>8192 ||
        pitch<u64(width)*4 || u64(offset)+u64(pitch)*(height-1)+u64(width)*4>localSize)
        return invalid;
    buffers[id]={offset,pitch,width,height};
    return 0;
}

u32 emitFlip(PPUContext& ctx) {
    const u32 descriptor=ctx.r[3], id=ctx.r[4];
    {
        std::lock_guard lock(graphicsMutex);
        if (!initialized || id>=buffers.size() || !buffers[id].width) return invalid;
    }
    if (!mappedGuest(descriptor,16) || (descriptor&3)) return invalid;
    auto* commandContext=guest(descriptor,16);
    auto cursor=ld32(commandContext+8);
    if (u64(cursor)+8>ld32(commandContext+4)) {
        ctx.r[3]=descriptor;
        ctx.r[4]=2;
        guest_call(ctx,ld32(commandContext+12));
        if (ctx.r[3]) return u32(ctx.r[3]);
        cursor=ld32(commandContext+8);
    }
    if (cursor<ld32(commandContext) || u64(cursor)+8>ld32(commandContext+4) ||
        (cursor&3) || !mappedGuest(cursor,8)) return invalid;
    auto* packet=guest(cursor,8);
    st32(packet,1u<<18 | flipMethod);
    st32(packet+4,id);
    st32(guest(descriptor+8,4),cursor+8);
    return 0;
}

u32 addressToOffset(u32 addr,u32 output) {
    u32 result;
    if (addr>=local && addr-local<localSize) result=addr-local;
    else {
        std::lock_guard lock(ioMutex);
        const u16 page=ld16(guest(ioTable+(addr>>20)*2,2));
        if (page==0xffff) return invalid;
        result=u32(page)*megabyte+(addr & (megabyte-1));
    }
    st32(guest(output,4),result);
    return 0;
}
}

u32 gcm_io_to_ea(u32 offset) {
    std::lock_guard lock(ioMutex);
    return ioAddress(offset);
}
u32 gcm_local(u32 offset) { return local+offset; }
u32 gcm_report_ea(u32 dma,u32 offset) {
    if (dma==0x66626660 && offset<32768) return reports+offset;
    if (dma==0xbad68000 || dma==0xfeed0001)
        if (u32 address=gcm_io_to_ea(offset)) return address;
    kz_fatal(nullptr,"GCM invalid report DMA %08x offset %08x",dma,offset);
}
u64 gcm_flips() { return flips.load(); }
u64 gcm_time_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
unsigned cpu_count() { return std::thread::hardware_concurrency(); }
PortSettings port_settings() { return {}; }
float picture_shape() { return 16/9.f; }
void timeline(const char*,u32,u32) {}
void thread_critical() {}
bool rsx_capturing() { return false; }
void rsx_capture_memory(u32,u32) {}

namespace rsx {
Image* shown_image = nullptr;
VkRect2D shown_rect{};
void pause_tick() {}
void flip_hidden() {}
void counter_present(Present&) {}
Image* icon_sheet_image(const TexDesc&) { return nullptr; }
bool icon_sheet_changed() { return false; }
u32 macFramesPresented();
}

namespace {
bool dispatchVideo(std::string_view call, PPUContext& ctx) {
    constexpr u32 invalidOutput=0x8002b222, invalidResolution=0x8002b224;
    const u32 first=ctx.r[3], second=ctx.r[4];
    auto ret=[&](u32 value) { ctx.r[3]=s64(s32(value)); return true; };
    if (call=="cellVideoOutGetState") {
        if (first || second) return ret(invalidOutput);
        auto* output=guest(ctx.r[5],16);
        std::memset(output,0,16);
        output[1]=1; // RGB
        output[8]=2; output[9]=1; output[11]=2; // 720p, progressive, 16:9
        st16(output+14,2); // 59.94 Hz
        return ret(0);
    }
    if (call=="cellVideoOutGetResolution") {
        constexpr u16 modes[][3]={{1,1920,1080},{2,1280,720},{4,720,480},{5,720,576},
                                    {10,1600,1080},{11,1440,1080},{12,1280,1080},{13,960,1080}};
        for (const auto& mode:modes) {
            if (mode[0]!=first) continue;
            auto* output=guest(second,4);
            st16(output,mode[1]);
            st16(output+2,mode[2]);
            return ret(0);
        }
        return ret(invalidResolution);
    }
    if (call=="cellVideoOutGetResolutionAvailability") return ret(first==0 && second==2);
    if (call=="cellVideoOutConfigure") {
        if (first) return ret(invalidOutput);
        auto* config=guest(second,16);
        if (config[0] && config[0]!=2) return ret(invalidResolution);
        fprintf(stderr,"VIDEO 720p format=%u pitch=%u\n",config[1],ld32(config+12));
        return ret(0);
    }
    return false;
}
}

bool dispatchGraphics(const char* name,PPUContext& ctx,u8*) {
    const std::string_view call(name);
    if (call.starts_with("cellVideoOut")) return dispatchVideo(call,ctx);
    if (!call.starts_with("cellGcm") && !call.starts_with("_cellGcm")) return false;
    auto arg=[&](unsigned index) { return u32(ctx.r[3+index]); };
    auto ret=[&](u32 value) { ctx.r[3]=s64(s32(value)); return true; };
    if (call=="_cellGcmSetFlipCommand") return ret(emitFlip(ctx));
    std::lock_guard lock(graphicsMutex);
    if (call=="_cellGcmInitBody")
        return ret(initialize(arg(0),arg(1),arg(2),arg(3),graphicsWindow,
                              std::getenv("KZ_PROGRAMS")!=nullptr));
    if (!initialized) return false;
    if (call=="cellGcmMapMainMemory") return ret(mapMain(arg(0),arg(1),arg(2)));
    if (call=="cellGcmUnmapIoAddress" || call=="cellGcmUnmapEaIoAddress")
        return ret(unmapIo(arg(0),call=="cellGcmUnmapEaIoAddress"));
    if (call=="cellGcmSetFlipHandler") { flipHandler=arg(0); return ret(0); }
    if (call=="cellGcmSetVBlankHandler") { blankHandler=arg(0); return ret(0); }
    if (call=="cellGcmSetUserHandler") { userHandler=arg(0); return ret(0); }
    if (call=="cellGcmSetFlipMode") {
        if (arg(0)!=1 && arg(0)!=2) return ret(invalid);
        flipMode=arg(0);
        return ret(0);
    }
    if (call=="cellGcmSetFlipImmediate") {
        if (arg(0)>=buffers.size() || !buffers[arg(0)].width) return ret(invalid);
        immediateFlip=arg(0)+1;
        return ret(0);
    }
    if (call=="cellGcmGetControlRegister") return ret(control);
    if (call=="cellGcmGetLabelAddress") return ret(arg(0)<256 ? labels+arg(0)*16 : 0);
    if (call=="cellGcmGetOffsetTable") {
        st32(guest(arg(0),8),ioTable);
        st32(guest(arg(0)+4,4),eaTable);
        return ret(0);
    }
    if (call=="cellGcmGetConfiguration") {
        const u32 values[]={local,commandStart,localSize,ioSize,650000000,500000000};
        auto* output=guest(arg(0),sizeof values);
        for (u32 value:values) { st32(output,value); output+=4; }
        return ret(0);
    }
    if (call=="cellGcmAddressToOffset") return ret(addressToOffset(arg(0),arg(1)));
    if (call=="cellGcmSetTileInfo") {
        const u32 index=arg(0), location=arg(1), offset=arg(2), size=arg(3),
                  pitch=arg(4), compression=arg(5), base=arg(6), bank=arg(7);
        if (index>=tiles.size() || base>=2048 || bank>=4) return ret(0x80210003);
        if (((offset|size)&0xffff) || (pitch&255)) return ret(0x80210004);
        if (location>1 || (compression && (compression<7 || compression>12)))
            return ret(0x80210002);
        tiles[index]={location,offset,size,pitch,compression,base,bank,tiles[index].bound};
        return ret(0);
    }
    if (call=="cellGcmBindTile" || call=="cellGcmUnbindTile") {
        if (arg(0)>=tiles.size()) return ret(0x80210003);
        tiles[arg(0)].bound=call=="cellGcmBindTile";
        return ret(0);
    }
    if (call=="cellGcmBindZcull" || call=="cellGcmUnbindZcull") {
        if (arg(0)>=zculls.size()) return ret(0x80210003);
        auto& zcull=zculls[arg(0)];
        if (call=="cellGcmBindZcull") zcull={arg(1),arg(2),arg(3),arg(4),true};
        else zcull.bound=false;
        return ret(0);
    }
    if (call=="cellGcmSetDisplayBuffer") return ret(registerBuffer(arg(0),arg(1),arg(2),arg(3),arg(4)));
    return false;
}

void enableGraphicsWindow() { graphicsWindow=true; }

void checkGraphics(bool window) {
    using namespace rsx;
    using namespace std::chrono_literals;
    constexpr u32 ram=0x20000000, io=ram+megabyte, frameOffset=0x01000000;
    constexpr u32 width=64, height=64, pitch=width*4;
    constexpr u32 color=0xff386ac4;
    mapGuest(ram,4*megabyte);
    if (window) enableGraphicsWindow();
    PPUContext tls{};
    tls.r[4]=ram;
    tls.r[5]=16;
    setTLS(tls);
    PPUContext init{};
    init.r[3]=ram; init.r[4]=0x10000; init.r[5]=megabyte; init.r[6]=io;
    if (!dispatchGraphics("_cellGcmInitBody",init,g_mem) || init.r[3])
        stop("graphics test initialization");
    auto invoke=[](const char* name,std::initializer_list<u32> args) {
        PPUContext ctx{};
        std::copy(args.begin(),args.end(),ctx.r+3);
        if (!dispatchGraphics(name,ctx,g_mem) || ctx.r[3]) stop(name);
    };
    invoke("cellVideoOutGetState",{0,0,ram+0x200});
    invoke("cellVideoOutGetResolution",{2,ram+0x210});
    if (*guest(ram+0x208,1)!=2 || ld16(guest(ram+0x210,2))!=1280 ||
        ld16(guest(ram+0x212,2))!=720) stop("video output mode");
    invoke("cellGcmSetDisplayBuffer",{0,frameOffset,pitch,width,height});
    invoke("cellGcmAddressToOffset",{local+frameOffset,ram+4});
    if (ld32(guest(ram,4))!=context || ld32(guest(ram+4,4))!=frameOffset)
        stop("graphics guest address mapping");

    invoke("cellGcmMapMainMemory",{io+megabyte,2*megabyte,ram+4});
    const u32 mapped=ld32(guest(ram+4,4));
    if (gcm_io_to_ea(mapped)!=io+megabyte ||
        gcm_io_to_ea(mapped+megabyte)!=io+2*megabyte)
        stop("graphics secondary IO mapping");
    invoke("cellGcmUnmapEaIoAddress",{io+megabyte});
    if (gcm_io_to_ea(mapped) || gcm_io_to_ea(mapped+megabyte))
        stop("graphics IO mapping was not completely removed");
    static std::atomic<u32> seenFlips, seenBlanks, seenUser;
    invoke("cellGcmSetFlipHandler",{installNativeCallback(ram+0x100,[](PPUContext& ctx,u8*) {
        if (ctx.r[3]!=1 || currentID()==mainID || !ctx.r[13]) stop("GCM flip callback ABI");
        ++seenFlips;
    })});
    invoke("cellGcmSetVBlankHandler",{installNativeCallback(ram+0x108,[](PPUContext& ctx,u8*) {
        if (ctx.r[3]!=1 || currentID()==mainID || !ctx.r[13]) stop("GCM vblank callback ABI");
        ++seenBlanks;
    })});
    invoke("cellGcmSetUserHandler",{installNativeCallback(ram+0x110,[](PPUContext& ctx,u8*) {
        if (currentID()==mainID) stop("GCM user callback thread");
        seenUser=ctx.r[3];
    })});

    constexpr u32 secondOffset=frameOffset+0x10000, secondColor=0xffdb702b;
    invoke("cellGcmSetDisplayBuffer",{1,secondOffset,pitch,width,height});

    auto emit=[](std::initializer_list<std::pair<u32,u32>> registers) {
        u32 cursor=ld32(guest(context+8,4));
        for (auto [method,value]:registers) {
            st32(guest(cursor,8),1u<<18 | method);
            st32(guest(cursor+4,4),value);
            cursor+=8;
        }
        st32(guest(context+8,4),cursor);
    };
    auto fillSegment=[] {
        const u32 cursor=ld32(guest(context+8,4)), end=ld32(guest(context+4,4));
        std::memset(guest(cursor,end-cursor),0,end-cursor); // NOP packets
        st32(guest(context+8,4),end);
    };
    auto publish=[&](u32 expectedFlips) {
        const u32 target=ld32(guest(context+8,4))-io;
        word(control).store(bs(target),std::memory_order_release);
        const auto deadline=std::chrono::steady_clock::now()+5s;
        while (bs(word(control+4).load(std::memory_order_acquire))!=target ||
               flips.load()!=expectedFlips) {
            if (std::chrono::steady_clock::now()>=deadline) stop("graphics FIFO did not reach flip");
            std::this_thread::sleep_for(1ms);
        }
    };
    emit({
        {DMA_COLOR_A,0xfeed0000}, {RT_FORMAT,8 | 2<<5 | 1<<8},
        {RT_HORIZ,width<<16}, {RT_VERT,height<<16}, {RT_ENABLE,1},
        {PITCH_A,pitch}, {OFFSET_A,frameOffset}, {COLOR_MASK,0x01010101},
        {SCISSOR_H,width<<16}, {SCISSOR_V,height<<16},
        {CLEAR_COLOR,color}, {CLEAR_BUFFERS,0xf0},
        {0x64,0x20}, {0x6c,0x11223344}, {0x68,0x11223344}, {0x50,0xabcdef01}, {0xe948,0x55667788}
    });
    fillSegment();
    invoke("_cellGcmSetFlipCommand",{context,0});
    if (ld32(guest(context,4))!=io+0x8000) stop("graphics FIFO did not enter second segment");
    publish(1);
    if (bs(word(control+8).load())!=0xabcdef01 ||
        bs(word(labels+0x20).load())!=0x11223344)
        stop("graphics FIFO release ordering");

    emit({{OFFSET_A,secondOffset}, {CLEAR_COLOR,secondColor}, {CLEAR_BUFFERS,0xf0}});
    fillSegment();
    PPUContext callback{};
    callback.r[2]=0x1234;
    callback.r[3]=context;
    callback.r[4]=2;
    guest_call(callback,ld32(guest(context+12,4)));
    if (callback.r[3] || callback.r[2]!=0x1234 || ld32(guest(context,4))!=io)
        stop("graphics FIFO callback did not return to first segment");
    invoke("cellGcmSetFlipMode",{1});
    constexpr u32 copiedContext=ram+0x220;
    std::memcpy(guest(copiedContext,16),guest(context,16),16);
    invoke("_cellGcmSetFlipCommand",{copiedContext,1});
    st32(guest(context+8,4),ld32(guest(copiedContext+8,4)));
    publish(2);

    const auto callbackDeadline=std::chrono::steady_clock::now()+2s;
    while (seenFlips.load()!=2 || !seenBlanks.load() || seenUser.load()!=0x55667788) {
        if (std::chrono::steady_clock::now()>=callbackDeadline) stop("graphics callbacks did not complete");
        std::this_thread::sleep_for(1ms);
    }
    // Exercise the runtime channel used by translated SPU DMA. The renderer
    // must supply the GPU pixels before the transfer can complete.
    const u32 firstFrame=local+frameOffset;
    if (!watch_is_gpu_owned(firstFrame,128)) stop("graphics DMA test requires a GPU-owned surface");
    auto* spu=spu_new("graphics DMA check");
    spu->c.mfc={0,0,firstFrame,128,0};
    kz::spu_transfer(spu->c,0x40); // GET
    for (unsigned index=0; index<128; index+=4)
        if (ld32(spu->ls+index)!=color) stop("SPU read stale graphics memory");

    const u32 secondFrame=local+secondOffset;
    if (!watch_is_gpu_owned(secondFrame,128)) stop("graphics DMA PUT requires a GPU-owned surface");
    constexpr u32 overwritten=0xff41b88e;
    st32(spu->ls,overwritten);
    spu->c.mfc={0,0,secondFrame,4,0};
    kz::spu_transfer(spu->c,0x20); // PUT must preserve neighbouring pixels
    spu_delete(spu);
    spuMemorySync.store(nullptr,std::memory_order_release);
    reader.request_stop();
    reader.join();
    blankThread.request_stop();
    blankThread.join();
    {
        std::lock_guard lock(interruptMutex);
        stopInterrupts=true;
    }
    interruptReady.notify_one();
    if (joinWorker(ld64(guest(interruptID,8)),0)) stop("GCM interrupt worker join");
    // The test owns the renderer again after the FIFO thread has stopped.
    guest_read(local+frameOffset,width*height*4);
    guest_read(local+secondOffset,width*height*4);
    backend_wait();
    auto verifyFrame=[&](u32 offset,u32 expected,u32 first) {
        auto* pixels=guest(local+offset,width*height*4);
        for (u32 pixel=0;pixel<width*height;++pixel) {
            const u32 wanted=pixel ? expected : first;
            const u32 actual=ld32(pixels+pixel*4);
            if (actual!=wanted)
                kz_fatal(nullptr,"GCM frame pixel %u: expected %08X, got %08X",pixel,wanted,actual);
        }
    };
    verifyFrame(frameOffset,color,color);
    verifyFrame(secondOffset,secondColor,overwritten);
    if (window) {
        if (macFramesPresented()!=2) stop("graphics frame was not presented");
        const auto visibleUntil=std::chrono::steady_clock::now()+2s;
        while (std::chrono::steady_clock::now()<visibleUntil) {
            pumpMacWindow();
            std::this_thread::sleep_for(10ms);
        }
    }
    vk_shutdown();
    if (vk_errors) stop("graphics Vulkan errors");
    fprintf(stderr,"PASS SPU DMA GET and partial PUT on GPU-owned surfaces\n");
    fprintf(stderr,"PASS flip, vertical blank and user callbacks on guest interrupt worker\n");
    fprintf(stderr,"PASS GCM FIFO: two %s flips, two segment rollovers, %u matching pixels\n",
            window ? "presented" : "offscreen",2*width*height);
}
