#include "Host.h"
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>

// Keep all object types in a distinct range from the memory service handles.
namespace {
constexpr u32 OK=0, EINVAL_=0x80010002, ESRCH_=0x80010005, EDEADLK_=0x80010008,
              EPERM_=0x80010009, EBUSY_=0x8001000a, ETIMEDOUT_=0x8001000b;
u32 obj_next = 0x8e000100;
#define P(a) guest(u32(a), 4)
#define event_queue_by_key queueByKey
#include "Objects.inc"
#undef event_queue_by_key
}
u32 event_queue_by_key(u64 key) { return queueByKey(key); }
u32 event_queue_push(u32 id, u64 source, u64 d1, u64 d2, u64 d3) {
    auto queue = obj<EvQueue>(id);
    if (!queue) return ESRCH_;
    std::lock_guard lock(queue->m);
    if (queue->dead) return ESRCH_;
    if (queue->q.size() >= queue->cap) return EBUSY_;
    queue->q.push_back({{source, d1, d2, d3}});
    queue->cv.notify_one();
    return OK;
}
bool dispatchKernel(PPUContext& ctx) {
    u32 me=currentID(), n=ctx.r[11];
    auto ret = [&](u32 value) { ctx.r[3]=(s64)(s32)value; return true; };
#define A(i) (ctx.r[3+(i)])
#define A32(i) u32(A(i))
    switch (n) {
#include "Syscalls.inc"
    default: return false;
    }
}
