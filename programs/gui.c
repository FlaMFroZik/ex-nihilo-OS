#include <stdint.h>
#include "kernel/syscall.h"
#include "kernel/gui.h"
#include "libc/gui.h"

#define WINDOW_LIMIT 8u
#define TITLE_BAR_H 22u

typedef struct {
    int used;
    uint32_t id, owner;
    uint32_t x, y, width, height, color;
    char title[GUI_TEXT_MAX];
} window_t;

static window_t windows[WINDOW_LIMIT];
static uint32_t mouse_x, mouse_y, mouse_buttons;
static int dragging = -1;
static int focused_window = -1;

static void copy_text(char *dst, const char *src)
{
    unsigned int i = 0;
    while (i + 1 < GUI_TEXT_MAX && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static window_t *find_window(uint32_t owner, uint32_t id)
{
    for (unsigned int i = 0; i < WINDOW_LIMIT; i++)
        if (windows[i].used && windows[i].id == id && windows[i].owner == owner)
            return &windows[i];
    return 0;
}

static void draw_window(gui_context_t *gui, const window_t *w)
{
    uint32_t border = 0x00101828u;
    gui_fill_rect(gui, w->x, w->y, w->width, w->height, border);
    gui_fill_rect(gui, w->x + 2, w->y + 2, w->width - 4, TITLE_BAR_H,
                  0x003A6595u);
    gui_fill_rect(gui, w->x + 2, w->y + TITLE_BAR_H + 2,
                  w->width - 4, w->height - TITLE_BAR_H - 4, w->color);
    gui_draw_text(gui, w->x + 9, w->y + 9, w->title, 0x00FFFFFFu);
    gui_fill_rect(gui, w->x + w->width - 19, w->y + 7, 10, 10,
                  0x00D95555u);
}

static void draw_cursor(gui_context_t *gui)
{
    for (uint32_t row = 0; row < 12; row++)
        for (uint32_t col = 0; col <= row / 2; col++)
            gui_pixel(gui, mouse_x + col, mouse_y + row,
                      (col == 0 || col == row / 2) ? 0x00000000u : 0x00FFFFFFu);
}

static void draw_desktop(gui_context_t *gui)
{
    gui_fill_rect(gui, 0, 0, gui->width, gui->height, 0x00243A56u);
    gui_fill_rect(gui, 0, 0, gui->width, 30, 0x00151E2Du);
    gui_draw_text(gui, 12, 11, "EX NIHILO GUI SERVER", 0x00FFFFFFu);
    gui_fill_rect(gui, 0, gui->height - 36, gui->width, 36, 0x00151E2Du);
    gui_fill_rect(gui, 8, gui->height - 30, 96, 24, 0x003A6595u);
    gui_draw_text(gui, 20, gui->height - 22, "DESKTOP", 0x00FFFFFFu);
    for (unsigned int i = 0; i < WINDOW_LIMIT; i++)
        if (windows[i].used) draw_window(gui, &windows[i]);
    draw_cursor(gui);
}

static int dispatch_request(gui_context_t *gui, const gui_request_t *request)
{
    if (request->type == GUI_REQUEST_SHUTDOWN) return 1;
    if (request->type == GUI_REQUEST_WINDOW) {
        window_t *w = find_window(request->owner_pid, request->window_id);
        if (!w) {
            for (unsigned int i = 0; i < WINDOW_LIMIT; i++)
                if (!windows[i].used) { w = &windows[i]; break; }
        }
        if (!w || request->width < 80 || request->height < 60 ||
            request->x >= gui->width || request->y >= gui->height) return 0;
        w->used = 1; w->owner = request->owner_pid; w->id = request->window_id;
        w->x = request->x; w->y = request->y;
        w->width = request->width > gui->width - w->x
                       ? gui->width - w->x : request->width;
        w->height = request->height > gui->height - w->y
                        ? gui->height - w->y : request->height;
        if (w->width < 80 || w->height < 60) { w->used = 0; return 0; }
        w->color = request->color ? request->color : 0x002D3548u;
        copy_text(w->title, request->text);
        focused_window = (int)(w - windows);
    } else if (request->type == GUI_REQUEST_CLOSE) {
        window_t *w = find_window(request->owner_pid, request->window_id);
        if (w) {
            if (focused_window == (int)(w - windows)) focused_window = -1;
            w->used = 0;
        }
    } else {
        window_t *w = find_window(request->owner_pid, request->window_id);
        if (!w) return 0;
        if (request->type == GUI_REQUEST_RECT) {
            if (request->x >= w->width - 4 || request->y >= w->height - TITLE_BAR_H - 4)
                return 0;
            uint32_t max_w = w->width - 4 - request->x;
            uint32_t max_h = w->height - TITLE_BAR_H - 4 - request->y;
            uint32_t width = request->width > max_w ? max_w : request->width;
            uint32_t height = request->height > max_h ? max_h : request->height;
            gui_fill_rect(gui, w->x + 2 + request->x,
                          w->y + TITLE_BAR_H + 2 + request->y,
                          width, height, request->color);
        } else if (request->type == GUI_REQUEST_TEXT) {
            if (request->x < w->width && request->y < w->height)
                gui_draw_text(gui, w->x + 4 + request->x,
                              w->y + TITLE_BAR_H + 4 + request->y,
                              request->text, request->color);
        }
        return 0;
    }
    draw_desktop(gui);
    return 0;
}

static void handle_mouse(gui_context_t *gui, const gui_mouse_event_t *event)
{
    int32_t nx = (int32_t)mouse_x + event->dx;
    int32_t ny = (int32_t)mouse_y + event->dy;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx >= (int32_t)gui->width) nx = (int32_t)gui->width - 1;
    if (ny >= (int32_t)gui->height) ny = (int32_t)gui->height - 1;
    mouse_x = (uint32_t)nx; mouse_y = (uint32_t)ny;

    int left = (event->buttons & 1u) != 0;
    int was_left = (mouse_buttons & 1u) != 0;
    if (left && was_left && dragging >= 0) {
        window_t *w = &windows[dragging];
        int32_t wx = (int32_t)w->x + event->dx;
        int32_t wy = (int32_t)w->y + event->dy;
        w->x = wx < 0 ? 0u : (uint32_t)wx;
        w->y = wy < 30 ? 30u : (uint32_t)wy;
    } else if (left && !was_left) {
        dragging = -1;
        focused_window = -1;
        for (int i = (int)WINDOW_LIMIT - 1; i >= 0; i--) {
            window_t *w = &windows[i];
            if (!w->used || mouse_x < w->x || mouse_x >= w->x + w->width ||
                mouse_y < w->y || mouse_y >= w->y + w->height) continue;
            focused_window = i;
            if (mouse_y < w->y + TITLE_BAR_H) {
                if (mouse_x >= w->x + w->width - 22) {
                    if (w->owner != 0) {
                        gui_event_t close_event = {GUI_EVENT_CLOSE, w->id, 0, 0, 0};
                        (void)sys_gui_post_event(w->owner, &close_event);
                    }
                    w->used = 0;
                    focused_window = -1;
                } else {
                    dragging = i;
                }
            }
            break;
        }
    }
    if (!left) dragging = -1;
    mouse_buttons = event->buttons;

    for (int i = (int)WINDOW_LIMIT - 1; i >= 0; i--) {
        window_t *w = &windows[i];
        if (!w->used || w->owner == 0 || mouse_x < w->x ||
            mouse_x >= w->x + w->width || mouse_y < w->y ||
            mouse_y >= w->y + w->height)
            continue;
        gui_event_t client_event = {GUI_EVENT_MOUSE, w->id,
                                    (int32_t)(mouse_x - w->x),
                                    (int32_t)(mouse_y - w->y), event->buttons};
        (void)sys_gui_post_event(w->owner, &client_event);
        break;
    }
    draw_desktop(gui);
}

int prog_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    gui_context_t gui = {0};
    if (gui_server_open(&gui) != 0) {
        sys_kprint("gui: cannot register or map framebuffer\n");
        return 1;
    }

    mouse_x = gui.width / 2; mouse_y = gui.height / 2;
    windows[0].used = 1; windows[0].id = 1; windows[0].owner = 0;
    windows[0].x = gui.width / 2 - 180; windows[0].y = gui.height / 2 - 120;
    windows[0].width = 360; windows[0].height = 200;
    windows[0].color = 0x002D3548u;
    copy_text(windows[0].title, "WELCOME");
    draw_desktop(&gui);
    sys_kprint("GUI server ready; press ESC to return to shell\n");

    int running = 1;
    int owns_console = sys_getpid() == 1;
    while (running) {
        /* In the background, read the keyboard only while a client window
         * owns focus; otherwise leave input to the shell. */
        int focused_client = focused_window >= 0 &&
                             windows[focused_window].used &&
                             windows[focused_window].owner != 0;
        int key = (owns_console || focused_client) ? gui_poll_key() : -1;
        if (key == 27 && owns_console) { running = 0; continue; }
        if (key >= 0 && focused_client) {
            window_t *focused = &windows[focused_window];
            if (focused->used && focused->owner != 0) {
                gui_event_t key_event = {GUI_EVENT_KEY, focused->id, key, 0, 0};
                (void)sys_gui_post_event(focused->owner, &key_event);
            }
        }
        gui_mouse_event_t mouse;
        if (gui_poll_mouse(&mouse) > 0) handle_mouse(&gui, &mouse);

        gui_request_t request;
        int drained = 0;
        while (drained++ < 8 && sys_gui_receive(&request) > 0)
            if (dispatch_request(&gui, &request)) { running = 0; break; }
        gui_yield();
    }

    gui_server_close(&gui);
    sys_kprint("GUI server closed; press ESC to return to shell\n");
    return 0;
}
