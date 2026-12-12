#ifndef LIBC_GUI_CLIENT_H
#define LIBC_GUI_CLIENT_H

#include <stdint.h>
#include "kernel/gui.h"
#include "kernel/syscall.h"

typedef uint32_t gui_window_id_t;

static inline void gui_text_copy(char dst[GUI_TEXT_MAX], const char *src)
{
    unsigned int i = 0;
    if (src)
        while (i + 1 < GUI_TEXT_MAX && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static inline int gui_client_submit(gui_request_t *request)
{ return sys_gui_post(request); }

static inline gui_window_id_t gui_window_create(uint32_t x, uint32_t y,
                                                 uint32_t width, uint32_t height,
                                                 const char *title)
{
    static uint32_t serial;
    gui_request_t request = {0};
    request.type = GUI_REQUEST_WINDOW;
    request.window_id = ((uint32_t)sys_getpid() << 16) | (++serial & 0xFFFFu);
    if (request.window_id == 0) request.window_id = ++serial;
    request.x = x; request.y = y; request.width = width; request.height = height;
    request.color = 0x002D3548u;
    gui_text_copy(request.text, title);
    return gui_client_submit(&request) == 0 ? request.window_id : 0;
}

static inline int gui_window_fill(gui_window_id_t id, uint32_t x, uint32_t y,
                                  uint32_t width, uint32_t height, uint32_t rgb)
{
    gui_request_t request = {0};
    request.type = GUI_REQUEST_RECT; request.window_id = id;
    request.x = x; request.y = y; request.width = width; request.height = height;
    request.color = rgb;
    return gui_client_submit(&request);
}

static inline int gui_window_text(gui_window_id_t id, uint32_t x, uint32_t y,
                                  const char *text, uint32_t rgb)
{
    gui_request_t request = {0};
    request.type = GUI_REQUEST_TEXT; request.window_id = id;
    request.x = x; request.y = y; request.color = rgb;
    gui_text_copy(request.text, text);
    return gui_client_submit(&request);
}

static inline int gui_window_close(gui_window_id_t id)
{
    gui_request_t request = {0};
    request.type = GUI_REQUEST_CLOSE; request.window_id = id;
    return gui_client_submit(&request);
}

static inline int gui_server_request_shutdown(void)
{
    gui_request_t request = {0};
    request.type = GUI_REQUEST_SHUTDOWN;
    return gui_client_submit(&request);
}

static inline int gui_client_poll_event(gui_event_t *event)
{ return sys_gui_poll_event(event); }

#endif
