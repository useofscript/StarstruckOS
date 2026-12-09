#include <efi.h>
#include <efilib.h>
#include "config.h"
#include "elf64.h"
#include "memory_map.h"

#define STARSTRUCK_CONFIG_PATH L"\\EFI\\STARSTRUCK\\starstruck.conf"

static VOID debug_write(const char *text)
{
    while (*text != '\0') {
        __asm__ __volatile__("outb %0, %1" : : "a"(*text), "Nd"(0xE9));
        ++text;
    }
}

static VOID console_write(EFI_SYSTEM_TABLE *system_table, CHAR16 *text)
{
    if (system_table != NULL && system_table->ConOut != NULL) {
        (void)uefi_call_wrapper(
            system_table->ConOut->OutputString,
            2,
            system_table->ConOut,
            text);
    }
}

static VOID console_write_number(EFI_SYSTEM_TABLE *system_table, UINTN value)
{
    CHAR16 digits[11];
    UINTN count = 0;

    do {
        digits[count++] = (CHAR16)(L'0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < 10U);

    while (count > 0U) {
        CHAR16 character[2];
        character[0] = digits[--count];
        character[1] = L'\0';
        console_write(system_table, character);
    }
}


static int uefi_allocate_kernel_pages(
    uint64_t physical_address,
    uint64_t page_count,
    void **mapping,
    void *context)
{
    EFI_BOOT_SERVICES *boot_services = (EFI_BOOT_SERVICES *)context;
    EFI_PHYSICAL_ADDRESS address = (EFI_PHYSICAL_ADDRESS)physical_address;
    EFI_STATUS status;

    if (boot_services == NULL || mapping == NULL ||
        page_count == 0U || page_count > (uint64_t)(~(UINTN)0)) {
        return -1;
    }
    status = uefi_call_wrapper(
        boot_services->AllocatePages,
        4,
        AllocateAddress,
        EfiLoaderData,
        (UINTN)page_count,
        &address);
    if (EFI_ERROR(status) || address != (EFI_PHYSICAL_ADDRESS)physical_address) {
        if (!EFI_ERROR(status)) {
            (void)uefi_call_wrapper(
                boot_services->FreePages, 2, address, (UINTN)page_count);
        }
        return -1;
    }
    *mapping = (void *)(UINTN)address;
    return 0;
}

static VOID uefi_release_kernel_pages(
    uint64_t physical_address,
    uint64_t page_count,
    void *context)
{
    EFI_BOOT_SERVICES *boot_services = (EFI_BOOT_SERVICES *)context;
    if (boot_services != NULL && page_count > 0U) {
        (void)uefi_call_wrapper(
            boot_services->FreePages,
            2,
            (EFI_PHYSICAL_ADDRESS)physical_address,
            (UINTN)page_count);
    }
}

#define STARSTRUCK_MEMORY_MAP_RETRIES 3U
#define STARSTRUCK_MEMORY_MAP_SLACK_DESCRIPTORS 8U

static EFI_STATUS capture_and_validate_memory_map(EFI_BOOT_SERVICES *boot_services, EFI_SYSTEM_TABLE *system_table)
{
    EFI_STATUS status;
    UINTN map_size = 0U, map_key = 0U, descriptor_size = 0U;
    UINT32 descriptor_version = 0U;
    UINTN attempt, allocation_size;
    VOID *raw_map = NULL;
    struct starstruck_memory_map_entry entries[STARSTRUCK_MEMORY_MAP_MAX_ENTRIES];
    size_t entry_count = 0U;

    if (boot_services == NULL || system_table == NULL) return EFI_INVALID_PARAMETER;
    status = uefi_call_wrapper(boot_services->GetMemoryMap, 5, &map_size, NULL, &map_key, &descriptor_size, &descriptor_version);
    if (status != EFI_BUFFER_TOO_SMALL || descriptor_size == 0U ||
        descriptor_size > ((UINTN)~0U) / STARSTRUCK_MEMORY_MAP_SLACK_DESCRIPTORS) {
        debug_write("STARSTRUCK UEFI: initial memory-map size query failed\r\n");
        return EFI_DEVICE_ERROR;
    }

    for (attempt = 0U; attempt < STARSTRUCK_MEMORY_MAP_RETRIES; ++attempt) {
        UINTN slack = descriptor_size * STARSTRUCK_MEMORY_MAP_SLACK_DESCRIPTORS;
        if (map_size > ((UINTN)~0U) - slack) return EFI_OUT_OF_RESOURCES;
        allocation_size = map_size + slack;
        status = uefi_call_wrapper(boot_services->AllocatePool, 3, EfiLoaderData, allocation_size, &raw_map);
        if (EFI_ERROR(status) || raw_map == NULL) return EFI_OUT_OF_RESOURCES;
        map_size = allocation_size;
        status = uefi_call_wrapper(boot_services->GetMemoryMap, 5, &map_size, raw_map, &map_key, &descriptor_size, &descriptor_version);
        if (status == EFI_BUFFER_TOO_SMALL) {
            (void)uefi_call_wrapper(boot_services->FreePool, 1, raw_map);
            raw_map = NULL;
            if (descriptor_size == 0U) return EFI_DEVICE_ERROR;
            continue;
        }
        if (EFI_ERROR(status)) {
            (void)uefi_call_wrapper(boot_services->FreePool, 1, raw_map);
            return status;
        }
        if (starstruck_memory_map_normalize(raw_map, (size_t)map_size, (size_t)descriptor_size, descriptor_version,
                entries, STARSTRUCK_MEMORY_MAP_MAX_ENTRIES, &entry_count) != STARSTRUCK_MEMORY_MAP_OK) {
            debug_write("STARSTRUCK UEFI: firmware memory map failed normalization\r\n");
            (void)uefi_call_wrapper(boot_services->FreePool, 1, raw_map);
            return EFI_COMPROMISED_DATA;
        }
        debug_write("STARSTRUCK UEFI: firmware memory map captured and normalized\r\n");
        console_write(system_table, L"Firmware memory-map ranges validated: ");
        console_write_number(system_table, (UINTN)entry_count);
        console_write(system_table, L".\r\n");
        (void)uefi_call_wrapper(boot_services->FreePool, 1, raw_map);
        return EFI_SUCCESS;
    }
    debug_write("STARSTRUCK UEFI: memory map changed beyond bounded retries\r\n");
    return EFI_BUFFER_TOO_SMALL;
}
static EFI_STATUS stage_default_kernel(
    EFI_FILE_HANDLE root,
    EFI_SYSTEM_TABLE *system_table,
    const struct starstruck_boot_entry *entry)
{
    EFI_STATUS status;
    EFI_FILE_HANDLE kernel_file = NULL;
    CHAR16 path[STARSTRUCK_CONFIG_PATH_SIZE];
    UINTN path_length = 0U;
    UINTN total_size = 0U;
    UINTN buffer_capacity = 0U;
    UINT64 file_size = 0U;
    UINT8 *image = NULL;
    struct starstruck_elf64_plan plan;
    struct starstruck_elf64_loaded_image loaded;
    int load_result;

    if (root == NULL || system_table == NULL ||
        system_table->BootServices == NULL || entry == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    while (path_length < STARSTRUCK_CONFIG_PATH_SIZE &&
           entry->kernel_path[path_length] != '\0') {
        path[path_length] = (CHAR16)(UINT8)entry->kernel_path[path_length];
        ++path_length;
    }
    if (path_length == 0U || path_length >= STARSTRUCK_CONFIG_PATH_SIZE) {
        return EFI_INVALID_PARAMETER;
    }
    path[path_length] = L'\0';

    status = uefi_call_wrapper(
        root->Open, 5, root, &kernel_file, path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(status) || kernel_file == NULL) {
        debug_write("STARSTRUCK UEFI: configured kernel file could not be opened\r\n");
        return EFI_NOT_FOUND;
    }

    status = uefi_call_wrapper(
        kernel_file->SetPosition,
        2,
        kernel_file,
        (UINT64)~0ULL);
    if (!EFI_ERROR(status)) {
        status = uefi_call_wrapper(kernel_file->GetPosition, 2, kernel_file, &file_size);
    }
    if (EFI_ERROR(status) || file_size == 0U ||
        file_size > STARSTRUCK_ELF64_MAX_IMAGE_SIZE ||
        file_size > (UINT64)(~(UINTN)0)) {
        debug_write("STARSTRUCK UEFI: configured kernel file size is invalid or unavailable\r\n");
        (void)uefi_call_wrapper(kernel_file->Close, 1, kernel_file);
        return EFI_LOAD_ERROR;
    }
    buffer_capacity = (UINTN)file_size;
    status = uefi_call_wrapper(kernel_file->SetPosition, 2, kernel_file, 0U);
    if (EFI_ERROR(status)) {
        (void)uefi_call_wrapper(kernel_file->Close, 1, kernel_file);
        return EFI_DEVICE_ERROR;
    }

    status = uefi_call_wrapper(
        system_table->BootServices->AllocatePool,
        3,
        EfiLoaderData,
        buffer_capacity,
        (VOID **)&image);
    if (EFI_ERROR(status) || image == NULL) {
        (void)uefi_call_wrapper(kernel_file->Close, 1, kernel_file);
        return EFI_OUT_OF_RESOURCES;
    }

    while (total_size < buffer_capacity) {
        UINTN chunk_size = buffer_capacity - total_size;
        status = uefi_call_wrapper(
            kernel_file->Read,
            3,
            kernel_file,
            &chunk_size,
            image + total_size);
        if (EFI_ERROR(status) || chunk_size == 0U) {
            break;
        }
        total_size += chunk_size;
    }

    (void)uefi_call_wrapper(kernel_file->Close, 1, kernel_file);
    if (EFI_ERROR(status) || total_size != buffer_capacity) {
        debug_write("STARSTRUCK UEFI: configured kernel read failed or file size changed\r\n");
        (void)uefi_call_wrapper(
            system_table->BootServices->FreePool, 1, image);
        return EFI_LOAD_ERROR;
    }

    if (starstruck_elf64_validate(image, (size_t)total_size, &plan) !=
        STARSTRUCK_ELF64_OK) {
        debug_write("STARSTRUCK UEFI: configured kernel is not a supported ELF64 image\r\n");
        (void)uefi_call_wrapper(
            system_table->BootServices->FreePool, 1, image);
        return EFI_LOAD_ERROR;
    }

    load_result = starstruck_elf64_load(
        image,
        (size_t)total_size,
        &plan,
        uefi_allocate_kernel_pages,
        uefi_release_kernel_pages,
        system_table->BootServices,
        &loaded);
    (void)uefi_call_wrapper(
        system_table->BootServices->FreePool, 1, image);
    if (load_result != STARSTRUCK_ELF64_OK) {
        debug_write("STARSTRUCK UEFI: physical kernel segment allocation failed\r\n");
        return EFI_OUT_OF_RESOURCES;
    }

    debug_write("STARSTRUCK UEFI: kernel image segments staged successfully\r\n");
    status = capture_and_validate_memory_map(system_table->BootServices, system_table);
    if (EFI_ERROR(status)) {
        console_write(system_table, L"Firmware memory map could not be validated; kernel handoff remains disabled.\r\n");
        debug_write("STARSTRUCK UEFI: memory-map capture failed; handoff remains disabled\r\n");
    }
    console_write(system_table, L"Kernel image validated and staged. Segments: ");
    console_write_number(system_table, (UINTN)loaded.segment_count);
    console_write(system_table, L".\r\n");
    console_write(system_table, L"Kernel handoff is not implemented yet.\r\n");

    starstruck_elf64_unload(
        uefi_release_kernel_pages,
        system_table->BootServices,
        &loaded);
    debug_write("STARSTRUCK UEFI: staged kernel memory released; handoff pending\r\n");
    return EFI_SUCCESS;
}

static VOID draw_boot_menu(
    EFI_SYSTEM_TABLE *system_table,
    UINTN selected,
    UINTN remaining,
    BOOLEAN show_countdown)
{
    if (system_table == NULL || system_table->ConOut == NULL) {
        return;
    }

    (void)uefi_call_wrapper(
        system_table->ConOut->ClearScreen,
        1,
        system_table->ConOut);

    console_write(system_table, L"StarstruckOS Boot Manager\r\n");
    console_write(system_table, L"Use Up/Down to select, Enter to confirm.\r\n\r\n");

    console_write(system_table, selected == 0U ? L"> " : L"  ");
    console_write(system_table, L"Load default kernel (handoff pending)\r\n");

    console_write(system_table, selected == 1U ? L"> " : L"  ");
    console_write(system_table, L"Restart computer\r\n");

    console_write(system_table, selected == 2U ? L"> " : L"  ");
    console_write(system_table, L"Power off computer\r\n\r\n");

    if (show_countdown) {
        console_write(system_table, L"Automatic selection in ");
        console_write_number(system_table, remaining);
        console_write(system_table, L" seconds.\r\n");
    } else {
        console_write(system_table, L"Automatic selection disabled.\r\n");
    }
}

static EFI_STATUS show_boot_menu(
    EFI_SYSTEM_TABLE *system_table,
    UINTN timeout,
    UINTN *selected_option)
{
    EFI_STATUS status;
    EFI_EVENT timer_event = NULL;
    EFI_EVENT events[2];
    UINTN event_count = 1U;
    UINTN selected = 0U;
    UINTN remaining = timeout;

    if (system_table == NULL || system_table->BootServices == NULL ||
        system_table->ConIn == NULL || selected_option == NULL) {
        return EFI_UNSUPPORTED;
    }

    if (timeout > 0U) {
        status = uefi_call_wrapper(
            system_table->BootServices->CreateEvent,
            5,
            EVT_TIMER,
            0,
            NULL,
            NULL,
            &timer_event);
        if (EFI_ERROR(status) || timer_event == NULL) {
            return EFI_UNSUPPORTED;
        }

        status = uefi_call_wrapper(
            system_table->BootServices->SetTimer,
            3,
            timer_event,
            TimerPeriodic,
            10000000U);
        if (EFI_ERROR(status)) {
            (void)uefi_call_wrapper(
                system_table->BootServices->CloseEvent,
                1,
                timer_event);
            return status;
        }
        event_count = 2U;
    }

    events[0] = system_table->ConIn->WaitForKey;
    if (event_count == 2U) {
        events[1] = timer_event;
    }

    draw_boot_menu(system_table, selected, remaining, event_count == 2U);
    debug_write("STARSTRUCK UEFI: boot menu displayed\r\n");

    for (;;) {
        UINTN event_index = 0U;

        status = uefi_call_wrapper(
            system_table->BootServices->WaitForEvent,
            3,
            event_count,
            events,
            &event_index);
        if (EFI_ERROR(status)) {
            break;
        }

        if (event_count == 2U && event_index == 1U) {
            if (remaining > 0U) {
                --remaining;
            }
            if (remaining == 0U) {
                selected = 0U;
                debug_write("STARSTRUCK UEFI: boot menu timeout; default entry selected\r\n");
                status = EFI_SUCCESS;
                break;
            }
            draw_boot_menu(system_table, selected, remaining, TRUE);
            continue;
        }

        {
            EFI_INPUT_KEY key;
            status = uefi_call_wrapper(
                system_table->ConIn->ReadKeyStroke,
                2,
                system_table->ConIn,
                &key);
            if (EFI_ERROR(status)) {
                continue;
            }

            if (key.ScanCode == SCAN_UP) {
                selected = selected == 0U ? 2U : selected - 1U;
                draw_boot_menu(system_table, selected, remaining, event_count == 2U);
            } else if (key.ScanCode == SCAN_DOWN) {
                selected = (selected + 1U) % 3U;
                draw_boot_menu(system_table, selected, remaining, event_count == 2U);
            } else if (key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
                status = EFI_SUCCESS;
                break;
            } else if (key.ScanCode == SCAN_ESC) {
                selected = 0U;
                status = EFI_SUCCESS;
                break;
            }
        }
    }

    if (timer_event != NULL) {
        (void)uefi_call_wrapper(
            system_table->BootServices->SetTimer,
            3,
            timer_event,
            TimerCancel,
            0);
        (void)uefi_call_wrapper(
            system_table->BootServices->CloseEvent,
            1,
            timer_event);
    }

    if (EFI_ERROR(status)) {
        return status;
    }

    *selected_option = selected;
    if (selected == 0U) {
        debug_write("STARSTRUCK UEFI: diagnostic entry selected\r\n");
    } else if (selected == 1U) {
        debug_write("STARSTRUCK UEFI: reboot entry selected\r\n");
    } else {
        debug_write("STARSTRUCK UEFI: power-off entry selected\r\n");
    }
    return EFI_SUCCESS;
}

EFI_STATUS efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *system_table)
{
    EFI_STATUS status;
    EFI_LOADED_IMAGE *loaded_image = NULL;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *filesystem = NULL;
    EFI_FILE_HANDLE root = NULL;
    EFI_FILE_HANDLE config = NULL;
    CHAR8 config_buffer[STARSTRUCK_CONFIG_MAX_SIZE + 1U];
    UINTN config_size = STARSTRUCK_CONFIG_MAX_SIZE + 1U;
    UINTN timeout = STARSTRUCK_CONFIG_DEFAULT_TIMEOUT;
    UINTN selected_option = 0U;
    struct starstruck_boot_config parsed_config;
    BOOLEAN config_valid = FALSE;

    InitializeLib(image_handle, system_table);
    debug_write("STARSTRUCK UEFI: application entered\r\n");
    console_write(system_table, L"StarstruckOS UEFI application started.\r\n");

    if (system_table == NULL || system_table->BootServices == NULL) {
        debug_write("STARSTRUCK UEFI: firmware boot services unavailable\r\n");
        return EFI_UNSUPPORTED;
    }

    status = uefi_call_wrapper(
        system_table->BootServices->HandleProtocol,
        3,
        image_handle,
        &LoadedImageProtocol,
        (VOID **)&loaded_image);
    if (EFI_ERROR(status) || loaded_image == NULL) {
        debug_write("STARSTRUCK UEFI: cannot locate loaded-image protocol\r\n");
        console_write(system_table, L"Unable to identify the boot image.\r\n");
        return EFI_LOAD_ERROR;
    }

    status = uefi_call_wrapper(
        system_table->BootServices->HandleProtocol,
        3,
        loaded_image->DeviceHandle,
        &FileSystemProtocol,
        (VOID **)&filesystem);
    if (EFI_ERROR(status) || filesystem == NULL) {
        debug_write("STARSTRUCK UEFI: boot volume filesystem unavailable\r\n");
        console_write(system_table, L"Boot volume filesystem unavailable.\r\n");
        return EFI_UNSUPPORTED;
    }

    status = uefi_call_wrapper(filesystem->OpenVolume, 2, filesystem, &root);
    if (EFI_ERROR(status) || root == NULL) {
        debug_write("STARSTRUCK UEFI: cannot open boot volume\r\n");
        console_write(system_table, L"Unable to open the boot volume.\r\n");
        return EFI_DEVICE_ERROR;
    }

    status = uefi_call_wrapper(
        root->Open,
        5,
        root,
        &config,
        STARSTRUCK_CONFIG_PATH,
        EFI_FILE_MODE_READ,
        0);
    if (EFI_ERROR(status) || config == NULL) {
        debug_write("STARSTRUCK UEFI: configuration not found; defaults selected\r\n");
        console_write(system_table, L"Boot configuration not found; using safe defaults.\r\n");
    } else {
        status = uefi_call_wrapper(config->Read, 3, config, &config_size, config_buffer);
        if (EFI_ERROR(status) || config_size > STARSTRUCK_CONFIG_MAX_SIZE) {
            debug_write("STARSTRUCK UEFI: configuration exceeds size limit or read failed\r\n");
            console_write(system_table, L"Boot configuration is invalid or too large; defaults selected.\r\n");
        } else {
            config_buffer[config_size] = '\0';
            debug_write("STARSTRUCK UEFI: bounded configuration read successfully\r\n");
            if (starstruck_config_parse(
                    (const char *)config_buffer,
                    (size_t)config_size,
                    &parsed_config) == STARSTRUCK_CONFIG_OK) {
                timeout = (UINTN)parsed_config.timeout;
                config_valid = TRUE;
                debug_write("STARSTRUCK UEFI: configuration parsed successfully\r\n");
                console_write(system_table, L"Boot configuration validated successfully.\r\n");
            } else {
                debug_write("STARSTRUCK UEFI: configuration invalid; safe defaults selected\r\n");
                console_write(system_table, L"Boot configuration invalid; using safe defaults.\r\n");
            }
        }
        (void)uefi_call_wrapper(config->Close, 1, config);
    }

    status = show_boot_menu(system_table, timeout, &selected_option);
    if (EFI_ERROR(status)) {
        debug_write("STARSTRUCK UEFI: menu input unavailable; safe diagnostic default selected\r\n");
        selected_option = 0U;
    }

    if (selected_option == 0U && config_valid &&
        parsed_config.default_entry < parsed_config.entry_count) {
        status = stage_default_kernel(
            root,
            system_table,
            &parsed_config.entries[parsed_config.default_entry]);
        if (EFI_ERROR(status)) {
            console_write(system_table, L"Kernel staging failed; continuing to diagnostics.\r\n");
            debug_write("STARSTRUCK UEFI: kernel staging failed; diagnostic fallback selected\\r\\n");
        }
    }

    if (root != NULL) {
        (void)uefi_call_wrapper(root->Close, 1, root);
    }

    if (selected_option == 1U) {
        console_write(system_table, L"Restarting computer.\r\n");
        (void)uefi_call_wrapper(
            system_table->RuntimeServices->ResetSystem,
            4,
            EfiResetCold,
            EFI_SUCCESS,
            0,
            NULL);
        return EFI_DEVICE_ERROR;
    }

    if (selected_option == 2U) {
        console_write(system_table, L"Powering off computer.\r\n");
        (void)uefi_call_wrapper(
            system_table->RuntimeServices->ResetSystem,
            4,
            EfiResetShutdown,
            EFI_SUCCESS,
            0,
            NULL);
        return EFI_DEVICE_ERROR;
    }

    console_write(system_table, L"StarstruckOS UEFI diagnostic foundation test complete.\r\n");
    debug_write("STARSTRUCK UEFI: foundation milestone complete\r\n");
    (void)uefi_call_wrapper(system_table->BootServices->Stall, 1, 10000000U);
    return EFI_SUCCESS;
}
