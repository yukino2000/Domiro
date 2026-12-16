// SPDX-License-Identifier: MIT
#ifndef DOMIRO_WEB_H
#define DOMIRO_WEB_H

#include <stddef.h>
#include <stdint.h>

typedef struct DomiroWebView DomiroWebView;

enum {
    DOMIRO_WEB_OFFLINE = 0,
    DOMIRO_WEB_BROWSER = 1
};

/* Asset paths are relative to the page directory, with '/' separators. */
typedef struct {
    const char *path;
    const uint8_t *data;
    size_t size;
} DomiroWebFile;

/* Borrowed packed, top-down RGBA8 pixels. */
typedef struct {
    const uint8_t *pixels;
    size_t len;
    uint32_t width;
    uint32_t height;
    size_t stride;
    uint64_t serial;
} DomiroWebFrame;

enum {
    DOMIRO_WEB_ERROR = -1,
    DOMIRO_WEB_IDLE = 0,
    DOMIRO_WEB_FRAME_READY = 1
};

enum {
    DOMIRO_WEB_POINTER_MOVE = 0,
    DOMIRO_WEB_POINTER_DOWN = 1,
    DOMIRO_WEB_POINTER_UP = 2,
    DOMIRO_WEB_POINTER_LEAVE = 3,
    DOMIRO_WEB_POINTER_WHEEL = 4
};

enum {
    DOMIRO_WEB_BUTTON_NONE = 0,
    DOMIRO_WEB_BUTTON_LEFT = 1,
    DOMIRO_WEB_BUTTON_MIDDLE = 2,
    DOMIRO_WEB_BUTTON_RIGHT = 3,
    DOMIRO_WEB_BUTTON_BACK = 4,
    DOMIRO_WEB_BUTTON_FORWARD = 5
};

enum {
    DOMIRO_WEB_SHIFT = 1u << 0,
    DOMIRO_WEB_CONTROL = 1u << 1,
    DOMIRO_WEB_ALT = 1u << 2,
    DOMIRO_WEB_META = 1u << 3
};

enum {
    DOMIRO_WEB_IME_START = 0,
    DOMIRO_WEB_IME_UPDATE = 1,
    DOMIRO_WEB_IME_COMMIT = 2,
    DOMIRO_WEB_IME_CANCEL = 3
};

#define DOMIRO_WEB_MESSAGE_MAX (64u * 1024u)

#endif
