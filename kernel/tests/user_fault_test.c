#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "user_fault.h"
int main(void)
{
    struct starstruck_x64_interrupt_frame frame;
    struct starstruck_x64_user_fault_record record;
    memset(&frame,0,sizeof(frame)); memset(&record,0,sizeof(record));
    frame.code_segment=0x1BU; frame.vector=14U; frame.error_code=7U;
    frame.instruction_pointer=0x700000001234ULL; frame.rflags=0x202U;
    frame.stack_pointer=0x70000000FFF0ULL; frame.stack_segment=0x23U;
    assert(starstruck_x64_user_fault_capture(&record,&frame,42U,0x70000000F000ULL));
    assert(record.valid==1U && record.task_id==42U && record.vector==14U);
    assert(record.error_code==7U && record.instruction_pointer==frame.instruction_pointer);
    assert(record.rflags==frame.rflags && record.user_stack_pointer==frame.stack_pointer);
    assert(record.user_stack_segment==frame.stack_segment && record.fault_address==0x70000000F000ULL);
    frame.vector=3U;
    assert(!starstruck_x64_user_fault_capture(&record,&frame,42U,0x1234U));
    assert(starstruck_x64_user_fault_capture(&record,&frame,42U,0U));
    frame.code_segment=0x08U;
    assert(!starstruck_x64_user_fault_capture(&record,&frame,42U,0U));
    assert(!starstruck_x64_user_fault_capture(&record,0,42U,0U));
    assert(!starstruck_x64_user_fault_capture(0,&frame,42U,0U));
    frame.code_segment=0x1BU; frame.vector=32U;
    assert(!starstruck_x64_user_fault_capture(&record,&frame,42U,0U));
    puts("x86-64 user fault record tests passed"); return 0;
}
