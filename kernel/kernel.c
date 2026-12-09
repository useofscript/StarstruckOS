typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned char u8;

#define VGA_MEMORY ((volatile u16*)0xB8000)
#define VGA_WIDTH 80
#define VGA_HEIGHT 25
#define VGA_COLOR 0x0F

static void clear_screen(void)
{
    for (u32 i = 0; i < VGA_WIDTH * VGA_HEIGHT; ++i) {
        VGA_MEMORY[i] = ((u16)VGA_COLOR << 8) | (u16)' ';
    }
}

static void write_string(u32 row, u32 column, const char* text)
{
    while (*text != '\0' && row < VGA_HEIGHT && column < VGA_WIDTH) {
        VGA_MEMORY[row * VGA_WIDTH + column] =
            ((u16)VGA_COLOR << 8) | (u8)*text;
        ++text;
        ++column;
    }
}

void kernel_main(void)
{
    clear_screen();
    write_string(2, 3, "STARSTRUCKOS");
    write_string(4, 3, "Custom bootloader -> protected mode -> C kernel.");
    write_string(6, 3, "The kernel is running without an existing OS kernel.");
    write_string(8, 3, "Next: serial output, interrupts, and memory management.");

    for (;;) {
        __asm__ volatile ("hlt");
    }
}
