#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "ps2.h"
struct fake { uint8_t status,data; unsigned int reads; };
static int rs(void *p,uint8_t *v){struct fake*f=p;++f->reads;*v=f->status;return 1;}
static int rd(void *p,uint8_t *v){struct fake*f=p;*v=f->data;f->status&=(uint8_t)~1U;return 1;}
static int wc(void *p,uint8_t v){struct fake*f=p;(void)v;f->status&=(uint8_t)~2U;return 1;}
static int wd(void *p,uint8_t v){struct fake*f=p;(void)v;f->status&=(uint8_t)~2U;return 1;}
int main(void){struct fake f={0,0,0};struct starstruck_ps2_io io={&f,rs,rd,wc,wd};
 assert(starstruck_ps2_wait_input_empty(&io));
 assert(!starstruck_ps2_wait_output_full(&io));
 f.status=2;assert(!starstruck_ps2_wait_input_empty(&io));assert(f.reads>=STARSTRUCK_PS2_POLL_LIMIT);
 f.status=1;assert(starstruck_ps2_wait_output_full(&io));
 assert(!starstruck_ps2_wait_input_empty(0));assert(!starstruck_ps2_keyboard_command(&io,0xF4));
 puts("x86-64 PS/2 bounded polling tests passed");return 0;}
