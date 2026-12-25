#pragma once
#include "Host.h"
#include <kz/reservation.h>
#include <atomic>

bool waitReservation(kz::ResWord& word, u32 expected, u32 milliseconds);
void wakeReservation(void* word);

// Apple Silicon supports a 16-byte atomic compare-and-swap on aligned addresses.
// Preserve any PPU stores that raced with the SPU's conditional store.
inline bool compareStoreQuad(u64* target, u64* expected, const u64* replacement) {
    using Quad = unsigned __int128;
    static_assert(__atomic_always_lock_free(sizeof(Quad), nullptr));
    Quad observed, desired;
    __builtin_memcpy(&observed, expected, sizeof observed);
    __builtin_memcpy(&desired, replacement, sizeof desired);
    bool stored = __atomic_compare_exchange_n(reinterpret_cast<Quad*>(target),
                                               &observed, desired, false,
                                               __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    if (!stored) __builtin_memcpy(expected, &observed, sizeof observed);
    return stored;
}

// Installed by the graphics runtime once the command queue is ready.
using SpuMemorySync = void (*)(u32 address,u32 size,bool write);
extern std::atomic<SpuMemorySync> spuMemorySync;

inline void prepareSpuMemory(u32 address,u32 size,bool write) {
    if (auto sync=spuMemorySync.load(std::memory_order_acquire)) sync(address,size,write);
}
