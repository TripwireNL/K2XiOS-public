#include "SpuHost.h"
#include "Graphics.h"
#include "MacWindow.h"
#include "runtime.h"
#include <kz/game_link.h>
#include <TargetConditionals.h>
#include <cstring>
#include <fstream>
#include <thread>
#include <vector>

namespace {
std::vector<PPUFunc*> table;

const KzGameInfo* linkGameModule() {
    static kz::ResWord reservations[1u << kz::kResBits]{};
    KzRuntimeLink link{kGameLinkVersion, reservations, wakeReservation,
                       [] { std::this_thread::yield(); }};
    auto* info = kz_game_link(&link);
#ifdef K2X_DISC_ONLY
    constexpr u32 functionCount = 49507, importCount = 342;
#else
    constexpr u32 functionCount = 49798, importCount = 343;
#endif
    if (!info || info->version != kGameLinkVersion || info->func_count != functionCount ||
        info->import_count != importCount || info->spu_program_count != 58) stop("wrong module");
    table.assign((info->text_end-info->text_begin)/4,nullptr);
    for (u32 i=0; i<info->func_count; ++i) {
        auto e = info->func_entries[i];
        if (!e.fn || e.addr%4 || e.addr < info->text_begin || e.addr >= info->text_end)
            stop("bad function entry");
        auto& slot = table[(e.addr-info->text_begin)/4];
        if (slot) stop("duplicate function");
        slot = e.fn;
    }
    *info->func_table = table.data();
    return info;
}
}

static constexpr u64 space = 1ull << 32;
static int runGame(int argc,const char* const* argv) {
    const bool checks=argc==5 && !strcmp(argv[4],"--self-test");
    if (!checks && argc != 4) return 2;
    const bool hasUpdate = argv[3][0] != '\0';
#ifdef K2X_DISC_ONLY
    if (hasUpdate) stop("disc build requires disc content");
#else
    if (!hasUpdate) stop("update build requires update content");
#endif
    std::ifstream file(argv[1], std::ios::binary | std::ios::ate);
    if (!file || file.tellg() < 64 || file.tellg() > 0x10000000) stop("ELF size");
    std::vector<u8> elf(file.tellg());
    file.seekg(0);
    if (!file.read((char*)elf.data(), elf.size()) || memcmp(elf.data(), "\177ELF\2\2", 6)
        || ld16(elf.data()+18) != 21 || ld16(elf.data()+54) != 56) stop("invalid PPC64 ELF");
    const u64 opd = ld64(elf.data()+24), ph = ld64(elf.data()+32);
    const u32 count = ld16(elf.data()+56);
    if (opd >= space || ph > elf.size() || 56ull * count > elf.size()-ph) stop("ELF headers");
    reserveGuest();
    mountContent(argv[2],argv[3]);
    const auto* info=linkGameModule();
    if (checks) { checkServices(hasUpdate); return 0; }
    PPUContext ctx{};
    for (u32 i=0; i<count; ++i) {
        u8* p = elf.data()+ph+56*i;
        u32 type = ld32(p);
        if (type != 1 && type != 7) continue;
        u64 offset = ld64(p+8), va = ld64(p+16), bytes = ld64(p+32), size = ld64(p+40);
        if (offset > elf.size() || bytes > elf.size()-offset || bytes > size ||
            va >= space || size >= space || va+size > space) stop("ELF segment range");
        if (!size) continue;
        if (type == 7) {
            ctx.r[8] = va; ctx.r[9] = bytes; ctx.r[10] = size;
        } else {
            mapGuest(va, size);
            memcpy(g_mem+va, elf.data()+offset, bytes);
        }
    }
    u32 code = ld32(guest(opd, 8));
    if (code != 0x105e0 || !table.at((code-info->text_begin)/4)) stop("unexpected entry");
    mapGuest(stackBase, stackSize);
    const u32 args = stackBase + stackSize - 0x300;
    ctx.r[1] = args - 0x100;
    ctx.r[2] = ld32(g_mem+opd+4);
    strcpy((char*)g_mem+args+32, "/dev_bdvd/PS3_GAME/USRDIR/EBOOT.BIN");
    st64(g_mem+args, args+32);
    ctx.r[3]=1; ctx.r[4]=args; ctx.r[5]=args+16; ctx.r[7]=mainID;
    ctx.r[11]=opd; ctx.r[12]=0x100000;
    fprintf(stderr,"ENTER code=%08x toc=%08x stack=%08x tls=%08x\n",
            code, (u32)ctx.r[2], (u32)ctx.r[1], (u32)ctx.r[8]);
    table[(code-info->text_begin)/4](ctx,g_mem);
    fprintf(stderr,"RETURN %llu\n", (unsigned long long)ctx.r[3]);
    std::_Exit(0);
}


#if TARGET_OS_IOS
extern "C" int runDiscGame(const char* elf, const char* disc) {
    const char* argv[] = {"K2XDisc", elf, disc, ""};
    enableGraphicsWindow();
    return runGame(4, argv);
}
#else
int main(int argc,char** argv) {
    if (argc==2 && !strcmp(argv[1],"--graphics-test")) {
        reserveGuest();
        linkGameModule();
        checkGraphics(false);
        std::_Exit(0);
    }
    if (argc==2 && !strcmp(argv[1],"--graphics-window")) {
        runMacApplication([](void*) {
            reserveGuest();
            linkGameModule();
            checkGraphics(true);
        },nullptr);
    }
    if (argc==5 && !strcmp(argv[4],"--window")) {
        runMacApplication([](void* data) {
            enableGraphicsWindow();
            std::_Exit(runGame(4,static_cast<char**>(data)));
        },argv);
    }
    return runGame(argc,argv);
}
#endif
