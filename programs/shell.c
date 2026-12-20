#include <stdint.h>
#include "kernel/syscall.h"
#include "fs/fat16.h"

/* ================================================================
 * SHELL.ELF — оболочка с bash-подобным синтаксисом (Ring 3).
 * Поддерживает:
 *   - приглашение user@ex-nihilo:<cwd>$
 *   - кавычки '...' и "...", комментарии #
 *   - разделители команд ;, && и запуск внешней ELF через &
 *   - переменные $? и $PWD
 *   - команды: pwd, ls, cd, cat, echo [-n], clear, help, exit, exec,
 *              uname, whoami, true, false
 * ================================================================ */

#define LINE_MAX 256
#define PATH_MAX 128
#define MAX_ARGS 16

static char cwd[PATH_MAX] = "/";
static char current_user[16] = "root";
static int last_status = 0;
static int redir_fd = -1;

static int str_len(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static void str_copy(char *dst, const char *src, int max)
{
    int i = 0;
    while (i < max - 1 && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void shell_print(const char *s)
{
    if (redir_fd >= 0) {
        int len = str_len(s);
        if (len > 0)
            sys_kwrite(redir_fd, s, (uint32_t)len);
    } else {
        sys_kprint(s);
    }
}

static void put_char(char c)
{
    char buf[2];
    buf[0] = c;
    buf[1] = '\0';
    shell_print(buf);
}

static void print_u32(uint32_t v)
{
    char buf[12];
    int i = 0;
    if (v == 0) {
        shell_print("0");
        return;
    }
    while (v > 0 && i < 11) {
        buf[i++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (i > 0)
        put_char(buf[--i]);
}

static void print_int(int v)
{
    if (v < 0) {
        put_char('-');
        v = -v;
    }
    print_u32((uint32_t)v);
}

static int read_auth_line(char *buf, int max, int echo)
{
    int len = 0;
    for (;;) {
        int c = sys_kgetc();
        if (c == '\r') c = '\n';
        if (c == '\n') {
            buf[len] = '\0';
            sys_kprint("\n");
            return len;
        }
        if (c == '\b' || c == 127) {
            if (len > 0) {
                len--;
                if (echo) sys_kprint("\b \b");
            }
            continue;
        }
        if (c >= 32 && c < 127 && len < max - 1) {
            buf[len++] = (char)c;
            if (echo) {
                char ch[2] = {(char)c, '\0'};
                sys_kprint(ch);
            }
        }
    }
}

static void resolve_path(const char *arg, char *out, int max)
{
    char tmp[PATH_MAX];
    int len = 0;

    if (!arg || !arg[0]) {
        str_copy(out, cwd, max);
        return;
    }

    if (arg[0] == '/') {
        str_copy(tmp, arg, PATH_MAX);
    } else {
        str_copy(tmp, cwd, PATH_MAX);
        len = str_len(tmp);
        if (len > 1 && tmp[len - 1] != '/' && len < PATH_MAX - 1) {
            tmp[len++] = '/';
            tmp[len] = '\0';
        }
        str_copy(tmp + len, arg, PATH_MAX - len);
    }

    char norm[PATH_MAX];
    int nlen = 1;
    norm[0] = '/';
    norm[1] = '\0';

    int i = 0;
    while (tmp[i]) {
        while (tmp[i] == '/')
            i++;
        if (!tmp[i])
            break;
        int start = i;
        while (tmp[i] && tmp[i] != '/')
            i++;
        int clen = i - start;

        if (clen == 1 && tmp[start] == '.')
            continue;
        if (clen == 2 && tmp[start] == '.' && tmp[start + 1] == '.') {
            if (nlen > 1) {
                nlen--;
                while (nlen > 1 && norm[nlen - 1] != '/')
                    nlen--;
                if (nlen > 1)
                    nlen--;
                norm[nlen] = '\0';
            }
            continue;
        }

        if (nlen > 1 && nlen < PATH_MAX - 1)
            norm[nlen++] = '/';
        for (int k = 0; k < clen && nlen < PATH_MAX - 1; k++)
            norm[nlen++] = tmp[start + k];
        norm[nlen] = '\0';
    }

    str_copy(out, norm, max);
}

static int cmd_ls(int argc, char **argv)
{
    const char *target = (argc > 1) ? argv[1] : "";
    char path[PATH_MAX];
    resolve_path(target, path, PATH_MAX);

    fat16_dirent_t ent;
    uint32_t idx = 0;
    int count = 0;

    while (1) {
        int rc = sys_kreaddir(path, idx, &ent);
        if (rc == 0)
            break;
        if (rc < 0) {
            sys_kprint("ls: cannot access directory\n");
            return 1;
        }
        if (ent.attr & FAT16_ATTR_DIRECTORY) {
            shell_print("  <DIR>  ");
            shell_print(ent.name);
            shell_print("\n");
        } else {
            shell_print("  ");
            print_u32(ent.size);
            shell_print("  ");
            shell_print(ent.name);
            shell_print("\n");
        }
        idx++;
        count++;
    }
    if (count == 0)
        shell_print("  (empty)\n");
    return 0;
}

static int cmd_cd(int argc, char **argv)
{
    if (argc < 2 || !argv[1][0]) {
        str_copy(cwd, "/", PATH_MAX);
        return 0;
    }

    char path[PATH_MAX];
    resolve_path(argv[1], path, PATH_MAX);

    fat16_dirent_t ent;
    int rc = sys_kreaddir(path, 0, &ent);
    if (rc < 0) {
        sys_kprint("bash: cd: no such directory\n");
        return 1;
    }
    str_copy(cwd, path, PATH_MAX);
    return 0;
}

static int cmd_cat(int argc, char **argv)
{
    if (argc < 2) {
        sys_kprint("usage: cat <file>...\n");
        return 1;
    }

    int status = 0;
    for (int i = 1; i < argc; i++) {
        char path[PATH_MAX];
        resolve_path(argv[i], path, PATH_MAX);

        int fd = sys_kopen(path, 0);
        if (fd < 0) {
            sys_kprint("cat: ");
            sys_kprint(argv[i]);
            sys_kprint(": No such file\n");
            status = 1;
            continue;
        }

        char buf[129];
        int total = 0;
        while (1) {
            int n = sys_kread(fd, buf, 128);
            if (n <= 0)
                break;
            buf[n] = '\0';
            shell_print(buf);
            total += n;
        }
        sys_kclose(fd);
        if (total > 0)
            shell_print("\n");
    }
    return status;
}

static int cmd_echo(int argc, char **argv)
{
    int i = 1;
    int newline = 1;
    if (i < argc && str_eq(argv[i], "-n")) {
        newline = 0;
        i++;
    }
    for (; i < argc; i++) {
        if (str_eq(argv[i], "$?")) {
            print_int(last_status);
        } else if (str_eq(argv[i], "$PWD")) {
            shell_print(cwd);
        } else {
            shell_print(argv[i]);
        }
        if (i + 1 < argc)
            put_char(' ');
    }
    if (newline)
        put_char('\n');
    return 0;
}

static int cmd_rm(int argc, char **argv)
{
    if (argc < 2) {
        sys_kprint("usage: rm <file|dir>...\n");
        return 1;
    }

    int status = 0;
    for (int i = 1; i < argc; i++) {
        if (str_eq(argv[i], "-r") || str_eq(argv[i], "-rf") || str_eq(argv[i], "-f"))
            continue;
        char path[PATH_MAX];
        resolve_path(argv[i], path, PATH_MAX);
        if (sys_kunlink(path) < 0) {
            sys_kprint("rm: cannot remove '");
            sys_kprint(argv[i]);
            sys_kprint("'\n");
            status = 1;
        }
    }
    return status;
}

static int login_prompt(void)
{
    char name[32];
    char password[64];
    for (;;) {
        sys_kprint("login: ");
        read_auth_line(name, sizeof(name), 1);
        sys_kprint("Password: ");
        read_auth_line(password, sizeof(password), 0);
        int rc = sys_klogin(name, password);
        for (unsigned int i = 0; i < sizeof(password); i++) password[i] = 0;
        if (rc >= 0) {
            str_copy(current_user, name, sizeof(current_user));
            sys_kprint("Welcome, ");
            sys_kprint(current_user);
            sys_kprint("\n");
            int fd = sys_kopen("/etc/MOTD.TXT", FAT16_O_RDONLY);
            if (fd >= 0) {
                char buf[128];
                int n;
                while ((n = sys_kread(fd, buf, sizeof(buf) - 1)) > 0) {
                    buf[n] = '\0';
                    sys_kprint(buf);
                }
                sys_kclose(fd);
            }
            return 0;
        }
        sys_kprint("Login incorrect.\n");
    }
}

static int parse_u32_arg(const char *s, uint32_t *value)
{
    uint32_t n = 0;
    if (!s[0]) return 0;
    for (int i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        uint32_t digit = (uint32_t)(s[i] - '0');
        if (n > (0xFFFFFFFFu - digit) / 10u) return 0;
        n = n * 10u + digit;
    }
    *value = n;
    return 1;
}

static int cmd_chown(int argc, char **argv)
{
    uint32_t uid, gid;
    if (argc != 4 || !parse_u32_arg(argv[1], &uid) ||
        !parse_u32_arg(argv[2], &gid)) {
        sys_kprint("usage: chown <uid> <gid> <path>\n");
        return 1;
    }
    char path[PATH_MAX];
    resolve_path(argv[3], path, PATH_MAX);
    if (sys_kchown(path, uid, gid) < 0) {
        sys_kprint("chown: root required, known uid/gid and existing path required\n");
        return 1;
    }
    return 0;
}

static int cmd_passwd(int argc)
{
    if (argc != 1) {
        sys_kprint("usage: passwd\n");
        return 1;
    }
    char old_password[64], new_password[64];
    sys_kprint("Current password: ");
    read_auth_line(old_password, sizeof(old_password), 0);
    sys_kprint("New password: ");
    read_auth_line(new_password, sizeof(new_password), 0);
    int rc = sys_kpasswd(old_password, new_password);
    for (unsigned int i = 0; i < sizeof(old_password); i++) old_password[i] = 0;
    for (unsigned int i = 0; i < sizeof(new_password); i++) new_password[i] = 0;
    if (rc < 0) {
        sys_kprint("passwd: authentication failed or update error\n");
        return 1;
    }
    sys_kprint("Password changed.\n");
    return 0;
}

static int cmd_chmod(int argc, char **argv)
{
    if (argc != 3) {
        sys_kprint("usage: chmod <octal-mode> <path>\n");
        return 1;
    }
    uint32_t mode = 0;
    if (!argv[1][0]) return 1;
    for (int i = 0; argv[1][i]; i++) {
        if (argv[1][i] < '0' || argv[1][i] > '7') {
            sys_kprint("chmod: mode must use octal digits (000-777)\n");
            return 1;
        }
        mode = mode * 8u + (uint32_t)(argv[1][i] - '0');
        if (mode > 0777u) {
            sys_kprint("chmod: mode out of range\n");
            return 1;
        }
    }
    char path[PATH_MAX];
    resolve_path(argv[2], path, PATH_MAX);
    int rc = sys_kchmod(path, mode);
    if (rc < 0) {
        sys_kprint("chmod: permission denied or path not found\n");
        return 1;
    }
    return 0;
}

static int cmd_help(void)
{
    sys_kprint("GNU bash-like shell for ex-nihilo-OS\n");
    sys_kprint("Commands:\n");
    sys_kprint("  pwd             print working directory\n");
    sys_kprint("  ls [dir]        list directory contents\n");
    sys_kprint("  cd [dir]        change directory\n");
    sys_kprint("  cat <file>...   print file contents\n");
    sys_kprint("  rm <path>...    remove files or directories\n");
    sys_kprint("  chmod <mode> <path> change permissions (root/owner)\n");
    sys_kprint("  passwd          change current account password\n");
    sys_kprint("  chown <uid> <gid> <path> change owner/group (root only)\n");
    sys_kprint("  login           switch account\n");
    sys_kprint("  echo [-n] ...   display a line of text ($?, $PWD)\n");
    sys_kprint("  clear           clear the terminal screen\n");
    sys_kprint("  uname           print system name\n");
    sys_kprint("  whoami          print effective user\n");
    sys_kprint("  true / false    return 0 / 1\n");
    sys_kprint("  help            show this help\n");
    sys_kprint("  exit            exit the shell\n");
    sys_kprint("  exec <program> [args] replace shell with ELF\n");
    sys_kprint("  <program> [args]  run ELF in current directory (.ELF optional)\n");
    sys_kprint("  <program> [args] &  launch an isolated background process\n");
    sys_kprint("Syntax: quotes '...' \"...\", comments #, operators ;, &&, &\n");
    return 0;
}

/* FAT16 lookup is case-insensitive. Search the current directory, first by
 * the exact name and then with .ELF appended when no extension was given. */
static int find_executable(const char *name, char *path)
{
    resolve_path(name, path, PATH_MAX);
    int fd = sys_kopen(path, FAT16_O_RDONLY);
    if (fd < 0) {
        int len = str_len(path), has_dot = 0;
        for (int i = len - 1; i >= 0 && path[i] != '/'; i--)
            if (path[i] == '.') has_dot = 1;
        if (!has_dot && len + 4 < PATH_MAX) {
            str_copy(path + len, ".ELF", PATH_MAX - len);
            fd = sys_kopen(path, FAT16_O_RDONLY);
        }
    }
    if (fd < 0)
        return 0;
    sys_kclose(fd);
    return 1;
}

static int cmd_exec(int argc, char **argv)
{
    if (argc < 2) {
        sys_kprint("usage: exec <program> [args]...\n");
        return 2;
    }
    if (redir_fd >= 0) {
        sys_kprint("bash: redirection for exec is not supported\n");
        return 1;
    }

    char path[PATH_MAX];
    if (!find_executable(argv[1], path)) {
        sys_kprint("exec: "); sys_kprint(argv[1]);
        sys_kprint(": command not found\n");
        return 127;
    }

    /* Successful SYS_KEXECVE replaces this shell image and never returns. */
    int rc = sys_execve(path, &argv[1], 0);
    if (rc == -8)
        sys_kprint("exec: invalid or unsupported ELF executable\n");
    else if (rc == -27)
        sys_kprint("exec: executable exceeds 64 KiB\n");
    else
        sys_kprint("exec: could not execute program\n");
    return 126;
}

static int run_external(char **argv, int background)
{
    char path[PATH_MAX];
    if (!find_executable(argv[0], path)) {
        sys_kprint("bash: "); sys_kprint(argv[0]);
        sys_kprint(": command not found\n");
        return 127;
    }
    if (redir_fd >= 0) {
        sys_kprint("bash: redirection for external programs is not supported\n");
        return 1;
    }
    int rc = background ? sys_spawn_background(path, argv)
                        : sys_spawn(path, argv);
    if (rc < 0) {
        sys_kprint("bash: "); sys_kprint(argv[0]);
        if (rc == -8) sys_kprint(": invalid or unsupported ELF executable\n");
        else if (rc == -27) sys_kprint(": executable exceeds 64 KiB\n");
        else sys_kprint(": could not execute\n");
        return 126;
    }
    if (background) {
        sys_kprint("[background pid ");
        print_u32((uint32_t)rc);
        sys_kprint("]\n");
        return 0;
    }
    return rc;
}

static int is_builtin(const char *cmd)
{
    const char *names[] = {"help", "pwd", "ls", "cd", "cat", "rm", "rmdir",
                           "echo", "clear", "uname", "whoami", "true",
                           "false", "exit", "exec", "login", "chmod", "passwd",
                           "chown", 0};
    for (int i = 0; names[i]; i++)
        if (str_eq(cmd, names[i])) return 1;
    return 0;
}

static int run_command(int argc, char **argv, int *should_exit,
                       int background)
{
    if (argc == 0)
        return last_status;
    if (background && is_builtin(argv[0])) {
        sys_kprint("bash: background execution requires an external ELF program\n");
        return 2;
    }

    const char *cmd = argv[0];
    if (str_eq(cmd, "help"))
        return cmd_help();
    if (str_eq(cmd, "pwd")) {
        shell_print(cwd);
        put_char('\n');
        return 0;
    }
    if (str_eq(cmd, "ls"))
        return cmd_ls(argc, argv);
    if (str_eq(cmd, "cd"))
        return cmd_cd(argc, argv);
    if (str_eq(cmd, "cat"))
        return cmd_cat(argc, argv);
    if (str_eq(cmd, "rm") || str_eq(cmd, "rmdir"))
        return cmd_rm(argc, argv);
    if (str_eq(cmd, "echo"))
        return cmd_echo(argc, argv);
    if (str_eq(cmd, "clear")) {
        sys_kclear();
        return 0;
    }
    if (str_eq(cmd, "uname")) {
        shell_print("ex-nihilo-OS\n");
        return 0;
    }
    if (str_eq(cmd, "whoami")) {
        shell_print(current_user);
        shell_print("\n");
        return 0;
    }
    if (str_eq(cmd, "login"))
        return login_prompt();
    if (str_eq(cmd, "chmod"))
        return cmd_chmod(argc, argv);
    if (str_eq(cmd, "passwd"))
        return cmd_passwd(argc);
    if (str_eq(cmd, "chown"))
        return cmd_chown(argc, argv);
    if (str_eq(cmd, "true"))
        return 0;
    if (str_eq(cmd, "false"))
        return 1;
    if (str_eq(cmd, "exit")) {
        *should_exit = 1;
        return 0;
    }
    if (str_eq(cmd, "exec"))
        return cmd_exec(argc, argv);

    return run_external(argv, background);
}

static void eval_line(char *line, int *should_exit)
{
    char *p = line;
    int run_next = 1;

    while (*p && !*should_exit) {
        char *argv[MAX_ARGS];
        int argc = 0;
        int sep = 0; /* 0=end, 1=';', 2='&&', 3='&' */

        while (*p) {
            while (*p == ' ' || *p == '\t')
                p++;
            if (!*p || *p == '#') {
                *p = '\0';
                break;
            }
            if (*p == ';') {
                p++;
                sep = 1;
                break;
            }
            if (p[0] == '&' && p[1] == '&') {
                p += 2;
                sep = 2;
                break;
            }
            if (*p == '&') {
                p++;
                sep = 3;
                break;
            }

            if (argc >= MAX_ARGS - 1)
                break;

            char *arg = p;
            char *dst = p;
            while (*p) {
                if (*p == '\'' || *p == '"') {
                    char q = *p++;
                    while (*p && *p != q)
                        *dst++ = *p++;
                    if (*p == q)
                        p++;
                } else if (*p == ' ' || *p == '\t' || *p == ';' ||
                           *p == '#' || *p == '&') {
                    break;
                } else {
                    *dst++ = *p++;
                }
            }
            if (*p == ';') {
                *dst = '\0';
                p++;
                sep = 1;
                argv[argc++] = arg;
                break;
            }
            if (p[0] == '&' && p[1] == '&') {
                *dst = '\0';
                p += 2;
                sep = 2;
                argv[argc++] = arg;
                break;
            }
            if (*p == '&') {
                *dst = '\0';
                p++;
                sep = 3;
                argv[argc++] = arg;
                break;
            }
            if (*p == '#') {
                *dst = '\0';
                *p = '\0';
                argv[argc++] = arg;
                break;
            }
            if (*p)
                p++;
            *dst = '\0';
            argv[argc++] = arg;
        }

        argv[argc] = 0;

        /* Обработка перенаправления > и >> */
        const char *redir_file = 0;
        int redir_append = 0;
        int clean_argc = 0;
        for (int i = 0; i < argc; i++) {
            if (str_eq(argv[i], ">") && i + 1 < argc) {
                redir_file = argv[++i];
                redir_append = 0;
            } else if (str_eq(argv[i], ">>") && i + 1 < argc) {
                redir_file = argv[++i];
                redir_append = 1;
            } else {
                argv[clean_argc++] = argv[i];
            }
        }
        argv[clean_argc] = 0;

        if (run_next && clean_argc > 0) {
            if (redir_file) {
                if (str_eq(argv[0], "exec")) {
                    sys_kprint("bash: redirection for exec is not supported\n");
                    last_status = 1;
                    goto next_cmd;
                }
                if (!is_builtin(argv[0])) {
                    sys_kprint("bash: redirection for external programs is not supported\n");
                    last_status = 1;
                    goto next_cmd;
                }
                char rpath[PATH_MAX];
                resolve_path(redir_file, rpath, PATH_MAX);
                int flags = FAT16_O_WRONLY | FAT16_O_CREAT |
                            (redir_append ? FAT16_O_APPEND : FAT16_O_TRUNC);
                redir_fd = sys_kopen(rpath, flags);
                if (redir_fd < 0) {
                    sys_kprint("bash: cannot open output file\n");
                    last_status = 1;
                    redir_fd = -1;
                    goto next_cmd;
                }
            }
            last_status = run_command(clean_argc, argv, should_exit,
                                      sep == 3);
            if (redir_fd >= 0) {
                sys_kclose(redir_fd);
                redir_fd = -1;
            }
        }
next_cmd:

        if (sep == 2)
            run_next = (last_status == 0);
        else
            run_next = 1;
    }
}

static int read_line(char *buf, int max)
{
    int len = 0;
    for (;;) {
        int c = sys_kgetc();
        if (c == '\n') {
            put_char('\n');
            buf[len] = '\0';
            return len;
        }
        if (c == '\b') {
            if (len > 0) {
                len--;
                sys_kprint("\b \b");
            }
            continue;
        }
        if (c >= 32 && c < 127 && len < max - 1) {
            buf[len++] = (char)c;
            put_char((char)c);
        }
    }
}

int prog_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    sys_kclear();
    sys_kprint("ex-nihilo-OS shell (type 'help' for commands)\n");
    login_prompt();

    char line[LINE_MAX];
    int should_exit = 0;
    while (!should_exit) {
        sys_kprint(current_user);
        sys_kprint("@ex-nihilo:");
        sys_kprint(cwd);
        sys_kprint("$ ");

        read_line(line, LINE_MAX);
        eval_line(line, &should_exit);
    }

    return 0;
}
