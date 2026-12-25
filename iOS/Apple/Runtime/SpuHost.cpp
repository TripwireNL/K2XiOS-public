#include "SpuHost.h"
#include "runtime.h"
#include <cstdarg>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string_view>

std::atomic<SpuMemorySync> spuMemorySync;
namespace {
struct WaitBucket {
    std::mutex mutex;
    std::condition_variable changed;
};
WaitBucket waits[64];

WaitBucket& bucket(const void* word) {
    return waits[(reinterpret_cast<std::uintptr_t>(word) / sizeof(kz::ResWord)) % 64];
}

auto& imports() {
    // Registration happens during static initialization. Dispatch is read-only.
    static std::map<std::string_view, ImportFn, std::less<>> registry;
    return registry;
}
}

void wakeReservation(void* word) {
    auto& slot = bucket(word);
    std::lock_guard lock(slot.mutex);
    slot.changed.notify_all();
}

bool waitReservation(kz::ResWord& word, u32 expected, u32 milliseconds) {
    auto& slot = bucket(&word);
    std::unique_lock lock(slot.mutex);
    return slot.changed.wait_for(lock, std::chrono::milliseconds(milliseconds),
                                 [&] { return kz::res_load(word) != expected; });
}

void import_register(const char* name, ImportFn fn) {
    if (!imports().emplace(name, fn).second) stop("duplicate native import");
}

bool dispatchRegisteredImport(const char* name, PPUContext& ctx, u8* base) {
    auto item = imports().find(name);
    if (item == imports().end()) return false;
    item->second(ctx, base);
    return true;
}

void kz_log(const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    flockfile(stderr);
    vfprintf(stderr, format, arguments);
    fputc('\n', stderr);
    funlockfile(stderr);
    va_end(arguments);
}

[[noreturn]] void kz_fatal(PPUContext* ctx, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    flockfile(stderr);
    if (ctx) fprintf(stderr, "PPU %08x lr=%08x: ", currentID(), u32(ctx->lr));
    vfprintf(stderr, format, arguments);
    fputc('\n', stderr);
    funlockfile(stderr);
    va_end(arguments);
    stop("native PS3 runtime");
}
