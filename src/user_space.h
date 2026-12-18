#ifndef MYKERNEL_USER_SPACE_H
#define MYKERNEL_USER_SPACE_H

#include "ktypes.h"

struct km_pgtable;

#define USER_STACK_TOP   0x0000000007FFF0000ULL
#define USER_STACK_PAGES 16U
#define USER_SIGRET_PAGE 0x0000000007FF00000ULL

/* Build and verify the per-process user page-table root and stack. */
void user_space_init(void);
bool user_space_clone(struct km_pgtable *child);
bool user_space_destroy_clone(struct km_pgtable *child);
bool user_space_create(struct km_pgtable *out);
void user_space_get_table(struct km_pgtable *out);
void user_space_set_table(const struct km_pgtable *in);
uint64_t user_space_root_pa(void);
uint64_t user_space_stack_top(void);
uint64_t user_space_alloc_map_page(uint64_t va, bool write, bool execute);
bool user_space_unmap_page(uint64_t va);
uint64_t user_space_paddr(uint64_t va);
bool user_space_reprotect_page(uint64_t va, bool read, bool write,
                               bool execute);
bool user_space_copy_from_user(void *dst, const void *src, size_t len);
bool user_space_copy_to_user(void *dst, const void *src, size_t len);
bool user_space_range_accessible(const void *ptr, size_t len);
int user_space_copy_string_from_user(const char *src, char *dst, int maxlen);
int user_space_copy_string_to_user(const char *src, char *dst, int maxlen);

#endif /* MYKERNEL_USER_SPACE_H */
