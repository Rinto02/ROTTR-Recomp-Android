#include <string.h>
#include "rottr/guest.h"

void rottr_cpu_reset(rottr_cpu *cpu, uint64_t entry, uint64_t stack_top)
{
    memset(cpu, 0, sizeof *cpu);
    cpu->gpr[4] = stack_top; /* RSP */
    cpu->rip = entry;
    cpu->rflags = 0x2;       /* reserved bit, always set */
    cpu->gsBase = 0;         /* GS segment base */
    cpu->fsBase = 0;
    cpu->mxcsr = 0x1F80;
    cpu->xcr0 = 0x7;         /* x87, SSE, and AVX state are available */
    cpu->fcw = 0x037F;       /* x87 default control word */
    cpu->ftw = 0xFFFF;       /* all physical x87 registers start empty */
}
