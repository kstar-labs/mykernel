/* Linux x86_64 initial stack: argc, argv, envp, auxv and strings. */
#include "user_stack.h"

#include "km.h"
#include "user_space.h"

#define AT_NULL 0U
#define AT_PHDR 3U
#define AT_PHENT 4U
#define AT_PHNUM 5U
#define AT_PAGESZ 6U
#define AT_BASE 7U
#define AT_FLAGS 8U
#define AT_ENTRY 9U
#define AT_UID 11U
#define AT_EUID 12U
#define AT_GID 13U
#define AT_EGID 14U
#define AT_PLATFORM 15U
#define AT_CLKTCK 17U
#define AT_SECURE 23U
#define AT_RANDOM 25U
#define AT_EXECFN 31U

#define STACK_LOW (USER_STACK_TOP - (uint64_t)USER_STACK_PAGES * KM_PAGE_SIZE)

struct stack_builder {
    uint64_t sp;
    bool ok;
};

static bool stack_push_bytes(struct stack_builder *b, const void *data,
                             size_t len)
{
    if (!b->ok || len > b->sp - STACK_LOW) {
        b->ok = false;
        return false;
    }
    b->sp -= len;
    if (!user_space_copy_to_user((void *)(uintptr_t)b->sp, data, len)) {
        b->ok = false;
        return false;
    }
    return true;
}

static bool stack_push_u64(struct stack_builder *b, uint64_t value)
{
    return stack_push_bytes(b, &value, sizeof(value));
}

static bool stack_push_string(struct stack_builder *b, const char *s,
                              uint64_t *out_va)
{
    size_t len = 0U;

    if (s == NULL) {
        b->ok = false;
        return false;
    }
    while (s[len] != '\0')
        len++;
    len++;
    if (!stack_push_bytes(b, s, len))
        return false;
    *out_va = b->sp;
    return true;
}

bool user_stack_build(const char *const argv[], const char *const envp[],
                      uint64_t entry, uint64_t phdr, uint16_t phnum,
                      uint64_t *out_rsp)
{
    struct auxv_pair {
        uint64_t type;
        uint64_t value;
    } auxv[20];
    uint64_t argv_va[8];
    uint64_t envp_va[16];
    uint64_t platform_va;
    uint64_t random_va;
    uint64_t frame_qwords;
    uint64_t frame_size;
    uint64_t pad;
    uint64_t random_bytes[2] = {
        0x243F6A8885A308D3ULL,
        0x13198A2E03707344ULL,
    };
    struct stack_builder b = { .sp = USER_STACK_TOP, .ok = true };
    size_t argc = 0U;
    size_t envc = 0U;
    size_t auxc = 0U;

    if (argv == NULL || envp == NULL || out_rsp == NULL || phnum == 0U)
        return false;
    while (argv[argc] != NULL) {
        if (argc == sizeof(argv_va) / sizeof(argv_va[0]))
            return false;
        argc++;
    }
    while (envp[envc] != NULL) {
        if (envc == sizeof(envp_va) / sizeof(envp_va[0]))
            return false;
        envc++;
    }
    if (argc == 0U)
        return false;

    for (size_t i = 0U; i < envc; i++) {
        if (!stack_push_string(&b, envp[i], &envp_va[i]))
            return false;
    }
    for (size_t i = 0U; i < argc; i++) {
        if (!stack_push_string(&b, argv[i], &argv_va[i]))
            return false;
    }
    if (!stack_push_string(&b, "x86_64", &platform_va))
        return false;
    if (!stack_push_bytes(&b, random_bytes, sizeof(random_bytes)))
        return false;
    random_va = b.sp;

    auxv[auxc++] = (struct auxv_pair){ AT_PHDR, phdr };
    auxv[auxc++] = (struct auxv_pair){ AT_PHENT, 56U };
    auxv[auxc++] = (struct auxv_pair){ AT_PHNUM, phnum };
    auxv[auxc++] = (struct auxv_pair){ AT_PAGESZ, KM_PAGE_SIZE };
    auxv[auxc++] = (struct auxv_pair){ AT_BASE, 0U };
    auxv[auxc++] = (struct auxv_pair){ AT_FLAGS, 0U };
    auxv[auxc++] = (struct auxv_pair){ AT_ENTRY, entry };
    auxv[auxc++] = (struct auxv_pair){ AT_UID, 0U };
    auxv[auxc++] = (struct auxv_pair){ AT_EUID, 0U };
    auxv[auxc++] = (struct auxv_pair){ AT_GID, 0U };
    auxv[auxc++] = (struct auxv_pair){ AT_EGID, 0U };
    auxv[auxc++] = (struct auxv_pair){ AT_PLATFORM, platform_va };
    auxv[auxc++] = (struct auxv_pair){ AT_CLKTCK, 100U };
    auxv[auxc++] = (struct auxv_pair){ AT_SECURE, 0U };
    auxv[auxc++] = (struct auxv_pair){ AT_RANDOM, random_va };
    auxv[auxc++] = (struct auxv_pair){ AT_EXECFN, argv_va[0] };
    auxv[auxc++] = (struct auxv_pair){ AT_NULL, 0U };
    if (auxc > sizeof(auxv) / sizeof(auxv[0]))
        return false;

    frame_qwords = 1U + (uint64_t)(argc + 1U) + (uint64_t)(envc + 1U) +
                   2U * (uint64_t)auxc;
    frame_size = frame_qwords * sizeof(uint64_t);
    if (frame_size > b.sp - STACK_LOW)
        return false;
    pad = (b.sp - frame_size) & 15ULL;
    if (pad != 0U && !stack_push_bytes(&b, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", (size_t)pad))
        return false;

    for (size_t i = auxc; i > 0U; i--) {
        if (!stack_push_u64(&b, auxv[i - 1U].value) ||
            !stack_push_u64(&b, auxv[i - 1U].type))
            return false;
    }
    if (!stack_push_u64(&b, 0U))
        return false;
    for (size_t i = envc; i > 0U; i--) {
        if (!stack_push_u64(&b, envp_va[i - 1U]))
            return false;
    }
    if (!stack_push_u64(&b, 0U))
        return false;
    for (size_t i = argc; i > 0U; i--) {
        if (!stack_push_u64(&b, argv_va[i - 1U]))
            return false;
    }
    if (!stack_push_u64(&b, (uint64_t)argc) || !b.ok ||
        (b.sp & 15ULL) != 0U)
        return false;
    *out_rsp = b.sp;
    return true;
}
