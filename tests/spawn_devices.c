#include <stdint.h>
#include "kernel/syscall.h"
#include "fs/fat16.h"

int prog_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    int null_fd = sys_kopen("/dev/null", FAT16_O_RDWR);
    if (null_fd < 0) return 1;
    const char text[] = "abc";
    char scratch;
    if (sys_kwrite(null_fd, text, 3) != 3 ||
        sys_kread(null_fd, &scratch, 1) != 0) {
        sys_kclose(null_fd);
        return 2;
    }
    sys_kclose(null_fd);

    int zero_fd = sys_kopen("/dev/zero", FAT16_O_RDONLY);
    if (zero_fd < 0) return 3;
    uint8_t zeros[8];
    int n = sys_kread(zero_fd, zeros, sizeof(zeros));
    sys_kclose(zero_fd);
    if (n != (int)sizeof(zeros)) return 4;
    for (unsigned int i = 0; i < sizeof(zeros); i++)
        if (zeros[i] != 0) return 5;

    int fb_fd = sys_kopen("/dev/fb0", FAT16_O_RDWR);
    if (fb_fd >= 0) {
        const uint8_t sample[4] = {0x12, 0x34, 0x56, 0x78};
        uint8_t readback[4] = {0};
        if (sys_kwrite(fb_fd, sample, sizeof(sample)) != (int)sizeof(sample) ||
            sys_kseek(fb_fd, 0, 0) != 0 ||
            sys_kread(fb_fd, readback, sizeof(readback)) != (int)sizeof(readback)) {
            sys_kclose(fb_fd);
            return 6;
        }
        for (unsigned int i = 0; i < sizeof(sample); i++)
            if (sample[i] != readback[i]) {
                sys_kclose(fb_fd);
                return 7;
            }
        sys_kclose(fb_fd);
    }

    sys_kprint("devices smoke test passed\n");
    return 0;
}
