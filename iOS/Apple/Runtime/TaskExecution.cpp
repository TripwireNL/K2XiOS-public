#include "TaskExecution.h"
#include "Host.h"

TaskExecution::TaskExecution(Entry entry, void* argument)
    : entry_(entry), argument_(argument) {
    pthread_attr_t attributes;
    if (pthread_attr_init(&attributes) || pthread_attr_setstacksize(&attributes, 8 << 20))
        stop("cannot configure SPU task stack");
    int error = pthread_create(&thread_, &attributes, start, this);
    pthread_attr_destroy(&attributes);
    if (error) stop("cannot create SPU task thread");
}

TaskExecution::~TaskExecution() {
    {
        std::lock_guard lock(mutex_);
        if (state_ == State::running) stop("cannot destroy a running SPU task");
        if (state_ != State::finished) state_ = State::stopping;
    }
    changed_.notify_all();
    if (pthread_join(thread_, nullptr)) stop("cannot join SPU task thread");
}

void TaskExecution::resume() {
    std::unique_lock lock(mutex_);
    if (state_ != State::waiting) stop("cannot resume SPU task");
    state_ = State::running;
    changed_.notify_all();
    changed_.wait(lock, [&] { return state_ != State::running; });
}

bool TaskExecution::suspend() {
    std::unique_lock lock(mutex_);
    if (state_ != State::running) stop("cannot suspend SPU task");
    state_ = State::waiting;
    changed_.notify_all();
    changed_.wait(lock, [&] { return state_ != State::waiting; });
    return state_ == State::running;
}

bool TaskExecution::finished() {
    std::lock_guard lock(mutex_);
    return state_ == State::finished;
}

void* TaskExecution::start(void* argument) {
    static_cast<TaskExecution*>(argument)->run();
    return nullptr;
}

void TaskExecution::run() {
    pthread_setname_np("SPURS task");
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return state_ != State::waiting; });
    if (state_ == State::running) {
        lock.unlock();
        entry_(argument_);
        lock.lock();
    }
    state_ = State::finished;
    changed_.notify_all();
}
