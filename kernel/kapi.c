#include "kernel/kapi.h"
#include "kernel/security.h"
#include "kernel/scheduler.h"
#include "kernel/paging.h"
#include "hal/ata.h"
#include "hal/kbd.h"
#include "hal/pmm.h"
#include "hal/video.h"

/* Kernel VFS boundary: FAT16 files and a small set of synthetic devices. */
static blockdev_t     k_disk;
static fat16_volume_t k_vol;
static int            k_mounted;

#define K_MAX_FDS 16
#define K_PATH_MAX 128
#define K_FD_FILE    0
#define K_FD_NULL    1
#define K_FD_ZERO    2
#define K_FD_CONSOLE 3
#define K_FD_FB      4
#define K_FD_RANDOM  5

typedef struct {
    int used;
    int kind;
    int flags;
    uint32_t owner_pid;
    uint32_t position;
    int mapped;
    fat16_file_t file;
} kfd_t;
static kfd_t k_fds[K_MAX_FDS];
static uint32_t gui_server_pid;
#define GUI_REQUEST_CAPACITY 32u
typedef struct {
    uint32_t sender_pid;
    gui_request_t request;
} gui_queue_entry_t;
static gui_queue_entry_t gui_queue[GUI_REQUEST_CAPACITY];
static uint32_t gui_queue_read, gui_queue_write, gui_queue_count;
#define GUI_EVENT_CLIENTS 8u
#define GUI_EVENT_CAPACITY 16u
typedef struct {
    int used;
    uint32_t pid, read, write, count;
    gui_event_t events[GUI_EVENT_CAPACITY];
} gui_event_queue_t;
static gui_event_queue_t gui_events[GUI_EVENT_CLIENTS];
static uint32_t random_state;
static int random_seeded;

static uint32_t random_next(void)
{
    if (!random_seeded) {
        uint32_t low, high;
        __asm__ volatile ("rdtsc" : "=a"(low), "=d"(high));
        random_state = low ^ (high << 7) ^ (high >> 25) ^
                       (sched_ticks() * 0x9E3779B9u) ^
                       (sched_current_pid() * 0x85EBCA6Bu) ^
                       (uint32_t)(uintptr_t)&random_state;
        if (random_state == 0) random_state = 0xA341316Cu;
        random_seeded = 1;
    }

    /* Xorshift32: a small pseudorandom stream for this hobby OS, not a
     * cryptographically secure source for keys or other secrets. */
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

int kmount(void)
{
    if (k_mounted)
        return FAT16_OK;
    if (ata_blockdev(&k_disk) != 0)
        return FAT16_ERR_IO;
    int rc = fat16_mount(&k_disk, EXNIHILO_FAT_LBA, &k_vol);
    if (rc == FAT16_OK)
        k_mounted = 1;
    return rc;
}

int kis_mounted(void) { return k_mounted; }

static kfd_t *kfd(int fd)
{
    if (!k_mounted || fd < 0 || fd >= K_MAX_FDS || !k_fds[fd].used ||
        k_fds[fd].owner_pid != sched_current_pid())
        return NULL;
    return &k_fds[fd];
}

static int path_equal_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 'a' + 'A');
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == *b;
}

static int device_kind(const char *path)
{
    if (path_equal_ci(path, "/dev/null")) return K_FD_NULL;
    if (path_equal_ci(path, "/dev/zero")) return K_FD_ZERO;
    if (path_equal_ci(path, "/dev/console") || path_equal_ci(path, "/dev/tty"))
        return K_FD_CONSOLE;
    if (path_equal_ci(path, "/dev/fb0")) return K_FD_FB;
    if (path_equal_ci(path, "/dev/random")) return K_FD_RANDOM;
    return -1;
}

static int allocate_fd(int kind, int flags)
{
    for (int fd = 0; fd < K_MAX_FDS; fd++) {
        if (k_fds[fd].used) continue;
        k_fds[fd].used = 1;
        k_fds[fd].kind = kind;
        k_fds[fd].flags = flags;
        k_fds[fd].owner_pid = sched_current_pid();
        k_fds[fd].position = 0;
        k_fds[fd].mapped = 0;
        return fd;
    }
    return FAT16_ERR_NOMEM;
}

static int framebuffer_unmap(kfd_t *f)
{
    if (!f || !f->mapped) return 0;
    uint32_t address = video_framebuffer();
    uint32_t size = video_framebuffer_size();
    if (address && size)
        paging_map_in(paging_current_directory(), address, address, size, 0, 1);
    f->mapped = 0;
    return 0;
}

int kgui_server_register(void)
{
    uint32_t pid = sched_current_pid();
    if (pid == 0 || ksecurity_uid() != 0) return -13;
    if (gui_server_pid != 0 && gui_server_pid != pid) return -16;
    if (gui_server_pid == 0) {
        gui_queue_read = gui_queue_write = gui_queue_count = 0;
        for (unsigned int i = 0; i < GUI_EVENT_CLIENTS; i++)
            gui_events[i].used = 0;
    }
    gui_server_pid = pid;
    return 0;
}

int kgui_server_unregister(void)
{
    uint32_t pid = sched_current_pid();
    if (gui_server_pid != pid) return -13;
    for (int fd = 0; fd < K_MAX_FDS; fd++)
        if (k_fds[fd].used && k_fds[fd].owner_pid == pid &&
            k_fds[fd].kind == K_FD_FB)
            framebuffer_unmap(&k_fds[fd]);
    gui_server_pid = 0;
    gui_queue_read = gui_queue_write = gui_queue_count = 0;
    for (unsigned int i = 0; i < GUI_EVENT_CLIENTS; i++)
        gui_events[i].used = 0;
    return 0;
}

int32_t kfb_mmap(int fd, uint32_t length, uint32_t prot)
{
    kfd_t *f = kfd(fd);
    uint32_t address = video_framebuffer();
    uint32_t size = video_framebuffer_size();
    if (!f || f->kind != K_FD_FB || gui_server_pid != sched_current_pid() ||
        (f->flags & 3) != FAT16_O_RDWR || address == 0 || size == 0 ||
        length == 0 || length > size || prot != 3u)
        return -1;
    paging_map_in(paging_current_directory(), address, address, length, 1, 1);
    f->mapped = 1;
    return (int32_t)address;
}

int kfb_munmap(int fd)
{
    kfd_t *f = kfd(fd);
    if (!f || f->kind != K_FD_FB || gui_server_pid != sched_current_pid() ||
        !f->mapped)
        return -1;
    return framebuffer_unmap(f);
}

int kfb_info(int fd, uint32_t *info)
{
    kfd_t *f = kfd(fd);
    if (!f || f->kind != K_FD_FB || !info ||
        gui_server_pid != sched_current_pid() || video_framebuffer() == 0)
        return -1;
    info[0] = video_width();
    info[1] = video_height();
    info[2] = video_pitch();
    info[3] = video_bpp();
    info[4] = video_framebuffer_size();
    return 0;
}

int kgui_post(const gui_request_t *request)
{
    if (!request || gui_server_pid == 0 ||
        sched_current_pid() == gui_server_pid || request->type < GUI_REQUEST_WINDOW ||
        request->type > GUI_REQUEST_SHUTDOWN)
        return -22;
    if (request->type == GUI_REQUEST_WINDOW || request->type == GUI_REQUEST_TEXT) {
        int terminated = 0;
        for (unsigned int i = 0; i < GUI_TEXT_MAX; i++)
            if (request->text[i] == '\0') { terminated = 1; break; }
        if (!terminated) return -22;
    }
    if (gui_queue_count >= GUI_REQUEST_CAPACITY) return -11;
    gui_queue_entry_t *entry = &gui_queue[gui_queue_write];
    entry->sender_pid = sched_current_pid();
    entry->request = *request;
    entry->request.owner_pid = entry->sender_pid;
    gui_queue_write = (gui_queue_write + 1u) % GUI_REQUEST_CAPACITY;
    gui_queue_count++;
    return 0;
}

int kgui_receive(gui_request_t *request)
{
    if (!request || gui_server_pid != sched_current_pid()) return -13;
    if (gui_queue_count == 0) return -11;
    gui_queue_entry_t *entry = &gui_queue[gui_queue_read];
    *request = entry->request;
    gui_queue_read = (gui_queue_read + 1u) % GUI_REQUEST_CAPACITY;
    gui_queue_count--;
    return 1;
}

int kgui_post_event(uint32_t target_pid, const gui_event_t *event)
{
    if (gui_server_pid != sched_current_pid() || target_pid == 0 || !event ||
        (event->type != GUI_EVENT_MOUSE && event->type != GUI_EVENT_KEY &&
         event->type != GUI_EVENT_CLOSE))
        return -13;
    gui_event_queue_t *q = 0, *free_q = 0;
    for (unsigned int i = 0; i < GUI_EVENT_CLIENTS; i++) {
        if (gui_events[i].used && gui_events[i].pid == target_pid) {
            q = &gui_events[i]; break;
        }
        if (!gui_events[i].used && !free_q) free_q = &gui_events[i];
    }
    if (!q) {
        if (!free_q) return -11;
        q = free_q; q->used = 1; q->pid = target_pid;
        q->read = q->write = q->count = 0;
    }
    if (q->count == GUI_EVENT_CAPACITY) {
        q->read = (q->read + 1u) % GUI_EVENT_CAPACITY;
        q->count--;
    }
    q->events[q->write] = *event;
    q->write = (q->write + 1u) % GUI_EVENT_CAPACITY;
    q->count++;
    return 0;
}

int kgui_poll_event(gui_event_t *event)
{
    if (!event) return -22;
    uint32_t pid = sched_current_pid();
    for (unsigned int i = 0; i < GUI_EVENT_CLIENTS; i++) {
        gui_event_queue_t *q = &gui_events[i];
        if (!q->used || q->pid != pid) continue;
        if (q->count == 0) return 0;
        *event = q->events[q->read];
        q->read = (q->read + 1u) % GUI_EVENT_CAPACITY;
        q->count--;
        return 1;
    }
    return 0;
}

static int parent_path(const char *path, char *out)
{
    unsigned int len = 0;
    while (path[len] && len + 1 < K_PATH_MAX) len++;
    if (path[len]) return FAT16_ERR_INVAL;
    while (len > 1 && path[len - 1] != '/') len--;
    if (len > 1) len--;
    if (len == 0) len = 1;
    for (unsigned int i = 0; i < len; i++) out[i] = path[i];
    out[len] = '\0';
    return FAT16_OK;
}

int kopen(const char *path, int flags)
{
    if (!k_mounted || path == NULL || (flags & 3) == 3)
        return FAT16_ERR_INVAL;

    int device = device_kind(path);
    if (device >= 0) {
        /* Shell redirection opens targets with O_CREAT|O_TRUNC even when
         * the target is a character device. Accept those harmless flags
         * (and O_APPEND, which devices ignore) instead of rejecting device paths.
         */
        const int device_flags = FAT16_O_RDONLY | FAT16_O_WRONLY | FAT16_O_RDWR |
                                 FAT16_O_CREAT | FAT16_O_TRUNC | FAT16_O_APPEND;
        if (flags & ~device_flags)
            return FAT16_ERR_INVAL;
        if (device == K_FD_FB && video_framebuffer() == 0)
            return FAT16_ERR_IO;
        return allocate_fd(device, flags);
    }

    int exists = fat16_exists(&k_vol, path);
    if (ksecurity_ready()) {
        char parent[K_PATH_MAX];
        if (parent_path(path, parent) < 0 ||
            !ksecurity_check(parent, KSEC_EXEC))
            return -13;
        if (exists) {
            unsigned int need = (flags & FAT16_O_RDWR) == FAT16_O_RDWR
                                    ? KSEC_READ | KSEC_WRITE
                                    : ((flags & FAT16_O_WRONLY) ? KSEC_WRITE : KSEC_READ);
            if (!ksecurity_check(path, need)) return -13;
        } else if ((flags & FAT16_O_CREAT) &&
                   !ksecurity_check(parent, KSEC_WRITE | KSEC_EXEC)) {
            return -13;
        }
    }

    for (int fd = 0; fd < K_MAX_FDS; fd++) {
        if (k_fds[fd].used) continue;
        int rc = fat16_open(&k_vol, path, flags, &k_fds[fd].file);
        if (rc != FAT16_OK) return rc;
        k_fds[fd].used = 1;
        k_fds[fd].kind = K_FD_FILE;
        k_fds[fd].flags = flags;
        k_fds[fd].owner_pid = sched_current_pid();
        k_fds[fd].position = 0;
        k_fds[fd].mapped = 0;
        if (!exists && (flags & FAT16_O_CREAT))
            ksecurity_register_file(path);
        return fd;
    }
    return FAT16_ERR_NOMEM;
}

int kclose(int fd)
{
    kfd_t *f = kfd(fd);
    if (!f) return FAT16_ERR_INVAL;
    framebuffer_unmap(f);
    int rc = f->kind == K_FD_FILE ? fat16_close(&k_vol, &f->file) : FAT16_OK;
    f->used = 0;
    return rc;
}

void kapi_close_process_fds(uint32_t pid)
{
    if (gui_server_pid == pid) {
        if (sched_current_pid() == pid)
            for (int fd = 0; fd < K_MAX_FDS; fd++)
                if (k_fds[fd].used && k_fds[fd].owner_pid == pid &&
                    k_fds[fd].kind == K_FD_FB)
                    framebuffer_unmap(&k_fds[fd]);
        gui_server_pid = 0;
        gui_queue_read = gui_queue_write = gui_queue_count = 0;
        for (unsigned int i = 0; i < GUI_EVENT_CLIENTS; i++)
            gui_events[i].used = 0;
    }
    for (unsigned int i = 0; i < GUI_EVENT_CLIENTS; i++)
        if (gui_events[i].pid == pid) gui_events[i].used = 0;
    for (int fd = 0; fd < K_MAX_FDS; fd++) {
        kfd_t *f = &k_fds[fd];
        if (!f->used || f->owner_pid != pid) continue;
        if (f->kind == K_FD_FILE) (void)fat16_close(&k_vol, &f->file);
        f->used = 0;
    }
}

int kread(int fd, void *buf, uint32_t count)
{
    kfd_t *f = kfd(fd);
    if (!f || (!buf && count)) return FAT16_ERR_INVAL;
    if ((f->flags & 3) == FAT16_O_WRONLY) return -9;
    if (f->kind == K_FD_FILE) return fat16_read(&k_vol, &f->file, buf, count);
    if (f->kind == K_FD_NULL) return 0;
    if (f->kind == K_FD_ZERO) {
        uint8_t *out = buf;
        for (uint32_t i = 0; i < count; i++) out[i] = 0;
        f->position += count;
        return (int)count;
    }
    if (f->kind == K_FD_RANDOM) {
        uint8_t *out = buf;
        uint32_t word = 0;
        for (uint32_t i = 0; i < count; i++) {
            if ((i & 3u) == 0) word = random_next();
            out[i] = (uint8_t)(word >> ((i & 3u) * 8u));
        }
        f->position += count;
        return (int)count;
    }
    if (f->kind == K_FD_CONSOLE) {
        char *out = buf;
        uint32_t n = 0;
        int preempt = sched_timer_enabled();
        if (preempt) __asm__ volatile ("sti" ::: "memory");
        while (n < count) {
            int c = kbd_getc();
            if (c == '\r') c = '\n';
            out[n++] = (char)c;
            if (c == '\n') break;
        }
        if (preempt) __asm__ volatile ("cli" ::: "memory");
        f->position += n;
        return (int)n;
    }
    if (f->kind == K_FD_FB) {
        uint32_t size = video_framebuffer_size();
        if (f->position >= size) return 0;
        if (count > size - f->position) count = size - f->position;
        volatile uint8_t *src = (volatile uint8_t *)(uintptr_t)
                                (video_framebuffer() + f->position);
        uint8_t *out = buf;
        for (uint32_t i = 0; i < count; i++) out[i] = src[i];
        f->position += count;
        return (int)count;
    }
    return FAT16_ERR_INVAL;
}

int kwrite(int fd, const void *buf, uint32_t count)
{
    kfd_t *f = kfd(fd);
    if (!f || (!buf && count)) return FAT16_ERR_INVAL;
    if ((f->flags & 3) == FAT16_O_RDONLY) return -9;
    if (f->kind == K_FD_FILE) return fat16_write(&k_vol, &f->file, buf, count);
    if (f->kind == K_FD_RANDOM) return -9; /* read-only entropy stream */
    if (f->kind == K_FD_NULL || f->kind == K_FD_ZERO) return (int)count;
    if (f->kind == K_FD_CONSOLE) {
        const uint8_t *in = buf;
        for (uint32_t i = 0; i < count; i++) {
            char text[2] = {(char)in[i], '\0'};
            if (text[0]) kprint(text);
            else kprint(" ");
        }
        f->position += count;
        return (int)count;
    }
    if (f->kind == K_FD_FB) {
        uint32_t size = video_framebuffer_size();
        if (f->position >= size) return 0;
        if (count > size - f->position) count = size - f->position;
        volatile uint8_t *dst = (volatile uint8_t *)(uintptr_t)
                                (video_framebuffer() + f->position);
        const uint8_t *in = buf;
        for (uint32_t i = 0; i < count; i++) dst[i] = in[i];
        f->position += count;
        return (int)count;
    }
    return FAT16_ERR_INVAL;
}

int kseek(int fd, uint32_t offset, int whence)
{
    kfd_t *f = kfd(fd);
    if (!f) return FAT16_ERR_INVAL;
    if (f->kind == K_FD_FILE) return fat16_seek(&k_vol, &f->file, offset, whence);
    if (f->kind == K_FD_FB) {
        uint32_t base = whence == 0 ? 0 : (whence == 1 ? f->position :
                         (whence == 2 ? video_framebuffer_size() : 0xFFFFFFFFu));
        if (base == 0xFFFFFFFFu || offset > video_framebuffer_size() - base)
            return FAT16_ERR_INVAL;
        f->position = base + offset;
        return (int)f->position;
    }
    return FAT16_ERR_INVAL;
}

int kunlink(const char *path)
{
    if (!k_mounted || !path) return FAT16_ERR_INVAL;
    if (ksecurity_ready()) {
        char parent[K_PATH_MAX];
        if (!ksecurity_check(path, KSEC_WRITE) || parent_path(path, parent) < 0 ||
            !ksecurity_check(parent, KSEC_WRITE | KSEC_EXEC)) return -13;
    }
    int rc = fat16_unlink(&k_vol, path);
    if (rc == FAT16_OK) ksecurity_forget_file(path);
    return rc;
}

int kreaddir(const char *path, uint32_t index, fat16_dirent_t *out)
{
    if (!k_mounted || !path || !out) return FAT16_ERR_INVAL;
    if (ksecurity_ready() && !ksecurity_check(path, KSEC_READ | KSEC_EXEC))
        return -13;
    return fat16_readdir(&k_vol, path, index, out);
}

int kexists(const char *path)
{
    return (k_mounted && path) ? fat16_exists(&k_vol, path) : 0;
}

uint32_t kfree_clusters(void)  { return k_mounted ? fat16_free_clusters(&k_vol) : 0; }
uint32_t ktotal_clusters(void) { return k_mounted ? fat16_total_clusters(&k_vol) : 0; }

int kapi_write_system_file(const char *path, const void *data, uint32_t length)
{
    if (!k_mounted || !path || (!data && length)) return FAT16_ERR_INVAL;
    fat16_file_t file;
    int rc = fat16_open(&k_vol, path,
                        FAT16_O_WRONLY | FAT16_O_CREAT | FAT16_O_TRUNC, &file);
    if (rc != FAT16_OK) return rc;
    uint32_t done = 0;
    while (done < length) {
        int n = fat16_write(&k_vol, &file, (const uint8_t *)data + done,
                            length - done);
        if (n <= 0) { rc = n < 0 ? n : FAT16_ERR_IO; break; }
        done += (uint32_t)n;
    }
    int close_rc = fat16_close(&k_vol, &file);
    return rc == FAT16_OK ? close_rc : rc;
}

void *kpmm_alloc(void)           { return pmm_alloc(); }
void kpmm_free(void *addr)       { pmm_free(addr); }
uint32_t kpmm_free_pages(void)   { return pmm_free_pages(); }

static kprint_fn_t k_printer;
void kprint_register(kprint_fn_t fn) { k_printer = fn; }
void kprint(const char *str)         { if (k_printer && str) k_printer(str); }
