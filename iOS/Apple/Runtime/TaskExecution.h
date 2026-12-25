#pragma once
#include <condition_variable>
#include <mutex>
#include <pthread.h>

// One persistent stack per suspendable SPU task. A scheduler worker hands
// ownership to the task thread and waits until it yields or returns.
class TaskExecution {
public:
    using Entry = void (*)(void*);
    TaskExecution(Entry entry, void* argument);
    ~TaskExecution();

    TaskExecution(const TaskExecution&) = delete;
    TaskExecution& operator=(const TaskExecution&) = delete;

    void resume();
    bool suspend(); // false during teardown
    bool finished();

private:
    enum class State { waiting, running, stopping, finished };

    static void* start(void* argument);
    void run();

    Entry entry_;
    void* argument_;
    pthread_t thread_{};
    std::mutex mutex_;
    std::condition_variable changed_;
    State state_ = State::waiting;
};
