#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "keyboard.h"
static void push(struct starstruck_keyboard *k,uint8_t v){assert(starstruck_keyboard_enqueue(k,v));}
static struct starstruck_keyboard_event next(struct starstruck_keyboard *k){struct starstruck_keyboard_event e;assert(starstruck_keyboard_next_event(k,&e));return e;}
int main(void){
 struct starstruck_keyboard k;struct starstruck_keyboard_event e;uint8_t value;unsigned int i;
 starstruck_keyboard_init(&k);
 push(&k,0x1E);e=next(&k);assert(e.pressed&&e.ascii=='a'&&!e.extended);
 push(&k,0x9E);e=next(&k);assert(!e.pressed&&e.ascii==0);
 push(&k,0x2A);push(&k,0x1E);e=next(&k);assert(e.ascii==0);e=next(&k);assert(e.ascii=='A'&&(e.modifiers&STARSTRUCK_KEYBOARD_MOD_SHIFT));
 push(&k,0x36);push(&k,0xAA);push(&k,0x1E);e=next(&k);assert(e.ascii==0);e=next(&k);assert(e.ascii==0);e=next(&k);assert(e.ascii=='A');
 push(&k,0xB6);(void)next(&k);
 push(&k,0x3A);e=next(&k);assert(e.modifiers&STARSTRUCK_KEYBOARD_MOD_CAPS);
 push(&k,0x1E);e=next(&k);assert(e.ascii=='A');
 push(&k,0xE0);push(&k,0x1D);e=next(&k);assert(e.extended&&e.pressed&&e.ascii==0&&(e.modifiers&STARSTRUCK_KEYBOARD_MOD_CTRL));
 push(&k,0xE0);push(&k,0x9D);e=next(&k);assert(e.extended&&!e.pressed);
 push(&k,0xE1);push(&k,0x1D);push(&k,0x45);push(&k,0xE1);push(&k,0x9D);push(&k,0xC5);assert(!starstruck_keyboard_next_event(&k,&e));
 starstruck_keyboard_init(&k);
 for(i=0;i<STARSTRUCK_KEYBOARD_QUEUE_SIZE-1U;++i)assert(starstruck_keyboard_enqueue(&k,(uint8_t)i));
 assert(!starstruck_keyboard_enqueue(&k,0xFF));assert(k.dropped_scancodes==1U);
 for(i=0;i<STARSTRUCK_KEYBOARD_QUEUE_SIZE-1U;++i)assert(starstruck_keyboard_dequeue(&k,&value));
 assert(!starstruck_keyboard_dequeue(&k,&value));assert(!starstruck_keyboard_enqueue(0,1));assert(!starstruck_keyboard_dequeue(&k,0));
 puts("x86-64 keyboard queue and Set-1 decoder tests passed");return 0;
}
