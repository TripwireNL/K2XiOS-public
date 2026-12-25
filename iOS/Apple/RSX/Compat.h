#pragma once
#include <immintrin.h>
#include <thread>
#include <unistd.h>
#include <cstdio>
#define SwitchToThread() std::this_thread::yield()
#define Sleep(ms) std::this_thread::sleep_for(std::chrono::milliseconds(ms))
#define MoveFileExA(a,b,flag) rename(a,b)
#define _fsopen(a,b,flag) fopen(a,b)
#define _chsize_s ftruncate
#define _fileno fileno
inline unsigned long long _umul128(unsigned long long a, unsigned long long b, unsigned long long* high) {
    unsigned __int128 product = static_cast<unsigned __int128>(a) * b;
    *high = product >> 64;
    return product;
}
inline long long __rdtsc() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
struct LARGE_INTEGER { long long QuadPart; };
inline void QueryPerformanceFrequency(LARGE_INTEGER* out) { out->QuadPart = 1000000000; }
inline void QueryPerformanceCounter(LARGE_INTEGER* out) { out->QuadPart = __rdtsc(); }
