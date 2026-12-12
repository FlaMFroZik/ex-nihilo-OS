#ifndef LIBC_GUI_H
#define LIBC_GUI_H

#include <stdint.h>
#include "fs/fat16.h"
#include "kernel/syscall.h"
#include "libc/sys/mman.h"

typedef struct {
    uint32_t width, height, pitch, bpp, size;
    volatile uint8_t *pixels;
    int fd;
} gui_context_t;

typedef struct {
    int32_t dx, dy;
    uint32_t buttons;
} gui_mouse_event_t;

/* Server lifecycle. Only the registered GUI server may mmap /dev/fb0. */
static inline int gui_server_open(gui_context_t *gui)
{
    if (!gui || sys_gui_server_register() < 0) return -1;
    gui->fd = sys_kopen("/dev/fb0", FAT16_O_RDWR);
    if (gui->fd < 0) { sys_gui_server_unregister(); return -1; }
    uint32_t info[5];
    if (sys_kfbinfo(gui->fd, info) < 0) {
        sys_kclose(gui->fd); sys_gui_server_unregister(); return -1;
    }
    gui->width = info[0]; gui->height = info[1]; gui->pitch = info[2];
    gui->bpp = info[3]; gui->size = info[4];
    gui->pixels = mmap(0, gui->size, PROT_READ | PROT_WRITE,
                       MAP_SHARED, gui->fd, 0);
    if (gui->pixels == MAP_FAILED) {
        sys_kclose(gui->fd); sys_gui_server_unregister(); return -1;
    }
    return 0;
}

static inline void gui_server_close(gui_context_t *gui)
{
    if (!gui) return;
    if (gui->pixels && gui->pixels != MAP_FAILED)
        (void)munmap((void *)gui->pixels, gui->size);
    if (gui->fd >= 0) (void)sys_kclose(gui->fd);
    (void)sys_gui_server_unregister();
    gui->pixels = 0; gui->fd = -1;
}

static inline uint32_t gui_rgb(uint8_t r, uint8_t g, uint8_t b)
{ return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b; }

static inline void gui_pixel(gui_context_t *gui, uint32_t x, uint32_t y,
                             uint32_t rgb)
{
    if (!gui || !gui->pixels || x >= gui->width || y >= gui->height) return;
    volatile uint8_t *p = gui->pixels + y * gui->pitch + x * (gui->bpp / 8u);
    if (gui->bpp == 32) {
        volatile uint32_t *pixel = (volatile uint32_t *)p;
        uint32_t value = rgb & 0x00FFFFFFu;
        if (*pixel != value) *pixel = value;
    } else if (gui->bpp == 24) {
        uint8_t b = (uint8_t)rgb, g = (uint8_t)(rgb >> 8);
        uint8_t r = (uint8_t)(rgb >> 16);
        if (p[0] != b || p[1] != g || p[2] != r) {
            p[0] = b; p[1] = g; p[2] = r;
        }
    } else if (gui->bpp == 16) {
        uint16_t value = (uint16_t)((((rgb >> 19) & 31u) << 11) |
                                    (((rgb >> 10) & 63u) << 5) |
                                    ((rgb >> 3) & 31u));
        volatile uint16_t *pixel = (volatile uint16_t *)p;
        if (*pixel != value) *pixel = value;
    }
}

static inline void gui_fill_rect(gui_context_t *gui, uint32_t x, uint32_t y,
                                 uint32_t w, uint32_t h, uint32_t rgb)
{
    if (!gui || x >= gui->width || y >= gui->height) return;
    if (w > gui->width - x) w = gui->width - x;
    if (h > gui->height - y) h = gui->height - y;
    for (uint32_t row = 0; row < h; row++)
        for (uint32_t col = 0; col < w; col++)
            gui_pixel(gui, x + col, y + row, rgb);
}

/* A compact 5x7 uppercase ASCII font, adequate for labels in the first GUI. */
static inline void gui_glyph_rows(char c, uint8_t rows[7])
{
    static const uint8_t font[36][7] = {
        {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30},
        {14,17,16,16,16,17,14}, {30,17,17,17,17,17,30},
        {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
        {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17},
        {14,4,4,4,4,4,14}, {7,2,2,2,18,18,12},
        {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
        {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17},
        {14,17,17,17,17,17,14}, {30,17,17,30,16,16,16},
        {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
        {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4},
        {17,17,17,17,17,17,14}, {17,17,17,17,17,10,4},
        {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
        {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
        {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14},
        {14,17,1,2,4,8,31}, {30,1,1,14,1,1,30},
        {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8},
        {14,17,17,14,17,17,14}, {14,17,17,15,1,1,14}
    };
    for (unsigned int i = 0; i < 7; i++) rows[i] = 0;
    unsigned int index;
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') index = (unsigned int)(c - 'A');
    else if (c >= '0' && c <= '9') index = 26u + (unsigned int)(c - '0');
    else return;
    for (unsigned int i = 0; i < 7; i++) rows[i] = font[index][i];
}

static inline void gui_draw_text(gui_context_t *gui, uint32_t x, uint32_t y,
                                 const char *text, uint32_t rgb)
{
    while (*text && x + 5u < gui->width) {
        uint8_t rows[7];
        gui_glyph_rows(*text++, rows);
        for (uint32_t row = 0; row < 7; row++)
            for (uint32_t col = 0; col < 5; col++)
                if (rows[row] & (1u << (4u - col)))
                    gui_pixel(gui, x + col, y + row, rgb);
        x += 6;
    }
}

static inline int gui_poll_mouse(gui_mouse_event_t *event)
{ return sys_kmouse_poll(event); }
static inline int gui_poll_key(void) { return sys_kpollkey(); }
static inline void gui_yield(void) { (void)sys_pthread_yield(); }

#endif
