#ifndef ROTTR_GUEST_H
#define ROTTR_GUEST_H
#include <stdint.h>

#ifdef __cplusplus
#define ROTTR_ALIGNAS_16 alignas(16)
extern "C" {
#else
#define ROTTR_ALIGNAS_16 _Alignas(16)
#endif

/* x86-64 register state that lifted code will operate on. */
typedef struct {
    uint64_t gpr[16];
    uint64_t rip;
    uint64_t rflags;
    uint64_t gsBase;   /* GS segment base (Windows TEB pointer) */
    uint64_t fsBase;
    ROTTR_ALIGNAS_16 uint8_t xmm[16][16];
    uint32_t mxcsr;
    uint64_t xcr0;      /* guest enabled xstate components (x87/SSE/AVX) */
    ROTTR_ALIGNAS_16 uint8_t ymmHi[16][16]; /* VEX.256 upper 128 bits */
    uint8_t st[8][10];   /* x87 ST0..ST7, 80-bit extended (extF80) */
    uint16_t fcw;        /* x87 control word */
    uint16_t fsw;        /* x87 status word (TOP in bits 11-13) */
    uint16_t ftw;        /* full x87 tag word, two bits per physical register */
    uint16_t fop;        /* last x87 opcode */
    uint64_t fip;        /* last x87 instruction pointer */
    uint64_t fdp;        /* last x87 memory operand pointer */
} rottr_cpu;

void rottr_cpu_reset(rottr_cpu *cpu, uint64_t entry, uint64_t stack_top);

#ifdef __cplusplus
}
#endif
#undef ROTTR_ALIGNAS_16
#endif
