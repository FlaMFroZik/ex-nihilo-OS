#include "kernel/syscall.h"

int prog_main(int argc, char **argv)
{
    sys_kprint("child:");
    for (int i = 1; i < argc; i++) {
        sys_kprint(" ");
        sys_kprint(argv[i]);
    }
    sys_kprint("\n");
    return 42;
}
