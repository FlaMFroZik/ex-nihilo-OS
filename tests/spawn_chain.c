#include "kernel/syscall.h"

int prog_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    /* These pointers live inside the image that execve replaces. */
    static char name[] = "/HELLO.ELF";
    static char arg[] = "chain-argument";
    char *args[] = {name, arg, 0};
    return sys_execve(name, args, 0);
}
