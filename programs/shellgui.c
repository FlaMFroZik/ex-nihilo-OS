#include <stdint.h>
#include "fs/fat16.h"
#include "kernel/gui.h"
#include "kernel/syscall.h"
#include "libc/gui_client.h"

#define PATH_MAX          128u
#define MAX_ARGS          12u
#define TERM_WIDTH        720u
#define TERM_HEIGHT       480u
#define TERM_LINES        48u
#define TERM_LINE_CHARS   64u
#define TERM_VIEW_LINES   29u
#define TERM_INPUT_MAX    52u
#define TERM_PROMPT       "shellgui> "
#define TERM_PROMPT_LEN   10u
#define TERM_ROW_STEP     14u
#define TERM_BG           0x00101820u
#define TERM_FG           0x00B8E6C1u

static gui_window_id_t window_id;
static char cwd[PATH_MAX] = "/";
static char lines[TERM_LINES][TERM_LINE_CHARS];
static uint32_t line_count;
static char input[TERM_INPUT_MAX + 1u];
static uint32_t input_length;
static int last_status;

static uint32_t text_length(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static void text_copy(char *dst, const char *src, uint32_t capacity)
{
    uint32_t i = 0;
    if (capacity == 0) return;
    while (i + 1 < capacity && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static int is_space(char c)
{
    return c == ' ' || c == '\t';
}

static int text_equal(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == *b;
}

static void clear_lines(void)
{
    for (uint32_t i = 0; i < TERM_LINES; i++)
        lines[i][0] = '\0';
    line_count = 1;
}

static void next_line(void)
{
    if (line_count < TERM_LINES) {
        lines[line_count++][0] = '\0';
        return;
    }
    for (uint32_t i = 1; i < TERM_LINES; i++) {
        uint32_t j = 0;
        while (j + 1 < TERM_LINE_CHARS && lines[i][j]) {
            lines[i - 1][j] = lines[i][j];
            j++;
        }
        lines[i - 1][j] = '\0';
    }
    lines[TERM_LINES - 1][0] = '\0';
}

static void append_char(char c)
{
    if (c == '\r') return;
    if (c == '\n') {
        next_line();
        return;
    }
    if (c == '\t') {
        append_char(' ');
        append_char(' ');
        append_char(' ');
        append_char(' ');
        return;
    }
    if ((uint8_t)c < 32u || (uint8_t)c > 126u)
        c = '.';

    char *line = lines[line_count - 1];
    uint32_t n = text_length(line);
    if (n + 1 >= TERM_LINE_CHARS) {
        next_line();
        line = lines[line_count - 1];
        n = 0;
    }
    line[n] = c;
    line[n + 1] = '\0';
}

static void append_text(const char *s)
{
    while (*s) append_char(*s++);
}

static void append_u32(uint32_t value)
{
    char digits[11];
    uint32_t n = 0;
    if (value == 0) {
        append_char('0');
        return;
    }
    while (value != 0 && n < sizeof(digits)) {
        digits[n++] = (char)('0' + value % 10u);
        value /= 10u;
    }
    while (n > 0) append_char(digits[--n]);
}

static void append_line(const char *s)
{
    append_text(s);
    next_line();
}

static uint32_t first_visible_line(void)
{
    return line_count > TERM_VIEW_LINES ? line_count - TERM_VIEW_LINES : 0;
}

static void redraw_all(void)
{
    (void)gui_window_fill(window_id, 4, 4, TERM_WIDTH - 8,
                          TERM_HEIGHT - 28, TERM_BG);
    uint32_t first = first_visible_line();
    uint32_t visible = line_count - first;
    for (uint32_t row = 0; row < visible; row++)
        (void)gui_window_text(window_id, 8, 6 + row * TERM_ROW_STEP,
                              lines[first + row], TERM_FG);
}

static void redraw_input_line(void)
{
    uint32_t first = first_visible_line();
    uint32_t row = line_count - 1 - first;
    uint32_t y = 6 + row * TERM_ROW_STEP;
    (void)gui_window_fill(window_id, 6, y, TERM_WIDTH - 16, 12, TERM_BG);
    (void)gui_window_text(window_id, 8, y, lines[line_count - 1], TERM_FG);
}

static void set_prompt(void)
{
    input_length = 0;
    input[0] = '\0';
    append_text(TERM_PROMPT);
}

/* Resolve relative paths against the GUI shell's own current directory. */
static void resolve_path(const char *arg, char *out, uint32_t capacity)
{
    char tmp[PATH_MAX];
    uint32_t len = 0;

    if (arg == 0 || arg[0] == '\0') {
        text_copy(out, cwd, capacity);
        return;
    }

    if (arg[0] == '/') {
        text_copy(tmp, arg, sizeof(tmp));
    } else {
        text_copy(tmp, cwd, sizeof(tmp));
        len = text_length(tmp);
        if (len > 1 && tmp[len - 1] != '/' && len < sizeof(tmp) - 1) {
            tmp[len++] = '/';
            tmp[len] = '\0';
        }
        text_copy(tmp + len, arg, sizeof(tmp) - len);
    }

    char normalized[PATH_MAX];
    uint32_t used = 1;
    normalized[0] = '/';
    normalized[1] = '\0';
    uint32_t i = 0;
    while (tmp[i]) {
        while (tmp[i] == '/') i++;
        if (!tmp[i]) break;
        uint32_t start = i;
        while (tmp[i] && tmp[i] != '/') i++;
        uint32_t component_len = i - start;

        if (component_len == 1 && tmp[start] == '.')
            continue;
        if (component_len == 2 && tmp[start] == '.' && tmp[start + 1] == '.') {
            if (used > 1) {
                used--;
                while (used > 1 && normalized[used - 1] != '/') used--;
                if (used > 1) used--;
                normalized[used] = '\0';
            }
            continue;
        }

        if (used > 1 && used < sizeof(normalized) - 1)
            normalized[used++] = '/';
        for (uint32_t k = 0; k < component_len && used < sizeof(normalized) - 1; k++)
            normalized[used++] = tmp[start + k];
        normalized[used] = '\0';
    }
    text_copy(out, normalized, capacity);
}

static int parse_words(char *command, char *argv[], int capacity)
{
    char *readp = command;
    char *writep = command;
    int argc = 0;

    while (*readp && argc < capacity - 1) {
        while (is_space(*readp)) readp++;
        if (!*readp || *readp == '#') break;

        argv[argc++] = writep;
        char quote = '\0';
        while (*readp) {
            if (quote != '\0') {
                if (*readp == quote) {
                    quote = '\0';
                    readp++;
                } else {
                    *writep++ = *readp++;
                }
            } else if (*readp == '\'' || *readp == '"') {
                quote = *readp++;
            } else if (is_space(*readp)) {
                break;
            } else {
                *writep++ = *readp++;
            }
        }
        if (*readp) readp++;
        *writep++ = '\0';
    }
    argv[argc] = 0;
    return argc;
}

/* Find an ELF by exact name first, then by appending .ELF if needed. */
static int find_executable(const char *name, char *path)
{
    resolve_path(name, path, PATH_MAX);
    int fd = sys_kopen(path, FAT16_O_RDONLY);
    if (fd < 0) {
        int len = (int)text_length(path);
        int has_extension = 0;
        for (int i = len - 1; i >= 0 && path[i] != '/'; i--)
            if (path[i] == '.') has_extension = 1;
        if (!has_extension && len + 4 < (int)PATH_MAX) {
            text_copy(path + len, ".ELF", PATH_MAX - (uint32_t)len);
            fd = sys_kopen(path, FAT16_O_RDONLY);
        }
    }
    if (fd < 0) return 0;
    (void)sys_kclose(fd);
    return 1;
}

static int command_pwd(void)
{
    append_line(cwd);
    return 0;
}

static int command_cd(int argc, char **argv)
{
    if (argc < 2) {
        text_copy(cwd, "/", sizeof(cwd));
        return 0;
    }

    char path[PATH_MAX];
    fat16_dirent_t entry;
    resolve_path(argv[1], path, sizeof(path));
    if (sys_kreaddir(path, 0, &entry) < 0) {
        append_line("cd: no such directory");
        return 1;
    }
    text_copy(cwd, path, sizeof(cwd));
    return 0;
}

static int command_ls(int argc, char **argv)
{
    char path[PATH_MAX];
    resolve_path(argc > 1 ? argv[1] : "", path, sizeof(path));
    uint32_t index = 0;
    int count = 0;
    fat16_dirent_t entry;

    while (index < 128) {
        int rc = sys_kreaddir(path, index, &entry);
        if (rc == 0) break;
        if (rc < 0) {
            append_line("ls: cannot read directory");
            return 1;
        }
        append_text(entry.name);
        if (entry.attr & FAT16_ATTR_DIRECTORY) append_char('/');
        else {
            append_text("  ");
            append_u32(entry.size);
            append_text(" bytes");
        }
        next_line();
        count++;
        index++;
    }
    if (count == 0) append_line("(empty)");
    return 0;
}

static int command_cat(int argc, char **argv)
{
    if (argc < 2) {
        append_line("usage: cat <file>...");
        return 1;
    }

    int status = 0;
    for (int arg = 1; arg < argc; arg++) {
        char path[PATH_MAX];
        resolve_path(argv[arg], path, sizeof(path));
        int fd = sys_kopen(path, FAT16_O_RDONLY);
        if (fd < 0) {
            append_text("cat: cannot open ");
            append_line(argv[arg]);
            status = 1;
            continue;
        }

        char buffer[64];
        int total = 0;
        int read_error = 0;
        for (;;) {
            int n = sys_kread(fd, buffer, sizeof(buffer));
            if (n < 0) {
                read_error = 1;
                break;
            }
            if (n == 0) break;
            total += n;
            for (int i = 0; i < n; i++) append_char(buffer[i]);
        }
        (void)sys_kclose(fd);
        if (read_error) {
            append_line("cat: read error");
            status = 1;
        } else if (total == 0) {
            append_line("(empty)");
        } else if (lines[line_count - 1][0] != '\0') {
            next_line();
        }
    }
    return status;
}

static int command_echo(int argc, char **argv)
{
    int first = 1;
    int newline = 1;
    if (argc > 1 && text_equal(argv[1], "-n")) {
        first++;
        newline = 0;
    }
    for (int i = first; i < argc; i++) {
        if (i > first) append_char(' ');
        if (text_equal(argv[i], "$?")) append_u32((uint32_t)last_status);
        else if (text_equal(argv[i], "$PWD")) append_text(cwd);
        else append_text(argv[i]);
    }
    if (newline) next_line();
    return 0;
}

static int command_exec(int argc, char **argv)
{
    if (argc < 2) {
        append_line("usage: exec <program> [args]...");
        return 2;
    }

    char path[PATH_MAX];
    if (!find_executable(argv[1], path)) {
        append_text("exec: command not found: ");
        append_line(argv[1]);
        return 127;
    }

    /* On success, kexecve replaces this GUI shell and does not return. */
    int rc = sys_execve(path, &argv[1], 0);
    if (rc == -8) append_line("exec: invalid or unsupported ELF executable");
    else if (rc == -27) append_line("exec: executable exceeds 64 KiB");
    else append_line("exec: could not execute program");
    return 126;
}

static int run_external(char **argv)
{
    char path[PATH_MAX];
    if (!find_executable(argv[0], path)) {
        append_text("shellgui: command not found: ");
        append_line(argv[0]);
        return 127;
    }

    append_line("External program output is sent to the system console.");
    int rc = sys_spawn(path, argv);
    if (rc < 0) {
        if (rc == -8) append_line("shellgui: invalid or unsupported ELF executable");
        else if (rc == -27) append_line("shellgui: executable exceeds 64 KiB");
        else append_line("shellgui: could not execute program");
        return 126;
    }
    append_text("exit status: ");
    append_u32((uint32_t)rc);
    next_line();
    return rc;
}

static int execute_command(char *command, int *keep_running)
{
    char *argv[MAX_ARGS];
    int argc = parse_words(command, argv, MAX_ARGS);
    if (argc == 0) return last_status;

    if (text_equal(argv[0], "help")) {
        append_line("Built-ins: help, clear, pwd, cd, ls, cat, echo");
        append_line("Also: uname, whoami, true, false, exec, exit");
        append_line("Use exec FILE [ARGS] to replace this shell with an ELF.");
        return 0;
    }
    if (text_equal(argv[0], "clear")) {
        clear_lines();
        return 0;
    }
    if (text_equal(argv[0], "pwd")) return command_pwd();
    if (text_equal(argv[0], "cd")) return command_cd(argc, argv);
    if (text_equal(argv[0], "ls")) return command_ls(argc, argv);
    if (text_equal(argv[0], "cat")) return command_cat(argc, argv);
    if (text_equal(argv[0], "echo")) return command_echo(argc, argv);
    if (text_equal(argv[0], "uname")) {
        append_line("ex-nihilo-OS x86");
        return 0;
    }
    if (text_equal(argv[0], "whoami")) {
        append_text("uid ");
        append_u32((uint32_t)sys_getuid());
        next_line();
        return 0;
    }
    if (text_equal(argv[0], "true")) return 0;
    if (text_equal(argv[0], "false")) return 1;
    if (text_equal(argv[0], "exec")) return command_exec(argc, argv);
    if (text_equal(argv[0], "exit") || text_equal(argv[0], "quit")) {
        *keep_running = 0;
        return 0;
    }
    return run_external(argv);
}

static int open_terminal(void)
{
    window_id = gui_window_create(80, 70, TERM_WIDTH, TERM_HEIGHT,
                                  "EX NIHILO SHELL");
    if (window_id != 0) return 0;

    /* Make `exec shellgui` usable without requiring a separate `gui &` step. */
    char server_path[] = "/GUI.ELF";
    char *server_argv[] = {server_path, 0};
    if (sys_spawn_background(server_path, server_argv) < 0)
        return -1;

    for (uint32_t attempt = 0; attempt < 100; attempt++) {
        (void)sys_pthread_yield();
        window_id = gui_window_create(80, 70, TERM_WIDTH, TERM_HEIGHT,
                                      "EX NIHILO SHELL");
        if (window_id != 0) return 0;
    }
    return -1;
}

static void close_terminal(void)
{
    if (window_id != 0)
        (void)gui_window_close(window_id);

    /* The request queue may still contain redraws for the last typed line.
     * Retry a full queue, then let the server drain the close/shutdown pair. */
    int shutdown_queued = 0;
    for (int attempt = 0; attempt < 32; attempt++) {
        int rc = gui_server_request_shutdown();
        if (rc == 0) {
            shutdown_queued = 1;
            break;
        }
        if (rc != -11) /* No registered server or another permanent error. */
            break;
        (void)sys_pthread_yield();
    }
    if (shutdown_queued)
        for (int i = 0; i < 16; i++)
            (void)sys_pthread_yield();
}

int prog_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (open_terminal() < 0) {
        sys_kprint("shellgui: could not start a GUI terminal (try gui & first)\n");
        return 1;
    }

    clear_lines();
    append_line("Ex Nihilo graphical shell");
    append_line("Type help for commands; external output uses the system console.");
    set_prompt();
    redraw_all();
    sys_kprint("shellgui ready; press ESC or type exit to close\n");

    int keep_running = 1;
    while (keep_running) {
        gui_event_t event;
        int rc = gui_client_poll_event(&event);
        if (rc > 0 && event.window_id == window_id) {
            if (event.type == GUI_EVENT_CLOSE) {
                keep_running = 0;
            } else if (event.type == GUI_EVENT_KEY) {
                int key = event.x;
                if (key == 27) {
                    keep_running = 0;
                } else if (key == '\n' || key == '\r') {
                    char command[TERM_INPUT_MAX + 1u];
                    for (uint32_t i = 0; i <= input_length; i++)
                        command[i] = input[i];
                    next_line();
                    last_status = execute_command(command, &keep_running);
                    if (keep_running) {
                        if (lines[line_count - 1][0] != '\0') next_line();
                        set_prompt();
                        redraw_all();
                    }
                } else if (key == '\b' || key == 8 || key == 127) {
                    if (input_length > 0) {
                        input[--input_length] = '\0';
                        char *line = lines[line_count - 1];
                        line[TERM_PROMPT_LEN] = '\0';
                        for (uint32_t i = 0; i < input_length; i++)
                            line[TERM_PROMPT_LEN + i] = input[i];
                        line[TERM_PROMPT_LEN + input_length] = '\0';
                        redraw_input_line();
                    }
                } else if (key >= 32 && key <= 126 &&
                           input_length < TERM_INPUT_MAX &&
                           TERM_PROMPT_LEN + input_length + 1 < TERM_LINE_CHARS) {
                    input[input_length++] = (char)key;
                    input[input_length] = '\0';
                    append_char((char)key);
                    redraw_input_line();
                }
            }
        }
        (void)sys_pthread_yield();
    }

    close_terminal();
    sys_kprint("shellgui closed\n");
    return 0;
}
