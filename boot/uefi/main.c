#include <efi.h>
#include <efilib.h>

#define STARSTRUCK_CONFIG_PATH L"\\EFI\\STARSTRUCK\\starstruck.conf"
#define STARSTRUCK_CONFIG_LIMIT 4096U

static VOID debug_write(const CHAR8 *text)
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

EFI_STATUS efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *system_table)
{
    EFI_STATUS status;
    EFI_LOADED_IMAGE *loaded_image = NULL;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *filesystem = NULL;
    EFI_FILE_HANDLE root = NULL;
    EFI_FILE_HANDLE config = NULL;
    CHAR8 config_buffer[STARSTRUCK_CONFIG_LIMIT + 1U];
    UINTN config_size = STARSTRUCK_CONFIG_LIMIT + 1U;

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
            console_write(system_table, L"Boot configuration is invalid or too large.\r\n");
        } else {
            config_buffer[config_size] = '\0';
            debug_write("STARSTRUCK UEFI: bounded configuration read successfully\r\n");
            console_write(system_table, L"Bounded boot configuration read successfully.\r\n");
        }
        (void)uefi_call_wrapper(config->Close, 1, config);
    }

    (void)uefi_call_wrapper(root->Close, 1, root);
    console_write(system_table, L"StarstruckOS UEFI foundation test complete.\r\n");
    debug_write("STARSTRUCK UEFI: foundation milestone complete\r\n");
    (void)uefi_call_wrapper(system_table->BootServices->Stall, 1, 10000000U);
    return EFI_SUCCESS;
}
