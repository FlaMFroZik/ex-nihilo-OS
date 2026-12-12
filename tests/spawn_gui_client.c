#include <stdint.h>
#include "kernel/syscall.h"
#include "fs/fat16.h"
#include "libc/gui_client.h"
#include "libc/sys/mman.h"

int prog_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    gui_window_id_t id = gui_window_create(80, 90, 300, 190,
                                            "CLIENT API WINDOW");
    if (!id) return 1;
    int fb_fd = sys_kopen("/dev/fb0", FAT16_O_RDWR);
    if (fb_fd < 0) return 2;
    void *forbidden = mmap(0, 4096, PROT_READ | PROT_WRITE,
                           MAP_SHARED, fb_fd, 0);
    sys_kclose(fb_fd);
    if (forbidden != MAP_FAILED) return 3;
    gui_event_t event;
    if (gui_client_poll_event(&event) < 0) return 4;
    if (gui_window_fill(id, 8, 8, 120, 48, 0x004070B0u) < 0) return 5;
    if (gui_window_text(id, 8, 64, "API REQUEST OK", 0x00FFFFFFu) < 0) return 6;
    if (gui_window_close(id) < 0) return 7;
    if (gui_server_request_shutdown() < 0) return 8;
    sys_kprint("GUI client API requests queued\n");
    return 0;
}
