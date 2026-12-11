#include "ps2.h"

static int valid(const struct starstruck_ps2_io *io)
{
 return io && io->read_status && io->read_data && io->write_command && io->write_data;
}
int starstruck_ps2_wait_input_empty(const struct starstruck_ps2_io *io)
{
 uint32_t i; uint8_t status;
 if(!valid(io)) return 0;
 for(i=0;i<STARSTRUCK_PS2_POLL_LIMIT;++i) {
  if(!io->read_status(io->context,&status)) return 0;
  if((status&0x02U)==0U) return 1;
 }
 return 0;
}
int starstruck_ps2_wait_output_full(const struct starstruck_ps2_io *io)
{
 uint32_t i; uint8_t status;
 if(!valid(io)) return 0;
 for(i=0;i<STARSTRUCK_PS2_POLL_LIMIT;++i) {
  if(!io->read_status(io->context,&status)) return 0;
  if((status&0x01U)!=0U) return 1;
 }
 return 0;
}
static int command(const struct starstruck_ps2_io *io,uint8_t value)
{ return starstruck_ps2_wait_input_empty(io) && io->write_command(io->context,value); }
static int write_data(const struct starstruck_ps2_io *io,uint8_t value)
{ return starstruck_ps2_wait_input_empty(io) && io->write_data(io->context,value); }
static int read_data(const struct starstruck_ps2_io *io,uint8_t *value)
{ return starstruck_ps2_wait_output_full(io) && io->read_data(io->context,value); }
int starstruck_ps2_keyboard_command(const struct starstruck_ps2_io *io,uint8_t value)
{
 uint8_t response; unsigned int attempt;
 if(!valid(io)) return 0;
 for(attempt=0;attempt<3U;++attempt) {
  if(!write_data(io,value) || !read_data(io,&response)) return 0;
  if(response==STARSTRUCK_PS2_ACK) return 1;
  if(response!=STARSTRUCK_PS2_RESEND) return 0;
 }
 return 0;
}
int starstruck_ps2_initialize_keyboard(const struct starstruck_ps2_io *io,struct starstruck_ps2_controller *controller)
{
 uint8_t value,response,status; unsigned int drained;
 if(!valid(io)||!controller) return 0;
 controller->initialized=0;
 if(!command(io,0xADU)||!command(io,0xA7U)) return 0;
 for(drained=0;drained<16U;++drained) {
  if(!io->read_status(io->context,&status)) return 0;
  if((status&1U)==0U) break;
  if(!io->read_data(io->context,&response)) return 0;
 }
 if(drained==16U) return 0;
 if(!command(io,0xAAU)||!read_data(io,&response)||response!=0x55U) return 0;
 if(!command(io,0xABU)||!read_data(io,&response)||response!=0x00U) return 0;
 if(!command(io,0x20U)||!read_data(io,&value)) return 0;
 /* Keep controller IRQs off, enable Set-1 translation, and enable port one. */
 value=(uint8_t)((value&~0x13U)|0x60U);
 if(!command(io,0x60U)||!write_data(io,value)||!command(io,0xAEU)) return 0;
 /* Set the device to Set 2 but leave scanning disabled until an event loop exists. */
 if(!starstruck_ps2_keyboard_command(io,0xF5U)||
    !starstruck_ps2_keyboard_command(io,0xF0U)||
    !starstruck_ps2_keyboard_command(io,0x02U)) return 0;
 controller->configuration=value;
 controller->initialized=1U;
 return 1;
}

int starstruck_ps2_set_device_irqs(
    const struct starstruck_ps2_io *io,
    struct starstruck_ps2_controller *controller,
    int keyboard_enabled,
    int mouse_enabled)
{
    uint8_t configuration;

    if (!valid(io) || controller == 0)
        return 0;
    if (!command(io, 0x20U) || !read_data(io, &configuration))
        return 0;

    configuration = (uint8_t)(configuration & (uint8_t)~0x23U);
    if (keyboard_enabled)
        configuration = (uint8_t)(configuration | 0x01U);
    if (mouse_enabled)
        configuration = (uint8_t)(configuration | 0x02U);
    if (mouse_enabled)
        configuration = (uint8_t)(configuration & (uint8_t)~0x20U);
    else
        configuration = (uint8_t)(configuration | 0x20U);

    if (!command(io, 0x60U) || !write_data(io, configuration))
        return 0;

    controller->configuration = configuration;
    return 1;
}
