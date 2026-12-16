/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Freestanding in-memory ARM32 ELF dynamic symbol lookup (zero libdl). */
#pragma once

#include <stdint.h>

/* Resolve an exported symbol from an already-mapped ELF32 shared library.
 * Returns 0 if not found or invalid ELF. Preserves ARM Thumb bit (bit 0). */
uintptr_t zvl_elf_find_sym(uintptr_t base, const char *name);

/* Find the lowest RX mapping base of a loaded shared library via /proc/self/maps. */
uintptr_t zvl_find_module_base(const char *soname);
