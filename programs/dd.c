#include <stdint.h>
#include "kernel/syscall.h"
#include "fs/fat16.h"

#define DD_BUFSIZE 4096u

static uint8_t buffer[DD_BUFSIZE];

static int starts_with(const char *s, const char *prefix)
{
    while (*prefix) {
        if (*s++ != *prefix++) return 0;
    }
    return 1;
}

static int parse_size(const char *s, uint32_t *out)
{
    if (!s || !*s || !out) return 0;
    uint32_t value = 0;
    while (*s >= '0' && *s <= '9') {
        uint32_t digit = (uint32_t)(*s++ - '0');
        if (value > (0xFFFFFFFFu - digit) / 10u) return 0;
        value = value * 10u + digit;
    }
    uint32_t multiplier = 1;
    if (*s == 'k' || *s == 'K') { multiplier = 1024u; s++; }
    else if (*s == 'm' || *s == 'M') { multiplier = 1024u * 1024u; s++; }
    else if (*s == 'g' || *s == 'G') { multiplier = 1024u * 1024u * 1024u; s++; }
    if (*s || value > 0xFFFFFFFFu / multiplier) return 0;
    *out = value * multiplier;
    return 1;
}

static void print_u32(uint32_t value)
{
    char digits[11];
    unsigned int n = 0;
    do {
        digits[n++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value && n < sizeof(digits));
    while (n) {
        char text[2] = {digits[--n], '\0'};
        sys_kprint(text);
    }
}

static int write_all(int fd, const uint8_t *data, uint32_t size)
{
    uint32_t done = 0;
    while (done < size) {
        int n = sys_kwrite(fd, data + done, size - done);
        if (n <= 0) return -1;
        done += (uint32_t)n;
    }
    return 0;
}

static int skip_input(int fd, uint32_t bytes)
{
    if (bytes == 0) return 0;
    int pos = sys_kseek(fd, bytes, 0);
    if (pos >= 0) return 0;

    while (bytes) {
        uint32_t chunk = bytes > DD_BUFSIZE ? DD_BUFSIZE : bytes;
        int n = sys_kread(fd, buffer, chunk);
        if (n <= 0) return -1;
        bytes -= (uint32_t)n;
    }
    return 0;
}

static void usage(void)
{
    sys_kprint("usage: dd if=INPUT of=OUTPUT [bs=BYTES] [count=BLOCKS] [skip=BLOCKS] [seek=BLOCKS] [conv=notrunc]\n");
    sys_kprint("sizes accept decimal bytes or k/m/g suffixes (binary multiples); maximum bs is 4096\n");
}

int prog_main(int argc, char **argv)
{
    const char *input = 0;
    const char *output = 0;
    uint32_t block_size = 512;
    uint32_t count = 0xFFFFFFFFu;
    uint32_t skip = 0;
    uint32_t seek = 0;
    int count_set = 0;
    int notrunc = 0;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (starts_with(arg, "if=")) input = arg + 3;
        else if (starts_with(arg, "of=")) output = arg + 3;
        else if (starts_with(arg, "bs=")) {
            if (!parse_size(arg + 3, &block_size) || block_size == 0 ||
                block_size > DD_BUFSIZE) {
                sys_kprint("dd: invalid block size\n");
                return 1;
            }
        } else if (starts_with(arg, "count=")) {
            if (!parse_size(arg + 6, &count)) {
                sys_kprint("dd: invalid count\n");
                return 1;
            }
            count_set = 1;
        } else if (starts_with(arg, "skip=")) {
            if (!parse_size(arg + 5, &skip)) {
                sys_kprint("dd: invalid skip\n");
                return 1;
            }
        } else if (starts_with(arg, "seek=")) {
            if (!parse_size(arg + 5, &seek)) {
                sys_kprint("dd: invalid seek\n");
                return 1;
            }
        } else if (starts_with(arg, "conv=")) {
            if (arg[5] && arg[5] == 'n' && arg[6] == 'o' &&
                arg[7] == 't' && arg[8] == 'r' && arg[9] == 'u' &&
                arg[10] == 'n' && arg[11] == 'c' && !arg[12]) {
                notrunc = 1;
            } else {
                sys_kprint("dd: only conv=notrunc is supported\n");
                return 1;
            }
        } else {
            sys_kprint("dd: unknown operand: ");
            sys_kprint(arg);
            sys_kprint("\n");
            usage();
            return 1;
        }
    }

    if (!input || !input[0] || !output || !output[0]) {
        usage();
        return 1;
    }
    if (skip > 0xFFFFFFFFu / block_size || seek > 0xFFFFFFFFu / block_size) {
        sys_kprint("dd: offset overflow\n");
        return 1;
    }

    int in_fd = sys_kopen(input, FAT16_O_RDONLY);
    if (in_fd < 0) {
        sys_kprint("dd: cannot open input: "); sys_kprint(input); sys_kprint("\n");
        return 1;
    }

    int out_flags = notrunc ? (FAT16_O_RDWR | FAT16_O_CREAT)
                            : (FAT16_O_WRONLY | FAT16_O_CREAT | FAT16_O_TRUNC);
    int out_fd = sys_kopen(output, out_flags);
    if (out_fd < 0) {
        sys_kclose(in_fd);
        sys_kprint("dd: cannot open output: "); sys_kprint(output); sys_kprint("\n");
        return 1;
    }

    if (skip_input(in_fd, skip * block_size) != 0 ||
        (seek && sys_kseek(out_fd, seek * block_size, 0) < 0)) {
        sys_kclose(in_fd); sys_kclose(out_fd);
        sys_kprint("dd: seek failed\n");
        return 1;
    }

    uint32_t in_records = 0, out_records = 0, total = 0;
    int failed = 0;
    while (!count_set || in_records < count) {
        int n = sys_kread(in_fd, buffer, block_size);
        if (n < 0) { failed = 1; break; }
        if (n == 0) break;
        in_records++;
        if (write_all(out_fd, buffer, (uint32_t)n) != 0) {
            failed = 1;
            break;
        }
        out_records++;
        total += (uint32_t)n;
        if ((uint32_t)n < block_size) break;
    }

    sys_kclose(in_fd);
    sys_kclose(out_fd);
    if (failed) {
        sys_kprint("dd: I/O error\n");
        return 1;
    }
    sys_kprint("dd: "); print_u32(in_records); sys_kprint(" records in, ");
    print_u32(out_records); sys_kprint(" records out, ");
    print_u32(total); sys_kprint(" bytes copied\n");
    return 0;
}
