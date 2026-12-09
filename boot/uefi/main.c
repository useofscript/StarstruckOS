#include <efi.h>
#include <efilib.h>

#define STARSTRUCK_CONFIG_PATH L"\\EFI\\STARSTRUCK\\starstruck.conf"
#define STARSTRUCK_CONFIG_LIMIT 4096U
#define STARSTRUCK_DEFAULT_TIMEOUT 3U
#define STARSTRUCK_MAX_TIMEOUT 30U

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

static UINTN parse_timeout(const CHAR8 *buffer, UINTN size, UINTN fallback)
{
    UINTN offset = 0;

    while (offset < size) {
        UINTN line_start = offset;
        UINTN line_end;
        UINTN cursor;
        UINTN value = 0;

        while (offset < size && buffer[offset] != '\n' && buffer[offset] != '\r') {
            ++offset;
        }
        line_end = offset;

        if (line_end - line_start >= 8U &&
            buffer[line_start] == 't' &&
            buffer[line_start + 1U] == 'i' &&
            buffer[line_start + 2U] == 'm' &&
            buffer[line_start + 3U] == 'e' &&
            buffer[line_start + 4U] == 'o' &&
            buffer[line_start + 5U] == 'u' &&
            buffer[line_start + 6U] == 't' &&
            buffer[line_start + 7U] == '=') {
            cursor = line_start + 8U;
            if (cursor == line_end) {
                return fallback;
            }

            while (cursor < line_end) {
                UINTN digit;
                if (buffer[cursor] < '0' || buffer[cursor] > '9') {
                    return fallback;
                }
                digit = (UINTN)(buffer[cursor] - '0');
                if (value > (STARSTRUCK_MAX_TIMEOUT - digit) / 10U) {
                    return fallback;
                }
                value = value * 10U + digit;
                ++cursor;
            }

            return value <= STARSTRUCK_MAX_TIMEOUT ? value : fallback;
        }

        while (offset < size && (buffer[offset] == '\n' || buffer[offset] == '\r')) {
            ++offset;
        }
    }

    return fallback;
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
    console_write(system_table, L"Continue to boot diagnostics\r\n");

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
        if (!EFI_ERROR(status) && timer_event != NULL) {
            status = uefi_call_wrapper(
                system_table->BootServices->SetTimer,
                3,
                timer_event,
                TimerPeriodic,
                10000000U);
            if (!EFI_ERROR(status)) {
                event_count = 2U;
            } else {
                (void)uefi_call_wrapper(
                    system_table->BootServices->CloseEvent,
                    1,
                    timer_event);
                timer_event = NULL;
            }
        }
    }

    events[0] = system_table->ConIn->WaitForKey;
    if (event_count == 2U) {
        events[1] = timer_event;
    } else {
        remaining = 0U;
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
    CHAR8 config_buffer[STARSTRUCK_CONFIG_LIMIT + 1U];
    UINTN config_size = STARSTRUCK_CONFIG_LIMIT + 1U;
    UINTN timeout = STARSTRUCK_DEFAULT_TIMEOUT;
    UINTN selected_option = 0U;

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
        if (EFI_ERROR(status) || config_size > STARSTRUCK_CONFIG_LIMIT) {
            debug_write("STARSTRUCK UEFI: configuration exceeds size limit or read failed\r\n");
            console_write(system_table, L"Boot configuration is invalid or too large; defaults selected.\r\n");
        } else {
            config_buffer[config_size] = '\0';
            timeout = parse_timeout(config_buffer, config_size, STARSTRUCK_DEFAULT_TIMEOUT);
            debug_write("STARSTRUCK UEFI: bounded configuration read successfully\r\n");
            debug_write("STARSTRUCK UEFI: menu timeout parsed\r\n");
            console_write(system_table, L"Bounded boot configuration read successfully.\r\n");
        }
        (void)uefi_call_wrapper(config->Close, 1, config);
    }

    (void)uefi_call_wrapper(root->Close, 1, root);

    status = show_boot_menu(system_table, timeout, &selected_option);
    if (EFI_ERROR(status)) {
        debug_write("STARSTRUCK UEFI: menu input unavailable; safe diagnostic default selected\r\n");
        selected_option = 0U;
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
