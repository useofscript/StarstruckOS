typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

#define STARSTRUCK_IDT_ENTRIES 32u
#define STARSTRUCK_KERNEL_CODE_SELECTOR 0x08u
#define STARSTRUCK_IDT_INTERRUPT_GATE 0x8Eu
#define STARSTRUCK_DEBUG_PORT 0xE9u

struct __attribute__((packed)) starstruck_idt_gate {
    u16 offset_low;
    u16 selector;
    u8 ist;
    u8 type_attributes;
    u16 offset_middle;
    u32 offset_high;
    u32 reserved;
};

struct __attribute__((packed)) starstruck_idtr {
    u16 limit;
    u64 base;
};

extern void (*const starstruck_isr_stub_table[STARSTRUCK_IDT_ENTRIES])(void);

static struct starstruck_idt_gate starstruck_idt[STARSTRUCK_IDT_ENTRIES]
    __attribute__((aligned(16)));

static inline void debug_write_char(char value)
{
    __asm__ volatile ("outb %0, %1" : : "a"((u8)value), "Nd"((u16)STARSTRUCK_DEBUG_PORT));
}

static void debug_write(const char* text)
{
    while (*text != '\0') {
        debug_write_char(*text++);
    }
}

static void debug_write_hex(u64 value)
{
    static const char digits[] = "0123456789ABCDEF";
    for (u32 shift = 60u;; shift -= 4u) {
        debug_write_char(digits[(value >> shift) & 0x0Fu]);
        if (shift == 0u) {
            break;
        }
    }
}

static void starstruck_idt_set_gate(u32 vector, u64 handler)
{
    struct starstruck_idt_gate* gate = &starstruck_idt[vector];
    gate->offset_low = (u16)(handler & 0xFFFFu);
    gate->selector = STARSTRUCK_KERNEL_CODE_SELECTOR;
    gate->ist = 0u;
    gate->type_attributes = STARSTRUCK_IDT_INTERRUPT_GATE;
    gate->offset_middle = (u16)((handler >> 16) & 0xFFFFu);
    gate->offset_high = (u32)(handler >> 32);
    gate->reserved = 0u;
}

static void starstruck_install_exception_idt(void)
{
    struct starstruck_idtr idtr;
    for (u32 vector = 0u; vector < STARSTRUCK_IDT_ENTRIES; ++vector) {
        starstruck_idt_set_gate(vector, (u64)starstruck_isr_stub_table[vector]);
    }

    idtr.limit = (u16)(sizeof(starstruck_idt) - 1u);
    idtr.base = (u64)starstruck_idt;
    __asm__ volatile ("lidt %0" : : "m"(idtr) : "memory");
}

void starstruck_kernel_early_init(void)
{
    starstruck_install_exception_idt();
    debug_write("STARSTRUCK KERNEL: IDT installed for CPU exceptions 0-31\r\n");
}

__attribute__((noreturn))
void starstruck_exception_panic(u64 vector, u64 error_code)
{
    debug_write("STARSTRUCK KERNEL: exception vector 0x");
    debug_write_hex(vector);
    debug_write(" error 0x");
    debug_write_hex(error_code);
    debug_write("\r\nSTARSTRUCK KERNEL: halted after exception\r\n");

    for (;;) {
        __asm__ volatile ("cli; hlt");
    }
}
