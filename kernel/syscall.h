#ifndef SYSCALL_H
#define SYSCALL_H

#include <stdint.h>

/* ================================================================
 * syscall — переход Ring 3 -> Ring 0 и обратно.
 *
 * Как это работает (классика i386, int 0x80):
 *   1. Код Ring 3 кладёт номер syscall'а в EAX, аргументы — в
 *      EBX, ECX, EDX, ESI, EDI и выполняет `int 0x80`.
 *   2. Вектор 0x80 в IDT — interrupt gate с DPL=3 (иначе процессор
 *      не дал бы Ring 3 его дёрнуть: #GP). По прерыванию CPU сам
 *      переключает стек на TSS.ESP0 и сохраняет SS/ESP/EFLAGS/CS/EIP
 *      пользователя — мы оказываемся в Ring 0 (CPL=0).
 *   3. Обработчик (kernel/syscall.asm) сохраняет регистры и зовёт
 *      syscall_dispatch(): тот сначала проверяет каждый указатель по
 *      PTE U/S и RW, затем вызывает функцию ядра, например kopen().
 *   4. Результат кладётся обратно в сохранённый EAX, `iret`
 *      восстанавливает CS/EIP/SS/ESP пользователя — функция ядра
 *      вернулась, и syscall тоже возвращается в Ring 3, ровно в
 *      инструкцию после `int 0x80`.
 *
 * SYS_KEXIT — особый случай: возвращаться в Ring 3 некуда (юзерский
 * код закончился), поэтому обработчик восстанавливает сохранённый
 * стек ядра и enter_usermode() возвращает код завершения.
 * ================================================================ */

#define SYS_KEXIT   0
#define SYS_KOPEN   1
#define SYS_KCLOSE  2
#define SYS_KREAD   3
#define SYS_KWRITE  4
#define SYS_KSEEK   5
#define SYS_KUNLINK 6
#define SYS_KPRINT  7
#define SYS_KALLOC  8   /* reserved; Ring 3 returns -EPERM */
#define SYS_KFREE   9   /* reserved; Ring 3 returns -EPERM */
#define SYS_KEXECVE 10  /* -> kexecve(): при успехе не возвращается */
#define SYS_KCLEAR  11  /* -> video_clear(): очистить экран */
#define SYS_KGETC   12  /* -> kbd_getc(): прочитать символ */
#define SYS_KREADDIR 13 /* -> kreaddir(): прочитать запись каталога */
#define SYS_KSPAWN  14  /* synchronous child, returns its exit status */
#define SYS_PTHREAD_CREATE 15
#define SYS_PTHREAD_JOIN   16
#define SYS_PTHREAD_EXIT   17
#define SYS_PTHREAD_YIELD  18
#define SYS_PTHREAD_SELF   19
#define SYS_PTHREAD_DETACH 20
#define SYS_FORK           21  /* -ENOSYS: process cloning is not implemented */
#define SYS_WAITPID        22  /* -ENOSYS: child status API is not implemented */
#define SYS_GETPID         23
#define SYS_KSPAWN_BG      24 /* isolated async ELF process; returns PID */
#define SYS_KLOGIN         25 /* authenticate current process */
#define SYS_GETUID         26
#define SYS_KCHMOD         27 /* mode stored in /etc/ACL.TXT */
#define SYS_KPASSWD        28 /* change password for current uid */
#define SYS_KCHOWN         29 /* root: change owner/group metadata */
#define SYS_GETGID         30
#define SYS_GUI_REGISTER   31
#define SYS_GUI_UNREGISTER 32
#define SYS_KMMAP          33
#define SYS_KMUNMAP        34
#define SYS_KMOUSE_POLL    35
#define SYS_KPOLLKEY       36
#define SYS_KFBINFO        37
#define SYS_GUI_POST       38
#define SYS_GUI_RECEIVE    39
#define SYS_GUI_POST_EVENT 40
#define SYS_GUI_POLL_EVENT 41
#define SYS_MAX            42

/* --- Сторона Ring 0 (вызывает kmain) --- */

/* Своя GDT (kernel/data DPL=0, user code/data DPL=3, TSS), TSS с
 * ESP0 = стек ядра и IDT с вектором 0x80 (DPL=3). Ставить один раз. */
void syscall_cpu_init(void);

/* Перейти в Ring 3 на entry со стеком user_stack_top (iret строит
 * кадр SS=0x23/CS=0x1B). Вернётся, когда Ring 3 сделает SYS_KEXIT:
 * возвращает его код завершения. Отдельный код — USER_EXIT_PAGEFAULT:
 * Ring 3 обратился к чужой памяти, #PF его убил. */
#define USER_EXIT_PAGEFAULT 240
int enter_usermode(void (*entry)(void), void *user_stack_top);

/* Диспетчер: вызывается из asm-обработчика int 0x80. */
int32_t syscall_dispatch(uint32_t nr, uint32_t a1, uint32_t a2,
                         uint32_t a3, uint32_t a4, uint32_t a5);

/* --- Сторона Ring 3: стабы. Использовать ТОЛЬКО из юзерского кода --- */

static inline int32_t syscall5(uint32_t nr, uint32_t a1, uint32_t a2,
                               uint32_t a3, uint32_t a4, uint32_t a5)
{
    int32_t ret;
    __asm__ volatile ("int $0x80"
                      : "=a"(ret)
                      : "a"(nr), "b"(a1), "c"(a2), "d"(a3), "S"(a4), "D"(a5)
                      : "memory");
    return ret;
}

static inline int32_t sys_kopen(const char *path, int flags)
{ return syscall5(SYS_KOPEN, (uint32_t)path, (uint32_t)flags, 0, 0, 0); }

static inline int32_t sys_kclose(int fd)
{ return syscall5(SYS_KCLOSE, (uint32_t)fd, 0, 0, 0, 0); }

static inline int32_t sys_kread(int fd, void *buf, uint32_t count)
{ return syscall5(SYS_KREAD, (uint32_t)fd, (uint32_t)buf, count, 0, 0); }

static inline int32_t sys_kwrite(int fd, const void *buf, uint32_t count)
{ return syscall5(SYS_KWRITE, (uint32_t)fd, (uint32_t)buf, count, 0, 0); }

static inline int32_t sys_kseek(int fd, uint32_t offset, int whence)
{ return syscall5(SYS_KSEEK, (uint32_t)fd, offset, (uint32_t)whence, 0, 0); }

static inline int32_t sys_kunlink(const char *path)
{ return syscall5(SYS_KUNLINK, (uint32_t)path, 0, 0, 0, 0); }

static inline int32_t sys_kprint(const char *str)
{ return syscall5(SYS_KPRINT, (uint32_t)str, 0, 0, 0, 0); }

static inline int32_t sys_execve(const char *path, char *const argv[],
                                 char *const envp[])
{ return syscall5(SYS_KEXECVE, (uint32_t)path, (uint32_t)argv,
                  (uint32_t)envp, 0, 0); }

static inline int32_t sys_spawn(const char *path, char *const argv[])
{ return syscall5(SYS_KSPAWN, (uint32_t)path, (uint32_t)argv, 0, 0, 0); }
static inline int32_t sys_spawn_background(const char *path,
                                           char *const argv[])
{ return syscall5(SYS_KSPAWN_BG, (uint32_t)path, (uint32_t)argv, 0, 0, 0); }

static inline int32_t sys_pthread_create(uint32_t *id, void *(*start)(void *),
                                         void *arg, int detached)
{ return syscall5(SYS_PTHREAD_CREATE, (uint32_t)start, (uint32_t)arg,
                  (uint32_t)id, (uint32_t)detached, 0); }
static inline int32_t sys_pthread_join(uint32_t id, void **retval)
{ return syscall5(SYS_PTHREAD_JOIN, id, (uint32_t)retval, 0, 0, 0); }
static inline int32_t sys_pthread_exit(void *retval)
{ return syscall5(SYS_PTHREAD_EXIT, (uint32_t)retval, 0, 0, 0, 0); }
static inline int32_t sys_pthread_detach(uint32_t id)
{ return syscall5(SYS_PTHREAD_DETACH, id, 0, 0, 0, 0); }
static inline int32_t sys_pthread_yield(void)
{ return syscall5(SYS_PTHREAD_YIELD, 0, 0, 0, 0, 0); }
static inline int32_t sys_pthread_self(void)
{ return syscall5(SYS_PTHREAD_SELF, 0, 0, 0, 0, 0); }
static inline int32_t sys_fork(void)
{ return syscall5(SYS_FORK, 0, 0, 0, 0, 0); }
static inline int32_t sys_waitpid(int32_t pid, int *status, int options)
{ return syscall5(SYS_WAITPID, (uint32_t)pid, (uint32_t)status,
                  (uint32_t)options, 0, 0); }
static inline int32_t sys_getpid(void)
{ return syscall5(SYS_GETPID, 0, 0, 0, 0, 0); }
static inline int32_t sys_getuid(void)
{ return syscall5(SYS_GETUID, 0, 0, 0, 0, 0); }
static inline int32_t sys_getgid(void)
{ return syscall5(SYS_GETGID, 0, 0, 0, 0, 0); }
static inline int32_t sys_klogin(const char *name, const char *password)
{ return syscall5(SYS_KLOGIN, (uint32_t)name, (uint32_t)password, 0, 0, 0); }
static inline int32_t sys_kchmod(const char *path, uint32_t mode)
{ return syscall5(SYS_KCHMOD, (uint32_t)path, mode, 0, 0, 0); }
static inline int32_t sys_kpasswd(const char *old_password,
                                  const char *new_password)
{ return syscall5(SYS_KPASSWD, (uint32_t)old_password,
                  (uint32_t)new_password, 0, 0, 0); }
static inline int32_t sys_kchown(const char *path, uint32_t uid, uint32_t gid)
{ return syscall5(SYS_KCHOWN, (uint32_t)path, uid, gid, 0, 0); }

static inline int32_t sys_gui_server_register(void)
{ return syscall5(SYS_GUI_REGISTER, 0, 0, 0, 0, 0); }
static inline int32_t sys_gui_server_unregister(void)
{ return syscall5(SYS_GUI_UNREGISTER, 0, 0, 0, 0, 0); }
static inline void *sys_kmmap_fb(int fd, uint32_t length, uint32_t prot)
{
    uint32_t addr = (uint32_t)syscall5(SYS_KMMAP, (uint32_t)fd, length,
                                       prot, 1, 0);
    return addr == 0xFFFFFFFFu ? (void *)-1 : (void *)(uintptr_t)addr;
}
static inline int32_t sys_kmunmap_fb(int fd)
{ return syscall5(SYS_KMUNMAP, (uint32_t)fd, 0, 0, 0, 0); }
static inline int32_t sys_kmouse_poll(void *event)
{ return syscall5(SYS_KMOUSE_POLL, (uint32_t)event, 0, 0, 0, 0); }
static inline int32_t sys_kpollkey(void)
{ return syscall5(SYS_KPOLLKEY, 0, 0, 0, 0, 0); }
static inline int32_t sys_kfbinfo(int fd, void *info)
{ return syscall5(SYS_KFBINFO, (uint32_t)fd, (uint32_t)info, 0, 0, 0); }
static inline int32_t sys_gui_post(const void *request)
{ return syscall5(SYS_GUI_POST, (uint32_t)request, 0, 0, 0, 0); }
static inline int32_t sys_gui_receive(void *request)
{ return syscall5(SYS_GUI_RECEIVE, (uint32_t)request, 0, 0, 0, 0); }
static inline int32_t sys_gui_post_event(uint32_t pid, const void *event)
{ return syscall5(SYS_GUI_POST_EVENT, pid, (uint32_t)event, 0, 0, 0); }
static inline int32_t sys_gui_poll_event(void *event)
{ return syscall5(SYS_GUI_POLL_EVENT, (uint32_t)event, 0, 0, 0, 0); }

static inline void *sys_kalloc(void)
{
    int32_t rc = syscall5(SYS_KALLOC, 0, 0, 0, 0, 0);
    return (rc < 0) ? (void *)0 : (void *)(uintptr_t)(uint32_t)rc;
}

static inline void sys_kfree(void *addr)
{ (void)syscall5(SYS_KFREE, (uint32_t)addr, 0, 0, 0, 0); }

static inline void sys_kclear(void)
{ (void)syscall5(SYS_KCLEAR, 0, 0, 0, 0, 0); }

static inline int32_t sys_kgetc(void)
{ return syscall5(SYS_KGETC, 0, 0, 0, 0, 0); }

static inline int32_t sys_kreaddir(const char *path, uint32_t index, void *out)
{ return syscall5(SYS_KREADDIR, (uint32_t)path, index, (uint32_t)out, 0, 0); }

static inline void sys_kexit(int code)
{
    (void)syscall5(SYS_KEXIT, (uint32_t)code, 0, 0, 0, 0);
    for (;;) { }    /* сюда управление не возвращается */
}

#endif
