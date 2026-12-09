typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned char u8;

#define VGA_MEMORY ((volatile u16*)0xB8000)
#define VGA_WIDTH 80
#define VGA_HEIGHT 25
#define VGA_COLOR 0x0F
#define COM1 0x3F8

static inline void outb(u16 port, u8 value)
{
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline u8 inb(u16 port)
{
    u8 value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static void serial_init(void)
{
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x03);
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

static void serial_write_char(char value)
{
    while ((inb(COM1 + 5) & 0x20) == 0) {
        __asm__ volatile ("pause");
    }
    outb(COM1, (u8)value);
}

static void serial_write(const char* text)
{
    while (*text != '\0') {
        serial_write_char(*text++);
    }
}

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
    serial_init();
    serial_write("STARSTRUCKOS: kernel online\r\n");

    clear_screen();
    write_string(2, 3, "STARSTRUCKOS");
    write_string(4, 3, "Custom bootloader -> protected mode -> C kernel.");
    write_string(6, 3, "The kernel is running without an existing OS kernel.");
    write_string(8, 3, "COM1 serial diagnostics are now available.");

    serial_write("STARSTRUCKOS: VGA console initialized\r\n");

    for (;;) {
        __asm__ volatile ("hlt");
    }
}
