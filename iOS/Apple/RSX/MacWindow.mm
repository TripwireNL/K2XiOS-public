#include "MacWindow.h"
#include <cstdio>
#include <cstdlib>
#include <pthread.h>
#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

static const void* createLayerOnMain() {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    NSRect rect = NSMakeRect(0, 0, 512, 512);
    NSWindow* window = [[NSWindow alloc] initWithContentRect:rect
        styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    window.title = @"K2XApple · RSX presentation test";
    CAMetalLayer* layer = [CAMetalLayer layer];
    layer.contentsScale = window.backingScaleFactor;
    layer.drawableSize = CGSizeMake(rect.size.width * layer.contentsScale,
                                    rect.size.height * layer.contentsScale);
    window.contentView.wantsLayer = YES;
    window.contentView.layer = layer;
    [window center];
    if (!NSApp.running) [NSApp finishLaunching];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    return layer;
}

const void* createMacLayer() {
    if ([NSThread isMainThread]) return createLayerOnMain();
    __block const void* layer = nullptr;
    dispatch_sync(dispatch_get_main_queue(), ^{ layer = createLayerOnMain(); });
    return layer;
}

void pumpMacWindow() {
    if (![NSThread isMainThread]) return;
    @autoreleasepool {
        while (NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                    untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES]) {
            [NSApp sendEvent:event];
        }
        [NSApp updateWindows];
    }
}

[[noreturn]] void runMacApplication(void (*entry)(void*), void* argument) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        struct Entry { void (*function)(void*); void* argument; } task{entry,argument};
        pthread_attr_t attributes;
        pthread_t thread;
        if (pthread_attr_init(&attributes) || pthread_attr_setstacksize(&attributes,64u<<20) ||
            pthread_attr_setdetachstate(&attributes,PTHREAD_CREATE_DETACHED) ||
            pthread_create(&thread,&attributes,[](void* data) -> void* {
                const auto work = *static_cast<Entry*>(data);
                work.function(work.argument);
                std::_Exit(0);
            },&task)) {
            fputs("cannot start the macOS runtime thread\n",stderr);
            std::_Exit(3);
        }
        pthread_attr_destroy(&attributes);
        [NSApp run];
    }
    std::_Exit(3);
}
