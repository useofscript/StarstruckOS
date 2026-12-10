#include "keyboard.h"

static const uint8_t unshifted[128] = {
 [0x02]='1',[0x03]='2',[0x04]='3',[0x05]='4',[0x06]='5',[0x07]='6',[0x08]='7',[0x09]='8',[0x0A]='9',[0x0B]='0',[0x0C]='-',[0x0D]='=',[0x0E]='\b',[0x0F]='\t',
 [0x10]='q',[0x11]='w',[0x12]='e',[0x13]='r',[0x14]='t',[0x15]='y',[0x16]='u',[0x17]='i',[0x18]='o',[0x19]='p',[0x1A]='[',[0x1B]=']',[0x1C]='\n',
 [0x1E]='a',[0x1F]='s',[0x20]='d',[0x21]='f',[0x22]='g',[0x23]='h',[0x24]='j',[0x25]='k',[0x26]='l',[0x27]=';',[0x28]='\'',[0x29]='`',[0x2B]='\\',
 [0x2C]='z',[0x2D]='x',[0x2E]='c',[0x2F]='v',[0x30]='b',[0x31]='n',[0x32]='m',[0x33]=',',[0x34]='.',[0x35]='/',[0x39]=' '
};
static const uint8_t shifted[128] = {
 [0x02]='!',[0x03]='@',[0x04]='#',[0x05]='$',[0x06]='%',[0x07]='^',[0x08]='&',[0x09]='*',[0x0A]='(',[0x0B]=')',[0x0C]='_',[0x0D]='+',[0x0E]='\b',[0x0F]='\t',
 [0x10]='Q',[0x11]='W',[0x12]='E',[0x13]='R',[0x14]='T',[0x15]='Y',[0x16]='U',[0x17]='I',[0x18]='O',[0x19]='P',[0x1A]='{',[0x1B]='}',[0x1C]='\n',
 [0x1E]='A',[0x1F]='S',[0x20]='D',[0x21]='F',[0x22]='G',[0x23]='H',[0x24]='J',[0x25]='K',[0x26]='L',[0x27]=':',[0x28]='"',[0x29]='~',[0x2B]='|',
 [0x2C]='Z',[0x2D]='X',[0x2E]='C',[0x2F]='V',[0x30]='B',[0x31]='N',[0x32]='M',[0x33]='<',[0x34]='>',[0x35]='?',[0x39]=' '
};

static int is_letter(uint8_t c) { return c >= 'a' && c <= 'z'; }

void starstruck_keyboard_init(struct starstruck_keyboard *k)
{
    uint16_t i;
    if (k == 0) return;
    for (i=0; i<STARSTRUCK_KEYBOARD_QUEUE_SIZE; ++i) k->queue[i]=0;
    k->head=0; k->tail=0; k->dropped_scancodes=0;
    k->left_shift_down=0; k->right_shift_down=0;
    k->left_ctrl_down=0; k->right_ctrl_down=0;
    k->left_alt_down=0; k->right_alt_down=0; k->caps_lock=0;
    k->extended_prefix=0; k->pause_bytes_remaining=0;
}

int starstruck_keyboard_enqueue(struct starstruck_keyboard *k, uint8_t code)
{
    uint16_t head, next;
    if (k == 0) return 0;
    head=k->head;
    next=(uint16_t)((head+1U)&(STARSTRUCK_KEYBOARD_QUEUE_SIZE-1U));
    if (next==k->tail) { ++k->dropped_scancodes; return 0; }
    k->queue[head]=code;
    __asm__ __volatile__("" ::: "memory");
    k->head=next;
    return 1;
}

int starstruck_keyboard_dequeue(struct starstruck_keyboard *k, uint8_t *out)
{
    uint16_t tail;
    if (k==0 || out==0) return 0;
    tail=k->tail;
    if (tail==k->head) return 0;
    __asm__ __volatile__("" ::: "memory");
    *out=k->queue[tail];
    k->tail=(uint16_t)((tail+1U)&(STARSTRUCK_KEYBOARD_QUEUE_SIZE-1U));
    return 1;
}

int starstruck_keyboard_next_event(struct starstruck_keyboard *k, struct starstruck_keyboard_event *out)
{
    uint8_t raw, code, released, extended, mods, ascii;
    if (k==0 || out==0) return 0;
    while (starstruck_keyboard_dequeue(k,&raw)) {
        if (k->pause_bytes_remaining) { --k->pause_bytes_remaining; continue; }
        if (raw==0xE1U) { k->pause_bytes_remaining=5U; k->extended_prefix=0; continue; }
        if (raw==0xE0U) { k->extended_prefix=1U; continue; }
        extended=k->extended_prefix; k->extended_prefix=0;
        released=(uint8_t)((raw&0x80U)!=0U); code=(uint8_t)(raw&0x7FU);
        if (!extended && code==0x2AU) k->left_shift_down=(uint8_t)!released;
        else if (!extended && code==0x36U) k->right_shift_down=(uint8_t)!released;
        else if (code==0x1DU && extended) k->right_ctrl_down=(uint8_t)!released;
        else if (code==0x1DU) k->left_ctrl_down=(uint8_t)!released;
        else if (code==0x38U && extended) k->right_alt_down=(uint8_t)!released;
        else if (code==0x38U) k->left_alt_down=(uint8_t)!released;
        else if (!extended && code==0x3AU && !released) k->caps_lock=(uint8_t)!k->caps_lock;
        mods=0;
        if(k->left_shift_down || k->right_shift_down) mods|=STARSTRUCK_KEYBOARD_MOD_SHIFT;
        if(k->left_ctrl_down || k->right_ctrl_down) mods|=STARSTRUCK_KEYBOARD_MOD_CTRL;
        if(k->left_alt_down || k->right_alt_down) mods|=STARSTRUCK_KEYBOARD_MOD_ALT;
        if(k->caps_lock) mods|=STARSTRUCK_KEYBOARD_MOD_CAPS;
        ascii=0;
        if(!extended && !released) {
            ascii=(k->left_shift_down || k->right_shift_down) ? shifted[code] : unshifted[code];
            if(is_letter(unshifted[code]))
                ascii=((k->left_shift_down || k->right_shift_down) != k->caps_lock) ? shifted[code] : unshifted[code];
        }
        out->scancode=code; out->extended=extended; out->pressed=(uint8_t)!released;
        out->ascii=ascii; out->modifiers=mods;
        return 1;
    }
    return 0;
}
