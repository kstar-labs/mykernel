#ifndef MYKERNEL_USER_SPACE_H
#define MYKERNEL_USER_SPACE_H

#include "ktypes.h"

/* Build and verify the per-process user page-table root. */
void user_space_init(void);
uint64_t user_space_root_pa(void);
void user_space_prepare_ring3_test(void);
bool user_space_copy_from_user(void *dst, const void *src, size_t len);
bool user_space_copy_to_user(void *dst, const void *src, size_t len);
bool user_space_range_accessible(const void *ptr, size_t len);
int user_space_copy_string_from_user(const char *src, char *dst, int maxlen);
int user_space_copy_string_to_user(const char *src, char *dst, int maxlen);

#endif /* MYKERNEL_USER_SPACE_H */
