#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "ps2.h"
struct fake {
 uint8_t status,data,config,write_config;
 unsigned int reads;
};
static int rs(void *p,uint8_t *v){struct fake*f=p;++f->reads;*v=f->status;return 1;}
static int rd(void *p,uint8_t *v){struct fake*f=p;*v=f->data;f->status&=(uint8_t)~1U;return 1;}
static int wc(void *p,uint8_t v){struct fake*f=p;f->status&=(uint8_t)~2U;if(v==0x20U){f->data=f->config;f->status|=1U;}else if(v==0x60U){f->write_config=1U;}return 1;}
static int wd(void *p,uint8_t v){struct fake*f=p;f->status&=(uint8_t)~2U;if(f->write_config){f->config=v;f->write_config=0U;}return 1;}
int main(void){struct fake f={0,0,0x60U,0U,0};struct starstruck_ps2_io io={&f,rs,rd,wc,wd};struct starstruck_ps2_controller controller={0,0};
 assert(starstruck_ps2_wait_input_empty(&io));
 assert(!starstruck_ps2_wait_output_full(&io));
 f.status=2;assert(!starstruck_ps2_wait_input_empty(&io));assert(f.reads>=STARSTRUCK_PS2_POLL_LIMIT);
 f.status=1;assert(starstruck_ps2_wait_output_full(&io));
 assert(!starstruck_ps2_wait_input_empty(0));assert(!starstruck_ps2_keyboard_command(&io,0xF4));
 f.status=0U;f.config=0x60U;
 assert(starstruck_ps2_set_device_irqs(&io,&controller,1,1));
 assert(f.config==0x43U && controller.configuration==0x43U);
 assert(starstruck_ps2_set_device_irqs(&io,&controller,1,0));
 assert(f.config==0x61U && controller.configuration==0x61U);
 assert(!starstruck_ps2_set_device_irqs(0,&controller,1,1));
 assert(!starstruck_ps2_set_device_irqs(&io,0,1,1));
 puts("x86-64 PS/2 bounded polling tests passed");return 0;}
