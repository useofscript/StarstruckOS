/*
 * The loader's built-in signature policy. The definitions are generated at
 * build time by `starstruck-boot-sign keys-c` into build/uefi-trusted-keys.c
 * from public key files given in BOOT_PUBKEYS (see the Makefile). Secret keys
 * never enter the repository or the build directory of a release build.
 */
#ifndef STARSTRUCK_UEFI_TRUSTED_KEYS_H
#define STARSTRUCK_UEFI_TRUSTED_KEYS_H

#include <stddef.h>
#include <stdint.h>

#include "boot_verify.h"

extern const struct starstruck_boot_key starstruck_trusted_boot_keys[];
extern const size_t starstruck_trusted_boot_key_count;
/* Oldest security version the loader accepts (until boot state stores it). */
extern const uint32_t starstruck_boot_minimum_svn;
/* Non-zero: refuse unverified kernels even when Secure Boot is off. */
extern const int starstruck_boot_require_signed;

#endif
