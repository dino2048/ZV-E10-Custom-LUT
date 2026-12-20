/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Minimal freestanding ELF32 dynamic symbol resolver (zero libdl). */
#pragma once

#include <stdint.h>

/* Resolve a dynamic symbol (SysV DT_HASH or DT_GNU_HASH) in an in-memory ELF32 .so.
 * Returns the runtime address (preserving Thumb bit 0 for Thumb functions), or 0. */
uintptr_t zvl_elf_find_sym(uintptr_t base, const char *name);

/* Locate the base address of a loaded shared object by exact soname in /proc/self/maps
 * (requires r-xp mapping at file offset 0). */
uintptr_t zvl_find_module_base(const char *soname);

/* Scan all r-xp (offset 0) ELF shared objects in /proc/self/maps (excluding
 * libzvc_preload.so) to locate a symbol and report its provider .so base and name. */
uintptr_t zvl_find_sym_in_maps(const char *name, uintptr_t *out_base,
                               char *out_soname, uint32_t out_cap);
