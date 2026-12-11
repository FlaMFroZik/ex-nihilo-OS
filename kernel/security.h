#ifndef KERNEL_SECURITY_H
#define KERNEL_SECURITY_H

#include <stdint.h>

#define KSEC_READ  4u
#define KSEC_WRITE 2u
#define KSEC_EXEC  1u

void ksecurity_init(void);
int ksecurity_ready(void);
uint32_t ksecurity_uid(void);
uint32_t ksecurity_gid(void);
int ksecurity_login(const char *name, const char *password);
int ksecurity_change_password(const char *old_password,
                              const char *new_password);
int ksecurity_check(const char *path, unsigned int requested);
int ksecurity_chmod(const char *path, uint32_t mode);
int ksecurity_chown(const char *path, uint32_t uid, uint32_t gid);
void ksecurity_register_file(const char *path);
void ksecurity_forget_file(const char *path);
void ksecurity_clone_process(uint32_t parent_pid, uint32_t child_pid);
void ksecurity_drop_process(uint32_t pid);

#endif
