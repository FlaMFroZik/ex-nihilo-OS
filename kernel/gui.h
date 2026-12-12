#ifndef KERNEL_GUI_H
#define KERNEL_GUI_H

#include <stdint.h>

#define GUI_REQUEST_WINDOW 1u
#define GUI_REQUEST_RECT   2u
#define GUI_REQUEST_TEXT   3u
#define GUI_REQUEST_CLOSE   4u
#define GUI_REQUEST_SHUTDOWN 5u
#define GUI_TEXT_MAX        64u
#define GUI_EVENT_MOUSE     1u
#define GUI_EVENT_KEY       2u
#define GUI_EVENT_CLOSE     3u

typedef struct {
    uint32_t type;
    uint32_t window_id;
    int32_t x, y;             /* position relative to window */
    uint32_t buttons;
} gui_event_t;

typedef struct {
    uint32_t type;
    uint32_t owner_pid; /* filled by the kernel on receive */
    uint32_t window_id;
    uint32_t x, y, width, height;
    uint32_t color;
    char text[GUI_TEXT_MAX];
} gui_request_t;

#endif
