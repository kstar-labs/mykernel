#ifndef MYKERNEL_USER_MEMORY_H
#define MYKERNEL_USER_MEMORY_H

#include "ktypes.h"

#define USER_BRK_BASE  0x0000000070000000ULL
#define USER_MAP_BASE  0x0000000071000000ULL
#define USER_MAP_LIMIT 0x000000007F000000ULL

void *user_memory_brk(void *addr);
void *user_memory_sbrk(int64_t increment);
uint64_t user_memory_mmap(uint64_t addr, uint64_t len, int prot, int flags,
                          int fd, uint64_t offset);
uint64_t user_memory_munmap(uint64_t addr, uint64_t len);
uint64_t user_memory_mprotect(uint64_t addr, uint64_t len, int prot);
uint64_t user_memory_mremap(uint64_t old_addr, uint64_t old_size,
                            uint64_t new_size, int flags, uint64_t new_addr);

#endif /* MYKERNEL_USER_MEMORY_H */
