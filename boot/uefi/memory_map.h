#ifndef STARSTRUCK_UEFI_MEMORY_MAP_H
#define STARSTRUCK_UEFI_MEMORY_MAP_H

#include <stddef.h>
#include <stdint.h>
#include "../include/boot_info.h"

#define STARSTRUCK_UEFI_MEMORY_DESCRIPTOR_VERSION 1U
#define STARSTRUCK_UEFI_MEMORY_DESCRIPTOR_MIN_SIZE 40U
#define STARSTRUCK_MEMORY_MAP_MAX_ENTRIES 256U
#define STARSTRUCK_UEFI_PAGE_SIZE 4096ULL

enum starstruck_memory_map_result {
    STARSTRUCK_MEMORY_MAP_OK = 0,
    STARSTRUCK_MEMORY_MAP_ERROR_ARGUMENT = 1,
    STARSTRUCK_MEMORY_MAP_ERROR_VERSION = 2,
    STARSTRUCK_MEMORY_MAP_ERROR_SIZE = 3,
    STARSTRUCK_MEMORY_MAP_ERROR_LIMIT = 4,
    STARSTRUCK_MEMORY_MAP_ERROR_RANGE = 5,
    STARSTRUCK_MEMORY_MAP_ERROR_ORDER = 6
};

/*
 * Sort raw UEFI memory descriptors by physical start address, in place.
 * The UEFI specification does not promise that GetMemoryMap returns them in
 * order, and some firmware does not (OVMF with SMM and Secure Boot, for
 * one), while normalization needs them in order. Sorting moves whole
 * descriptors only and keeps equal starts in their firmware order, so a
 * real overlap is still refused by normalization. Same argument rules as
 * starstruck_memory_map_normalize; changes nothing on an error.
 */
enum starstruck_memory_map_result starstruck_memory_map_sort(
    void *raw_map,
    size_t raw_size,
    size_t descriptor_size);

/*
 * Normalize UEFI memory descriptors into the fixed-width StarstruckOS ABI.
 * The input is the firmware byte buffer, descriptor stride, and descriptor
 * version returned by GetMemoryMap. Output capacity is measured in entries.
 */
enum starstruck_memory_map_result starstruck_memory_map_normalize(
    const void *raw_map,
    size_t raw_size,
    size_t descriptor_size,
    uint32_t descriptor_version,
    struct starstruck_memory_map_entry *output,
    size_t output_capacity,
    size_t *output_count);

#endif
