/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Freestanding in-memory ARM32 ELF dynamic symbol resolver (SysV DT_HASH + DT_GNU_HASH). */
#include "zl_elf.h"

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} ZvlElf32Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} ZvlElf32Phdr;

typedef struct {
    int32_t  d_tag;
    uint32_t d_val;
} ZvlElf32Dyn;

typedef struct {
    uint32_t st_name;
    uint32_t st_value;
    uint32_t st_size;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
} ZvlElf32Sym;

#define PT_LOAD      1u
#define PT_DYNAMIC   2u
#define DT_NULL      0
#define DT_HASH      4
#define DT_STRTAB    5
#define DT_SYMTAB    6
#define DT_GNU_HASH  0x6ffffef5

static int zl_streq(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static uint32_t sysv_hash(const char *s)
{
    uint32_t h = 0u, g;
    while (*s) {
        h = (h << 4) + (uint8_t)*s++;
        g = h & 0xf0000000u;
        if (g) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

static uint32_t gnu_hash(const char *s)
{
    uint32_t h = 5381u;
    while (*s) h = (h << 5) + h + (uint8_t)*s++;
    return h;
}

static uintptr_t rebase_ptr(uintptr_t load_bias, uint32_t val)
{
    if (!val) return 0u;
    /* On Linux glibc ld.so, dynamic pointers in shared libraries may already
     * be relocated to absolute addresses or remain relative to load_bias. */
    if (load_bias && val < load_bias)
        return load_bias + val;
    return (uintptr_t)val;
}

uintptr_t zvl_elf_find_sym(uintptr_t base, const char *name)
{
    if (!base || !name) return 0u;
    const ZvlElf32Ehdr *eh = (const ZvlElf32Ehdr *)base;
    if (eh->e_ident[0] != 0x7fu || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L'  || eh->e_ident[3] != 'F' ||
        eh->e_ident[4] != 1u   || eh->e_phentsize < sizeof(ZvlElf32Phdr)) {
        return 0u;
    }

    const ZvlElf32Phdr *ph = (const ZvlElf32Phdr *)(base + eh->e_phoff);
    uintptr_t load_bias = base;
    int have_load = 0;
    const ZvlElf32Dyn *dyn = 0;

    /* Pass 1: find the first PT_LOAD (preferring p_offset == 0) to establish load_bias
     * reliably even if PT_DYNAMIC precedes PT_LOAD or first PT_LOAD has p_vaddr == 0. */
    for (uint16_t i = 0; i < eh->e_phnum; ++i) {
        if (ph[i].p_type == PT_LOAD && ph[i].p_offset == 0u) {
            load_bias = base - ph[i].p_vaddr;
            have_load = 1;
            break;
        }
    }
    if (!have_load) {
        for (uint16_t i = 0; i < eh->e_phnum; ++i) {
            if (ph[i].p_type == PT_LOAD) {
                load_bias = base - ph[i].p_vaddr;
                have_load = 1;
                break;
            }
        }
    }
    if (!have_load) return 0u;
    /* Pass 2: locate PT_DYNAMIC using established load_bias. */
    for (uint16_t i = 0; i < eh->e_phnum; ++i) {
        if (ph[i].p_type == PT_DYNAMIC) {
            dyn = (const ZvlElf32Dyn *)(load_bias + ph[i].p_vaddr);
            break;
        }
    }
    if (!dyn) return 0u;

    const ZvlElf32Sym *symtab = 0;
    const char *strtab = 0;
    const uint32_t *hash_tbl = 0;
    const uint32_t *gnu_tbl = 0;

    for (const ZvlElf32Dyn *d = dyn; d->d_tag != DT_NULL; ++d) {
        if (d->d_tag == DT_SYMTAB)
            symtab = (const ZvlElf32Sym *)rebase_ptr(load_bias, d->d_val);
        else if (d->d_tag == DT_STRTAB)
            strtab = (const char *)rebase_ptr(load_bias, d->d_val);
        else if (d->d_tag == DT_HASH)
            hash_tbl = (const uint32_t *)rebase_ptr(load_bias, d->d_val);
        else if (d->d_tag == DT_GNU_HASH)
            gnu_tbl = (const uint32_t *)rebase_ptr(load_bias, d->d_val);
    }
    if (!symtab || !strtab) return 0u;

    if (hash_tbl) {
        uint32_t nbuckets = hash_tbl[0];
        uint32_t nchains = hash_tbl[1];
        if (nbuckets && nchains) {
            const uint32_t *buckets = &hash_tbl[2];
            const uint32_t *chains = &hash_tbl[2 + nbuckets];
            uint32_t idx = buckets[sysv_hash(name) % nbuckets];
            for (uint32_t guard = 0; idx != 0u && idx < nchains && guard < nchains; ++guard) {
                const ZvlElf32Sym *s = &symtab[idx];
                if (s->st_shndx != 0u && s->st_value != 0u &&
                    zl_streq(strtab + s->st_name, name)) {
                    return load_bias + s->st_value;
                }
                idx = chains[idx];
            }
        }
    }

    if (gnu_tbl) {
        uint32_t nbuckets   = gnu_tbl[0];
        uint32_t symoffset  = gnu_tbl[1];
        uint32_t bloom_size = gnu_tbl[2];
        if (nbuckets && bloom_size) {
            const uint32_t *buckets = &gnu_tbl[4 + bloom_size];
            const uint32_t *chains  = &buckets[nbuckets];
            uint32_t h = gnu_hash(name);
            uint32_t idx = buckets[h % nbuckets];
            if (idx >= symoffset) {
                for (uint32_t guard = 0; guard < 65536u; ++guard, ++idx) {
                    uint32_t ch = chains[idx - symoffset];
                    if ((ch | 1u) == (h | 1u)) {
                        const ZvlElf32Sym *s = &symtab[idx];
                        if (s->st_shndx != 0u && s->st_value != 0u &&
                            zl_streq(strtab + s->st_name, name)) {
                            return load_bias + s->st_value;
                        }
                    }
                    if (ch & 1u) break;
                }
            }
        }
    }

    return 0u;
}

#if defined(__arm__) && !defined(ZVL_HOST_TEST)
static inline long elf_sc3(long n, long a, long b, long c)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

uintptr_t zvl_find_module_base(const char *soname)
{
    if (!soname || !*soname) return 0u;
    uint32_t nlen = 0u;
    while (soname[nlen]) ++nlen;

    long fd = elf_sc3(5, (long)"/proc/self/maps", 0, 0);
    if (fd < 0) return 0u;

    char buf[512];
    uint32_t line_addr = 0u, found = 0u;
    int col = 0;
    char perm[4] = {0, 0, 0, 0};
    int perm_idx = 0, off_nonzero = 0, saw_off = 0, in_path = 0;
    char tail[64];
    uint32_t tail_len = 0u;

    for (;;) {
        long n = elf_sc3(3, fd, (long)buf, (long)sizeof(buf));
        if (n <= 0) break;
        for (long i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\n') {
                if (perm[0] == 'r' && perm[2] == 'x' && saw_off && !off_nonzero &&
                    tail_len == nlen) {
                    int eq = 1;
                    for (uint32_t k = 0; k < nlen; ++k) {
                        if (tail[k] != soname[k]) { eq = 0; break; }
                    }
                    if (eq) {
                        found = line_addr;
                        goto done;
                    }
                }
                line_addr = 0u;
                col = 0;
                perm[0] = perm[1] = perm[2] = perm[3] = 0;
                perm_idx = 0;
                off_nonzero = 0;
                saw_off = 0;
                in_path = 0;
                tail_len = 0u;
                continue;
            }
            if (col == 0) {
                if (c >= '0' && c <= '9')
                    line_addr = (line_addr << 4) | (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'A' + 10);
                else
                    col = 1;
            } else if (col == 1) {
                if (c == ' ') col = 2;
            } else if (col == 2) {
                if (c == ' ') col = 3;
                else if (perm_idx < 4) perm[perm_idx++] = c;
            } else if (col == 3) {
                if (c == ' ') col = 4;
                else {
                    saw_off = 1;
                    if (c != '0') off_nonzero = 1;
                }
            } else {
                if (c == '/') {
                    in_path = 1;
                    tail_len = 0u;
                } else if (in_path) {
                    if (tail_len < sizeof(tail)) tail[tail_len++] = c;
                    else tail_len = (uint32_t)sizeof(tail) + 1u;
                }
            }
        }
    }
done:
    elf_sc3(6, fd, 0, 0);
    return (uintptr_t)found;
}

uintptr_t zvl_find_sym_in_maps(const char *name, uintptr_t *out_base,
                               char *out_soname, uint32_t out_cap)
{
    if (out_base) *out_base = 0u;
    if (out_soname && out_cap) out_soname[0] = '\0';
    if (!name || !*name) return 0u;

    long fd = elf_sc3(5, (long)"/proc/self/maps", 0, 0);
    if (fd < 0) return 0u;

    char buf[512];
    uint32_t line_addr = 0u;
    uintptr_t found_sym = 0u;
    int col = 0, perm_idx = 0, off_nonzero = 0, saw_off = 0, in_path = 0;
    char perm[4] = {0, 0, 0, 0};
    char tail[64];
    uint32_t tail_len = 0u;

    for (;;) {
        long n = elf_sc3(3, fd, (long)buf, (long)sizeof(buf));
        if (n <= 0) break;
        for (long i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\n') {
                if (perm[0] == 'r' && perm[2] == 'x' && saw_off && !off_nonzero &&
                    tail_len > 3u && tail_len < sizeof(tail)) {
                    tail[tail_len] = '\0';
                    if (!zl_streq(tail, "libzvc_preload.so")) {
                        uintptr_t sym = zvl_elf_find_sym((uintptr_t)line_addr, name);
                        if (sym) {
                            found_sym = sym;
                            if (out_base) *out_base = (uintptr_t)line_addr;
                            if (out_soname && out_cap) {
                                uint32_t k = 0;
                                for (; k + 1u < out_cap && k < tail_len; ++k)
                                    out_soname[k] = tail[k];
                                out_soname[k] = '\0';
                            }
                            goto done;
                        }
                    }
                }
                line_addr = 0u;
                col = 0;
                perm[0] = perm[1] = perm[2] = perm[3] = 0;
                perm_idx = 0;
                off_nonzero = 0;
                saw_off = 0;
                in_path = 0;
                tail_len = 0u;
                continue;
            }
            if (col == 0) {
                if (c >= '0' && c <= '9')
                    line_addr = (line_addr << 4) | (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'A' + 10);
                else
                    col = 1;
            } else if (col == 1) {
                if (c == ' ') col = 2;
            } else if (col == 2) {
                if (c == ' ') col = 3;
                else if (perm_idx < 4) perm[perm_idx++] = c;
            } else if (col == 3) {
                if (c == ' ') col = 4;
                else {
                    saw_off = 1;
                    if (c != '0') off_nonzero = 1;
                }
            } else {
                if (c == '/') {
                    in_path = 1;
                    tail_len = 0u;
                } else if (in_path) {
                    if (tail_len + 1u < sizeof(tail)) tail[tail_len++] = c;
                    else tail_len = (uint32_t)sizeof(tail);
                }
            }
        }
    }
done:
    elf_sc3(6, fd, 0, 0);
    return found_sym;
}
#else
uintptr_t zvl_find_module_base(const char *soname)
{
    (void)soname;
    return 0u;
}
uintptr_t zvl_find_sym_in_maps(const char *name, uintptr_t *out_base,
                               char *out_soname, uint32_t out_cap)
{
    (void)name;
    if (out_base) *out_base = 0u;
    if (out_soname && out_cap) out_soname[0] = '\0';
    return 0u;
}
#endif
