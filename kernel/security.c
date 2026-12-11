#include <stdint.h>
#include <stddef.h>
#include "kernel/security.h"
#include "kernel/kapi.h"
#include "kernel/scheduler.h"
#include "fs/fat16.h"

#define SECURITY_USERS 8
#define SECURITY_ACLS  96
#define SECURITY_PIDS  16
#define SECURITY_FILE_MAX 16384
#define SECURITY_PATH_MAX 128
#define SECURITY_NAME_MAX 16

typedef struct {
    int used;
    char name[SECURITY_NAME_MAX];
    uint32_t uid, gid, password_hash;
} account_t;

typedef struct {
    int used;
    char path[SECURITY_PATH_MAX];
    uint32_t uid, gid, mode;
} acl_t;

typedef struct {
    uint32_t pid, uid, gid;
    int used;
} credential_t;

static account_t accounts[SECURITY_USERS];
static acl_t acls[SECURITY_ACLS];
static credential_t credentials[SECURITY_PIDS];
static unsigned int account_count, acl_count;
static int security_initialized;

static int str_equal_ci(const char *a, const char *b)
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

static void copy_string(char *dst, const char *src, unsigned int cap)
{
    unsigned int i = 0;
    if (cap == 0) return;
    while (i + 1 < cap && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static uint32_t parse_number(const char *s, unsigned int base)
{
    uint32_t value = 0;
    while (*s) {
        unsigned int digit;
        if (*s >= '0' && *s <= '9') digit = (unsigned int)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') digit = (unsigned int)(*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'F') digit = (unsigned int)(*s - 'A' + 10);
        else break;
        if (digit >= base) break;
        value = value * base + digit;
        s++;
    }
    return value;
}

static uint32_t password_hash(const char *s)
{
    uint32_t hash = 2166136261u;
    while (*s) {
        hash ^= (uint8_t)*s++;
        hash *= 16777619u;
    }
    return hash;
}

static int read_system_file(const char *path, char *buf, unsigned int cap)
{
    int fd = kopen(path, FAT16_O_RDONLY);
    if (fd < 0) return fd;
    unsigned int used = 0;
    while (used + 1 < cap) {
        int n = kread(fd, buf + used, cap - used - 1);
        if (n < 0) { kclose(fd); return n; }
        if (n == 0) break;
        used += (unsigned int)n;
    }
    buf[used] = '\0';
    kclose(fd);
    return (int)used;
}

static unsigned int split_fields(char *line, char **fields, unsigned int max)
{
    unsigned int n = 0;
    if (max == 0) return 0;
    fields[n++] = line;
    for (char *p = line; *p && n < max; p++) {
        if (*p == ':') {
            *p = '\0';
            fields[n++] = p + 1;
        }
    }
    return n;
}

static void load_accounts(void)
{
    char buf[SECURITY_FILE_MAX];
    int n = read_system_file("/etc/PASSWD.TXT", buf, sizeof(buf));
    if (n <= 0) return;
    char *line = buf;
    while (*line && account_count < SECURITY_USERS) {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r') end++;
        char saved = *end;
        *end = '\0';
        if (*line && *line != '#') {
            char *f[5];
            unsigned int nf = split_fields(line, f, 5);
            if (nf >= 3 && f[0][0]) {
                account_t *a = &accounts[account_count++];
                a->used = 1;
                copy_string(a->name, f[0], sizeof(a->name));
                a->uid = parse_number(f[1], 10);
                a->gid = parse_number(f[2], 10);
                a->password_hash = 0;
            }
        }
        *end = saved;
        if (!saved) break;
        line = end + 1;
        if (saved == '\r' && *line == '\n') line++;
    }
}

static void load_password_hashes(void)
{
    char buf[SECURITY_FILE_MAX];
    int n = read_system_file("/etc/SHADOW.TXT", buf, sizeof(buf));
    if (n <= 0) return;
    char *line = buf;
    while (*line) {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r') end++;
        char saved = *end;
        *end = '\0';
        char *colon = line;
        while (*colon && *colon != ':') colon++;
        if (*colon == ':') {
            *colon++ = '\0';
            uint32_t hash = parse_number(colon, 16);
            for (unsigned int i = 0; i < account_count; i++)
                if (str_equal_ci(accounts[i].name, line))
                    accounts[i].password_hash = hash;
        }
        *end = saved;
        if (!saved) break;
        line = end + 1;
        if (saved == '\r' && *line == '\n') line++;
    }
}

static acl_t *find_acl(const char *path)
{
    for (unsigned int i = 0; i < acl_count; i++)
        if (acls[i].used && str_equal_ci(acls[i].path, path))
            return &acls[i];
    return NULL;
}

static acl_t *add_acl(const char *path, uint32_t uid, uint32_t gid, uint32_t mode)
{
    unsigned int slot = acl_count;
    for (unsigned int i = 0; i < acl_count; i++)
        if (!acls[i].used) { slot = i; break; }
    if (slot >= SECURITY_ACLS) return NULL;
    if (slot == acl_count) acl_count++;
    acl_t *a = &acls[slot];
    a->used = 1;
    copy_string(a->path, path, sizeof(a->path));
    a->uid = uid;
    a->gid = gid;
    a->mode = mode & 0777u;
    return a;
}

static void load_acls(void)
{
    char buf[SECURITY_FILE_MAX];
    int n = read_system_file("/etc/ACL.TXT", buf, sizeof(buf));
    if (n <= 0) return;
    char *line = buf;
    while (*line && acl_count < SECURITY_ACLS) {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r') end++;
        char saved = *end;
        *end = '\0';
        if (*line && *line != '#') {
            char *f[4];
            unsigned int nf = split_fields(line, f, 4);
            if (nf == 4 && f[0][0])
                add_acl(f[0], parse_number(f[1], 10),
                        parse_number(f[2], 10), parse_number(f[3], 8));
        }
        *end = saved;
        if (!saved) break;
        line = end + 1;
        if (saved == '\r' && *line == '\n') line++;
    }
}

static void persist_acls(void)
{
    static char buf[SECURITY_FILE_MAX];
    unsigned int used = 0;
    for (unsigned int i = 0; i < acl_count; i++) {
        if (!acls[i].used) continue;
        char line[192];
        unsigned int n = 0;
        const char *p = acls[i].path;
        while (*p && n + 1 < sizeof(line)) line[n++] = *p++;
        line[n++] = ':';
        uint32_t nums[3] = {acls[i].uid, acls[i].gid, acls[i].mode};
        for (unsigned int k = 0; k < 3; k++) {
            char rev[12]; unsigned int rn = 0;
            uint32_t v = nums[k]; unsigned int base = (k == 2) ? 8u : 10u;
            do { rev[rn++] = (char)('0' + v % base); v /= base; } while (v && rn < sizeof(rev));
            while (rn) line[n++] = rev[--rn];
            line[n++] = (k == 2) ? '\n' : ':';
        }
        if (used + n >= sizeof(buf)) break;
        for (unsigned int j = 0; j < n; j++) buf[used++] = line[j];
    }
    (void)kapi_write_system_file("/etc/ACL.TXT", buf, used);
}

static credential_t *credential_for(uint32_t pid, int create)
{
    credential_t *free_slot = NULL;
    for (unsigned int i = 0; i < SECURITY_PIDS; i++) {
        if (credentials[i].used && credentials[i].pid == pid)
            return &credentials[i];
        if (!credentials[i].used && free_slot == NULL) free_slot = &credentials[i];
    }
    if (!create || free_slot == NULL) return NULL;
    free_slot->used = 1;
    free_slot->pid = pid;
    free_slot->uid = 0;
    free_slot->gid = 0;
    return free_slot;
}

static account_t *account_by_uid(uint32_t uid)
{
    for (unsigned int i = 0; i < account_count; i++)
        if (accounts[i].used && accounts[i].uid == uid) return &accounts[i];
    return NULL;
}

static int path_starts_ci(const char *path, const char *prefix)
{
    while (*prefix) {
        char a = *path++, b = *prefix++;
        if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
        if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
        if (a != b) return 0;
    }
    return 1;
}

static void default_owner(const char *path, uint32_t *uid, uint32_t *gid)
{
    *uid = 0; *gid = 0;
    if (path_starts_ci(path, "/HOME/USER/")) {
        for (unsigned int i = 0; i < account_count; i++)
            if (accounts[i].used && str_equal_ci(accounts[i].name, "user")) {
                *uid = accounts[i].uid; *gid = accounts[i].gid;
                return;
            }
    }
}

void ksecurity_init(void)
{
    security_initialized = 0;
    account_count = 0;
    acl_count = 0;
    for (unsigned int i = 0; i < SECURITY_USERS; i++) accounts[i].used = 0;
    for (unsigned int i = 0; i < SECURITY_ACLS; i++) acls[i].used = 0;
    for (unsigned int i = 0; i < SECURITY_PIDS; i++) credentials[i].used = 0;

    load_accounts();
    load_password_hashes();
    load_acls();

    if (account_count == 0) {
        accounts[0].used = 1;
        copy_string(accounts[0].name, "root", sizeof(accounts[0].name));
        accounts[0].uid = 0; accounts[0].gid = 0;
        accounts[0].password_hash = password_hash("root");
        account_count = 1;
    }
    credential_t *initial = credential_for(1, 1);
    if (initial) { initial->uid = 0; initial->gid = 0; }
    security_initialized = 1;
}

int ksecurity_ready(void) { return security_initialized; }

uint32_t ksecurity_uid(void)
{
    credential_t *c = credential_for(sched_current_pid(), 0);
    return c ? c->uid : 65534u;
}

uint32_t ksecurity_gid(void)
{
    credential_t *c = credential_for(sched_current_pid(), 0);
    return c ? c->gid : 65534u;
}

int ksecurity_login(const char *name, const char *password)
{
    if (!security_initialized || !name || !password) return FAT16_ERR_INVAL;
    account_t *found = NULL;
    for (unsigned int i = 0; i < account_count; i++)
        if (accounts[i].used && str_equal_ci(accounts[i].name, name)) {
            found = &accounts[i]; break;
        }
    if (!found || found->password_hash == 0 ||
        found->password_hash != password_hash(password))
        return FAT16_ERR_INVAL;
    credential_t *c = credential_for(sched_current_pid(), 1);
    if (!c) return FAT16_ERR_NOMEM;
    c->uid = found->uid;
    c->gid = found->gid;
    return (int)found->uid;
}

static int persist_passwords(void)
{
    static char buf[1024];
    static const char hex[] = "0123456789abcdef";
    unsigned int used = 0;
    for (unsigned int i = 0; i < account_count; i++) {
        if (!accounts[i].used) continue;
        const char *name = accounts[i].name;
        while (*name && used + 12 < sizeof(buf)) buf[used++] = *name++;
        buf[used++] = ':';
        for (int shift = 28; shift >= 0; shift -= 4)
            buf[used++] = hex[(accounts[i].password_hash >> shift) & 0xFu];
        buf[used++] = '\n';
    }
    return kapi_write_system_file("/etc/SHADOW.TXT", buf, used);
}

int ksecurity_change_password(const char *old_password,
                              const char *new_password)
{
    if (!security_initialized || !old_password || !new_password || !new_password[0])
        return FAT16_ERR_INVAL;
    unsigned int len = 0;
    while (new_password[len] && len <= 63) len++;
    if (len > 63) return FAT16_ERR_INVAL;

    account_t *a = account_by_uid(ksecurity_uid());
    if (!a || a->password_hash != password_hash(old_password))
        return FAT16_ERR_INVAL;
    uint32_t previous = a->password_hash;
    a->password_hash = password_hash(new_password);
    int rc = persist_passwords();
    if (rc < 0) a->password_hash = previous;
    return rc;
}

static unsigned int permissions_for(const acl_t *a, uint32_t uid, uint32_t gid)
{
    if (uid == 0) return 7;
    if (uid == a->uid) return (a->mode >> 6) & 7u;
    if (gid == a->gid) return (a->mode >> 3) & 7u;
    return a->mode & 7u;
}

static int has_elf_extension(const char *path)
{
    unsigned int n = 0;
    while (path[n]) n++;
    return n >= 4 && path[n - 4] == '.' &&
           (path[n - 3] == 'E' || path[n - 3] == 'e') &&
           (path[n - 2] == 'L' || path[n - 2] == 'l') &&
           (path[n - 1] == 'F' || path[n - 1] == 'f');
}

int ksecurity_check(const char *path, unsigned int requested)
{
    if (!security_initialized || !path) return 1;
    uint32_t uid = ksecurity_uid(), gid = ksecurity_gid();
    if (uid == 0) return 1;
    acl_t fallback;
    acl_t *a = find_acl(path);
    if (!a) {
        fallback.used = 1;
        copy_string(fallback.path, path, sizeof(fallback.path));
        default_owner(path, &fallback.uid, &fallback.gid);
        fallback.mode = has_elf_extension(path) ? 0755u : 0644u;
        a = &fallback;
    }
    return (permissions_for(a, uid, gid) & requested) == requested;
}

int ksecurity_chmod(const char *path, uint32_t mode)
{
    if (!security_initialized || !path || mode > 0777u)
        return FAT16_ERR_INVAL;
    if (!kexists(path)) return FAT16_ERR_NOENT;
    uint32_t uid = ksecurity_uid();
    acl_t *a = find_acl(path);
    if (!a) {
        uint32_t owner_uid, owner_gid;
        default_owner(path, &owner_uid, &owner_gid);
        if (uid != 0 && uid != owner_uid) return -1;
        a = add_acl(path, owner_uid, owner_gid,
                    has_elf_extension(path) ? 0755u : 0644u);
    } else if (uid != 0 && uid != a->uid) {
        return -1;
    }
    if (!a) return FAT16_ERR_NOMEM;
    a->mode = mode;
    persist_acls();
    return FAT16_OK;
}

int ksecurity_chown(const char *path, uint32_t uid, uint32_t gid)
{
    if (!security_initialized || !path || ksecurity_uid() != 0)
        return -1;
    if (!kexists(path)) return FAT16_ERR_NOENT;
    account_t *target = account_by_uid(uid);
    if (!target || target->gid != gid) return FAT16_ERR_INVAL;
    acl_t *a = find_acl(path);
    if (!a) {
        uint32_t old_uid, old_gid;
        default_owner(path, &old_uid, &old_gid);
        a = add_acl(path, old_uid, old_gid,
                    has_elf_extension(path) ? 0755u : 0644u);
    }
    if (!a) return FAT16_ERR_NOMEM;
    a->uid = uid;
    a->gid = gid;
    persist_acls();
    return FAT16_OK;
}

void ksecurity_register_file(const char *path)
{
    if (!security_initialized || !path || find_acl(path)) return;
    account_t *owner = account_by_uid(ksecurity_uid());
    uint32_t gid = owner ? owner->gid : ksecurity_gid();
    if (add_acl(path, ksecurity_uid(), gid, 0644u))
        persist_acls();
}

void ksecurity_forget_file(const char *path)
{
    if (!security_initialized || !path) return;
    acl_t *a = find_acl(path);
    if (!a) return;
    a->used = 0;
    persist_acls();
}

void ksecurity_clone_process(uint32_t parent_pid, uint32_t child_pid)
{
    credential_t *parent = credential_for(parent_pid, 0);
    credential_t *child = credential_for(child_pid, 1);
    if (child) {
        child->uid = parent ? parent->uid : 0;
        child->gid = parent ? parent->gid : 0;
    }
}

void ksecurity_drop_process(uint32_t pid)
{
    if (pid == 1) return;
    credential_t *c = credential_for(pid, 0);
    if (c) c->used = 0;
}
