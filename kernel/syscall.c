#include <stdint.h>
#include "kernel/syscall.h"
#include "kernel/kapi.h"
#include "kernel/exec.h"
#include "kernel/paging.h"
#include "kernel/scheduler.h"
#include "kernel/security.h"
#include "hal/video.h"
#include "hal/kbd.h"
#include "hal/mouse.h"

#define USER_PATH_MAX 256u
#define USER_ARG_MAX  256u
#define USER_PRINT_MAX 4096u
#define USER_IO_MAX   (64u * 1024u)
#define USER_ARGC_MAX 16u

extern void syscall_clear_screen(void);

/* All syscall pointers originate in Ring 3. Validate byte-by-byte up to
 * a hard limit before letting a kernel service consume a NUL-terminated
 * string. Address arithmetic is widened so a pointer near 4 GiB cannot wrap. */
static int user_string_valid(uint32_t addr, uint32_t max_len)
{
    if (addr == 0)
        return 0;
    for (uint32_t i = 0; i < max_len; i++) {
        uint64_t at = (uint64_t)addr + i;
        if (at > 0xFFFFFFFFull ||
            !paging_user_range((uint32_t)at, 1, 0))
            return 0;
        if (((const char *)(uintptr_t)(uint32_t)at)[0] == '\0')
            return 1;
    }
    return 0;
}

/* Validate user argv/envp arrays and every string they point to. Includes
 * the terminating NULL slot, preventing an unterminated vector from making
 * the kernel walk arbitrary memory. NULL vectors are permitted. */
static int user_vector_valid(uint32_t addr)
{
    if (addr == 0)
        return 1;
    for (uint32_t i = 0; i <= USER_ARGC_MAX; i++) {
        uint64_t slot = (uint64_t)addr + i * sizeof(uint32_t);
        if (slot > 0xFFFFFFFFull ||
            !paging_user_range((uint32_t)slot, sizeof(uint32_t), 0))
            return 0;
        uint32_t str = ((const uint32_t *)(uintptr_t)(uint32_t)slot)[0];
        if (str == 0)
            return 1;
        if (i == USER_ARGC_MAX || !user_string_valid(str, USER_ARG_MAX))
            return 0;
    }
    return 0;
}

/* Dispatch runs in Ring 0, but user pointers are not trusted merely because
 * the CPU changed privilege level. Validate U/S and (for output buffers) RW
 * PTE bits before every service dereferences memory. */
int32_t syscall_dispatch(uint32_t nr, uint32_t a1, uint32_t a2,
                         uint32_t a3, uint32_t a4, uint32_t a5)
{
    (void)a4; (void)a5;
    switch (nr) {
    case SYS_KOPEN:
        return user_string_valid(a1, USER_PATH_MAX)
            ? kopen((const char *)a1, (int)a2) : FAT16_ERR_INVAL;
    case SYS_KCLOSE:
        return kclose((int)a1);
    case SYS_KREAD:
        if (a3 > USER_IO_MAX || !paging_user_range(a2, a3, 1))
            return FAT16_ERR_INVAL;
        return kread((int)a1, (void *)a2, a3);
    case SYS_KWRITE:
        if (a3 > USER_IO_MAX || !paging_user_range(a2, a3, 0))
            return FAT16_ERR_INVAL;
        return kwrite((int)a1, (const void *)a2, a3);
    case SYS_KSEEK:
        return kseek((int)a1, a2, (int)a3);
    case SYS_KUNLINK:
        return user_string_valid(a1, USER_PATH_MAX)
            ? kunlink((const char *)a1) : FAT16_ERR_INVAL;
    case SYS_KPRINT:
        if (!user_string_valid(a1, USER_PRINT_MAX))
            return FAT16_ERR_INVAL;
        kprint((const char *)a1);
        return 0;
    case SYS_KEXECVE:
        if (!user_string_valid(a1, USER_PATH_MAX) ||
            !user_vector_valid(a2) || !user_vector_valid(a3))
            return FAT16_ERR_INVAL;
        if (!sched_exec_allowed())
            return -16;             /* -EBUSY while sibling threads exist */
        return kexecve((const char *)a1, (char *const *)a2,
                       (char *const *)a3); /* success does not return */
    case SYS_KSPAWN:
        if (!user_string_valid(a1, USER_PATH_MAX) || !user_vector_valid(a2))
            return FAT16_ERR_INVAL;
        if (!sched_exec_allowed())
            return -16;
        return kspawn((const char *)a1, (char *const *)a2);
    case SYS_KSPAWN_BG:
        if (!user_string_valid(a1, USER_PATH_MAX) || !user_vector_valid(a2))
            return FAT16_ERR_INVAL;
        return kspawn_background((const char *)a1, (char *const *)a2);
    /* The physical allocator is a kernel-internal interface. Exposing raw
     * physical addresses here would let a process free page-table/kernel
     * allocations and would not provide an isolated user mapping. */
    case SYS_KALLOC:
    case SYS_KFREE:
        return -1;                  /* -EPERM */
    case SYS_KCLEAR:
        syscall_clear_screen();
        return 0;
    case SYS_KGETC: {
        /* kbd_getc polls hardware. Keep timer preemption enabled while the
         * shell waits so detached user processes continue to run. */
        int preempt = sched_timer_enabled();
        if (preempt)
            __asm__ volatile ("sti" ::: "memory");
        int c = kbd_getc();
        if (preempt)
            __asm__ volatile ("cli" ::: "memory");
        return c;
    }
    case SYS_KREADDIR:
        if (!user_string_valid(a1, USER_PATH_MAX) ||
            !paging_user_range(a3, sizeof(fat16_dirent_t), 1))
            return FAT16_ERR_INVAL;
        return kreaddir((const char *)a1, a2, (fat16_dirent_t *)a3);
    case SYS_PTHREAD_CREATE: {
        if (sched_current_pid() != 1)
            return -38;             /* process-local thread ownership not yet exposed */
        if (a4 > 1 || !paging_user_range(a3, sizeof(uint32_t), 1))
            return FAT16_ERR_INVAL;
        int tid = sched_create_user(a1, (void *)a2, (int)a4);
        if (tid < 0)
            return tid;
        *(uint32_t *)(uintptr_t)a3 = (uint32_t)tid;
        return 0;
    }
    case SYS_PTHREAD_JOIN:
        if (a2 != 0 && !paging_user_range(a2, sizeof(void *), 1))
            return -14;             /* -EFAULT */
        return sched_join(a1, (void **)a2);
    case SYS_PTHREAD_EXIT:
        return sched_exit_current((void *)a1);
    case SYS_PTHREAD_YIELD:
        sched_yield_current();
        return 0;
    case SYS_PTHREAD_SELF:
        return (int32_t)sched_current_id();
    case SYS_PTHREAD_DETACH:
        return sched_detach(a1);
    case SYS_FORK:
    case SYS_WAITPID:
        return -38;                 /* -ENOSYS: background child status is not exposed */
    case SYS_GETPID:
        return (int32_t)sched_current_pid();
    case SYS_KLOGIN:
        if (!user_string_valid(a1, USER_ARG_MAX) ||
            !user_string_valid(a2, USER_ARG_MAX))
            return FAT16_ERR_INVAL;
        return ksecurity_login((const char *)a1, (const char *)a2);
    case SYS_GETUID:
        return (int32_t)ksecurity_uid();
    case SYS_GETGID:
        return (int32_t)ksecurity_gid();
    case SYS_KCHMOD:
        if (!user_string_valid(a1, USER_PATH_MAX))
            return FAT16_ERR_INVAL;
        return ksecurity_chmod((const char *)a1, a2);
    case SYS_KPASSWD:
        if (!user_string_valid(a1, USER_ARG_MAX) ||
            !user_string_valid(a2, USER_ARG_MAX))
            return FAT16_ERR_INVAL;
        return ksecurity_change_password((const char *)a1,
                                         (const char *)a2);
    case SYS_KCHOWN:
        if (!user_string_valid(a1, USER_PATH_MAX))
            return FAT16_ERR_INVAL;
        return ksecurity_chown((const char *)a1, a2, a3);
    case SYS_GUI_REGISTER:
        return kgui_server_register();
    case SYS_GUI_UNREGISTER:
        return kgui_server_unregister();
    case SYS_KMMAP:
        if (a4 != 1 || a5 != 0)
            return -1;
        return kfb_mmap((int)a1, a2, a3);
    case SYS_KMUNMAP:
        return kfb_munmap((int)a1);
    case SYS_KMOUSE_POLL:
        if (!paging_user_range(a1, sizeof(mouse_event_t), 1))
            return FAT16_ERR_INVAL;
        return mouse_poll_event((mouse_event_t *)a1);
    case SYS_KPOLLKEY:
        return kbd_poll();
    case SYS_KFBINFO:
        if (!paging_user_range(a2, 5u * sizeof(uint32_t), 1))
            return FAT16_ERR_INVAL;
        return kfb_info((int)a1, (uint32_t *)a2);
    case SYS_GUI_POST:
        if (!paging_user_range(a1, sizeof(gui_request_t), 0))
            return FAT16_ERR_INVAL;
        return kgui_post((const gui_request_t *)a1);
    case SYS_GUI_RECEIVE:
        if (!paging_user_range(a1, sizeof(gui_request_t), 1))
            return FAT16_ERR_INVAL;
        return kgui_receive((gui_request_t *)a1);
    case SYS_GUI_POST_EVENT:
        if (!paging_user_range(a2, sizeof(gui_event_t), 0))
            return FAT16_ERR_INVAL;
        return kgui_post_event(a1, (const gui_event_t *)a2);
    case SYS_GUI_POLL_EVENT:
        if (!paging_user_range(a1, sizeof(gui_event_t), 1))
            return FAT16_ERR_INVAL;
        return kgui_poll_event((gui_event_t *)a1);
    default:
        return FAT16_ERR_INVAL;
    }
}
