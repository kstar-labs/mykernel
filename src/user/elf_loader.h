#ifndef MYKERNEL_ELF_LOADER_H
#define MYKERNEL_ELF_LOADER_H

#include "ktypes.h"

bool elf_load_user_image(const void *image, size_t image_size,
                         uint64_t *out_entry, uint64_t *out_phdr,
                         uint16_t *out_phnum);

#endif /* MYKERNEL_ELF_LOADER_H */
