#pragma once

// AppKit calls must run on the process's main thread.
const void* createMacLayer();
void pumpMacWindow();

// Runs the guest on a large-stack worker while AppKit owns the main thread.
[[noreturn]] void runMacApplication(void (*entry)(void*), void* argument);
