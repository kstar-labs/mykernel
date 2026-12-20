#ifndef MYKERNEL_USER_VM_H
#define MYKERNEL_USER_VM_H

#include "ktypes.h"
#include "kproc.h"

struct km_pgtable;

/* kproc_space_ops implementation backed by mykernel's km page tables. */
const struct kproc_space_ops *user_vm_ops(void);

/* Helpers for the currently running user process. */
struct km_pgtable *user_vm_current_table(void);
bool user_vm_copy_from_user(void *dst, const void *src, size_t len);
bool user_vm_copy_to_user(void *dst, const void *src, size_t len);
bool user_vm_write_user(void *dst, const void *src, size_t len);
bool user_vm_range_accessible(const void *ptr, size_t len);
int user_vm_copy_string_from_user(const char *src, char *dst, int maxlen);
int user_vm_copy_string_to_user(const char *src, char *dst, int maxlen);
uint64_t user_vm_current_paddr(uint64_t va);

#endif /* MYKERNEL_USER_VM_H */
