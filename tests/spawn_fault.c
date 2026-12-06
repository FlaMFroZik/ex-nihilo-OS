int prog_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    *(volatile int *)0x10000 = 1;
    return 0;
}
