/* s14: the 16 kHz tick with the lights on. The LED matrix has 18 row selects (6 rows, once each for R, G, B; pins of their own,
   high = on) and 17 column pins, 15 of which are also the 15 key columns. A column is lit while its PWM output is LOW and it is
   HIGH for the rest of the time; as a plain pin it rests low, which is "fully lit": so a row must be off whenever the PWM is
   not on the pins, and with the PWM on them every held key pulls its key row high.
   One light row per tick (stock: one per 250 us at 4 kHz, 125 us at 8 kHz):
     row off -> timers stopped where they are (all outputs high), the next row's 17 values in (that long the row driver has to
     switch off) -> PWM off the pins -> with keys held: their rows fall -> the scan exactly as without lights (t16_tick) ->
     timers to 0, PWM on the pins, row on, flash check, timers go.
   The PWM timers run at 8 MHz here (LEDTMR prescaler 5, tried on the keyboard with v105e-p8b): a value of 255 is 32 us of the
   62.5, the same share of the time as at 4 / 8 kHz, so the same brightness. The pulse ends by itself in the hardware: however
   long the scan takes, brightness does not depend on it (up to ~28 us; beyond that the next tick cuts it a little).
   A block of its own at 0x20004800 (free RAM up to 0x20005000), the state first (ls_t in ui.c). Same rules as t16.S. */
#include "t16_off.h"
#include "t16_fl.h"
    .syntax unified
    .cpu cortex-m0
    .thumb
    .section .led, "ax", %progbits
    .p2align 2
/* ls_t: */
    .global t16_lst
t16_lst:
    .word 0x40044000, 0             /* the row that is on: port, bit */
    .word t16_rows                  /* the next one's entry */
    .word 0x40002000, 0x40004000, 0x40000000, 0x5a000000   /* PWM timers B1, B2, B0; write key */
    .word 12                        /* wait between row on and timers go, 4 cycles each (see below) */
/* rows of the light: values (0x200017ca + 42 bytes each), port, bit, the entry after it */
t16_rows:
    .macro ROW a, p, b, n
    .word \a, \p, \b, t16_rows + 16 * \n
    .endm
    ROW 0x200017ca, 0x40044000, 0x800, 1
    ROW 0x200017f4, 0x40044000, 0x100, 2
    ROW 0x2000181e, 0x4004a000, 0x200, 3
    ROW 0x20001848, 0x4004a000, 0x1000, 4
    ROW 0x20001872, 0x4004a000, 0x20000, 5
    ROW 0x2000189c, 0x40048000, 0x800, 6
    ROW 0x200018f0, 0x40046000, 0x20, 7
    ROW 0x2000191a, 0x4004a000, 0x100, 8
    ROW 0x20001944, 0x4004a000, 0x800, 9
    ROW 0x2000196e, 0x4004a000, 0x10000, 10
    ROW 0x20001998, 0x40048000, 0x400, 11
    ROW 0x200019c2, 0x40048000, 0x2000, 12
    ROW 0x20001a16, 0x40046000, 0x10, 13
    ROW 0x20001a40, 0x40044000, 0x200, 14
    ROW 0x20001a6a, 0x4004a000, 0x400, 15
    ROW 0x20001a94, 0x4004a000, 0x2000, 16
    ROW 0x20001abe, 0x4004a000, 0x40000, 17
    ROW 0x20001ae8, 0x40048000, 0x1000, 0
/* the rows of held keys must fall before the first read: PWM off -> read at least 104 cycles (86 proven), ~44 of them pass in
   t16_tick anyway; 4 cycles each */
#define WFALL 16
/* ================ r0 = &LN->pa, returns what t16_tick returns */
    .global t16_ltick
    .type t16_ltick, %function
    .thumb_func
t16_ltick:
    push  {r0, r4-r7, lr}
    ldr   r7, =t16_lst
    ldmia r7!, {r1, r2, r3}
    str   r2, [r1, #0x28]           /* row off */
    ldmia r3, {r0, r1, r2, r3}      /* the next one: values, port, bit, the one after it */
    subs  r7, r7, #12
    stmia r7!, {r1, r2, r3}
    ldmia r7!, {r1, r2, r3, r4}     /* timers, key */
    movs  r5, #0
    str   r5, [r1]                  /* they stop, far beyond every value: all outputs high */
    str   r5, [r2]
    str   r5, [r3]
    .macro VAL i, t, o
    ldrh  r5, [r0, #\i * 2]
    adds  r5, r5, r4
    str   r5, [\t, #\o]
    .endm
    VAL 0, r1, 0x30
    VAL 1, r1, 0x34
    VAL 2, r1, 0x40
    VAL 3, r2, 0x24
    VAL 4, r2, 0x28
    VAL 5, r2, 0x2c
    VAL 6, r1, 0x38
    VAL 7, r1, 0x3c
    VAL 8, r1, 0x44
    VAL 9, r2, 0x20
    VAL 10, r3, 0x20
    VAL 11, r1, 0x48
    VAL 12, r3, 0x2c
    VAL 13, r3, 0x28
    VAL 14, r3, 0x24
    VAL 15, r1, 0x20
    VAL 16, r1, 0x24
    movs  r5, #0                    /* PWM off the pins, as stock 0x8d42 */
    movs  r6, #0xa4
    str   r5, [r1, r6]
    movs  r6, #0x98
    str   r4, [r3, r6]
    str   r4, [r2, r6]
    ldr   r0, [sp]
    ldr   r5, [r0, #L_nh - L_pa]
    cmp   r5, #0
    beq   2f
    movs  r5, #WFALL
1:  subs  r5, r5, #1
    bne   1b
2:  bl    t16_tick
    str   r0, [sp]
    ldr   r7, =t16_lst
    ldmia r7!, {r4, r5, r6}         /* port, bit of the new row */
    ldmia r7!, {r1, r2, r3}
    ldr   r7, [r7, #4]              /* the wait */
    movs  r0, #0
    str   r0, [r1, #4]
    str   r0, [r2, #4]
    str   r0, [r3, #4]
    movs  r6, #0x98                 /* PWM on the pins, as stock 0x8c00 */
    ldr   r0, =0x5a00000f
    str   r0, [r3, r6]
    str   r0, [r2, r6]
    ldr   r0, =0x5af0000f
    str   r0, [r3, r6]
    str   r0, [r2, r6]
    movs  r0, #0x7f
    lsls  r0, r0, #4
    movs  r6, #0xa4
    str   r0, [r1, r6]
/* row on, and only a moment later the timers go: until then every LED with a value above 0 is lit already. The stock code does the
   same (its row loop takes 7 us of 128, 15 with the flash accelerator off), which lifts the dim tones; without it they look
   darker here than at 4 / 8 kHz. Now 1.7 us of 32: about as much as the untouched stock firmware. The flash check is part of it */
    str   r5, [r4, #0x24]
1:  subs  r7, r7, #1
    bne   1b
    ldr   r4, =T16_FL
    ldr   r5, =T16_FLX
    ldr   r6, [r4]
    ldr   r7, [r4, #0x20]
    eors  r5, r6
    eors  r5, r7
    ldr   r6, [r4, #0x40]
    ldr   r7, [r4, #0x60]
    eors  r5, r6
    eors  r5, r7
    movs  r0, #1                    /* go */
    str   r0, [r1]
    str   r0, [r2]
    str   r0, [r3]
    cmp   r5, #0
    bne   3f
    pop   {r0, r4-r7, pc}
3:  bl    settle
    pop   {r0, r4-r7, pc}
    .ltorg
