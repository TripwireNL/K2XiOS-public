#pragma once
#include <kz/ppu_ops.h>
#include <cstdio>
#include <cstdlib>
constexpr u32 mainID = 0x1000001;
constexpr u32 stackBase = 0xd0000000;
constexpr u32 stackSize = 0x100000;
[[noreturn]] void stop(const char* reason);
void checkServices(bool hasUpdate);
void reserveGuest();
void mapGuest(u32 addr, u32 size);
u8* guest(u32 addr, u32 size);
void releaseGuest(u32 addr, u32 size);
bool mappedGuest(u32 addr, u32 size);
extern u32 nextObject;
bool dispatchKernel(PPUContext&);
void mountContent(const char* disc, const char* update);
void setDiscRoot(const char* disc);
u32 fileCall(PPUContext&,u32);
u32 currentID();
void currentStack(u8* out);
u32 getWorkerPriority(u64 id,u32 out);
u32 setWorkerPriority(u64 id,s32 priority);
void setTLS(PPUContext&);
u32 createWorker(PPUContext&,u8* base);
[[noreturn]] void exitWorker(u64 code);
u32 joinWorker(u32 id,u32 out);
u32 detachWorker(u32 id);
u32 gameParam(PPUContext&,bool integer);
bool dispatchRegisteredImport(const char*, PPUContext&, u8*);
bool spu_syscall(PPUContext&, u32);
u32 mountCache(PPUContext&);
u32 installNativeCallback(u32 descriptor, PPUFunc* fn);
