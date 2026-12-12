#include <stdint.h>
#include "fs/fat16.h"
#include "kernel/gui.h"
#include "kernel/syscall.h"
#include "libc/gui_client.h"

#define TERM_WIDTH       720u
#define TERM_HEIGHT      480u
#define TERM_LINES       40u
#define TERM_LINE_CHARS  64u
#define TERM_VIEW_LINES  29u
#define TERM_INPUT_MAX   60u
#define TERM_ROW_STEP    14u
#define TERM_PROMPT      "exnihilo> "
#define TERM_PROMPT_LEN  10u
#define TERM_BG          0x00101820u
#define TERM_FG          0x00B8E6C1u

static gui_window_id_t window_id;
static char lines[TERM_LINES][TERM_LINE_CHARS];
static uint32_t line_count;
static char input[TERM_INPUT_MAX + 1u];
static uint32_t input_length;

static uint32_t text_length(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static int is_space(char c)
{ return c == ' ' || c == '\t'; }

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
    for (uint32_t i = 0; i < TERM_LINES; i++) lines[i][0] = '\0';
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
    if (c == '\n') { next_line(); return; }
    if (c == '\t') {
        for (int i = 0; i < 4; i++) append_char(' ');
        return;
    }
    if ((unsigned char)c < 32 || (unsigned char)c > 126) c = '.';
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

static void append_line(const char *s)
{
    append_text(s);
    next_line();
}

static void set_prompt(void)
{
    input_length = 0;
    input[0] = '\0';
    append_text(TERM_PROMPT);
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

static int parse_words(char *command, char *argv[], int capacity)
{
    int argc = 0;
    char *p = command;
    while (*p && argc < capacity - 1) {
        while (is_space(*p)) p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && !is_space(*p)) p++;
        if (*p) *p++ = '\0';
    }
    argv[argc] = 0;
    return argc;
}

static void command_ls(const char *path)
{
    fat16_dirent_t entry;
    uint32_t index = 0;
    int count = 0;
    while (index < 128) {
        int rc = sys_kreaddir(path, index, &entry);
        if (rc == 0) break;
        if (rc < 0) {
            append_line("ls: cannot read directory");
            return;
        }
        append_text(entry.name);
        if (entry.attr & FAT16_ATTR_DIRECTORY) append_text("/");
        next_line();
        index++;
        count++;
    }
    if (count == 0) append_line("(empty)");
}

static void command_cat(const char *path)
{
    int fd = sys_kopen(path, FAT16_O_RDONLY);
    if (fd < 0) {
        append_line("cat: cannot open file");
        return;
    }
    char buffer[64];
    int total = 0;
    for (;;) {
        int n = sys_kread(fd, buffer, sizeof(buffer));
        if (n <= 0) break;
        total += n;
        for (int i = 0; i < n; i++) append_char(buffer[i]);
    }
    (void)sys_kclose(fd);
    if (total == 0) append_line("(empty)");
    else if (lines[line_count - 1][0] != '\0') next_line();
}

static int execute_command(char *command)
{
    char *argv[10];
    int argc = parse_words(command, argv, 10);
    if (argc == 0) return 1;

    if (text_equal(argv[0], "help")) {
        append_line("Commands: help, clear, echo, ls, cat, uname, exit");
    } else if (text_equal(argv[0], "clear")) {
        clear_lines();
    } else if (text_equal(argv[0], "echo")) {
        for (int i = 1; i < argc; i++) {
            if (i > 1) append_char(' ');
            append_text(argv[i]);
        }
        next_line();
    } else if (text_equal(argv[0], "ls")) {
        command_ls(argc > 1 ? argv[1] : "/");
    } else if (text_equal(argv[0], "cat")) {
        if (argc < 2) append_line("Usage: cat FILE");
        else command_cat(argv[1]);
    } else if (text_equal(argv[0], "uname")) {
        append_line("ex-nihilo-OS x86");
    } else if (text_equal(argv[0], "exit") || text_equal(argv[0], "quit")) {
        return 0;
    } else {
        append_line("Unknown command. Type help.");
    }
    return 1;
}

int prog_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    window_id = gui_window_create(80, 70, TERM_WIDTH, TERM_HEIGHT,
                                  "GRAPHICAL TERMINAL");
    if (!window_id) {
        sys_kprint("guiterm: start the GUI server first with gui &\n");
        return 1;
    }
    sys_kprint("GUI terminal ready; type help or exit\n");

    clear_lines();
    append_line("Ex Nihilo GUI terminal");
    append_line("Type help for built-in commands.");
    set_prompt();
    redraw_all();

    int running = 1;
    while (running) {
        gui_event_t event;
        int rc = gui_client_poll_event(&event);
        if (rc > 0 && event.window_id == window_id) {
            if (event.type == GUI_EVENT_CLOSE) {
                running = 0;
            } else if (event.type == GUI_EVENT_KEY) {
                int key = event.x;
                if (key == 27) {
                    running = 0;
                } else if (key == '\n' || key == '\r') {
                    char command[TERM_INPUT_MAX + 1u];
                    for (uint32_t i = 0; i <= input_length; i++)
                        command[i] = input[i];
                    next_line();
                    running = execute_command(command);
                    if (running) {
                        if (lines[line_count - 1][0] != '\0') next_line();
                        set_prompt();
                        redraw_all();
                    }
                } else if (key == '\b' || key == 8 || key == 127) {
                    if (input_length) {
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

    (void)gui_window_close(window_id);
    for (int i = 0; i < 4; i++) (void)sys_pthread_yield();
    return 0;
}
