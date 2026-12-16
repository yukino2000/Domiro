// SPDX-License-Identifier: MIT
#pragma once
#include "domiro_web.h"

// The domiro_web_v3 table is independent of the behavior ABI.
// Calls belong to the owner thread. String inputs are NUL-terminated UTF-8.
struct DomiroWebApi {
    bool (*start)();
    bool (*stop)();
    DomiroWebView* (*create)(const DomiroWebFile* files, size_t count, const char* entry,
                            uint32_t width, uint32_t height, float scale, uint32_t network,
                            const char* identity);
    void (*destroy)(DomiroWebView* view);
    int32_t (*pump)(DomiroWebView* view);
    int32_t (*resize)(DomiroWebView* view, uint32_t width, uint32_t height, float scale);
    int32_t (*focus)(DomiroWebView* view, uint8_t focused);
    // Coordinates and wheel deltas are in device pixels; positive deltas go left/up.
    int32_t (*pointer)(DomiroWebView* view, uint32_t kind, float x, float y,
                       uint32_t button, uint32_t modifiers, float dx, float dy);
    int32_t (*key)(DomiroWebView* view, uint8_t pressed, const char* key, const char* code,
                   uint32_t modifiers, uint8_t repeat);
    int32_t (*ime)(DomiroWebView* view, uint32_t kind, const char* text,
                   int32_t selection_start, int32_t selection_end);
    int (*cursor)(DomiroWebView* view);
    // Successful frame acquisition borrows the mapping until releaseFrame.
    // Busy producer: returns IDLE, try again on the next pump.
    int32_t (*frame)(DomiroWebView* view, DomiroWebFrame* out);
    void (*releaseFrame)(DomiroWebView* view);
    // Dequeue JSON bytes without a NUL terminator. A short buffer does not consume the message.
    int32_t (*message)(DomiroWebView* view, uint8_t* buffer, size_t capacity);
};
using DomiroWebGetter = const DomiroWebApi* (*)();
