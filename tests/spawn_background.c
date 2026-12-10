#include <stdint.h>
#include "kernel/syscall.h"

/* Two instances of this ELF run at the same virtual addresses. If the
 * background-process mappings were shared, their writable BSS would race. */
static volatile uint32_t private_counter;

int prog_main(int argc, char **argv)
{
    if (argc != 2 || argv[1][0] < '0' || argv[1][0] > '9' ||
        sys_getpid() < 2)
        return 2;

    uint32_t tag = (uint32_t)(argv[1][0] - '0');
    private_counter = tag;
    for (uint32_t i = 0; i < 3000000u; ++i) {
        private_counter = tag;
        if (private_counter != tag)
            return 3;
    }

    sys_kprint("isolated background process ");
    sys_kprint(argv[1]);
    sys_kprint(" completed\n");
    return 0;
}
