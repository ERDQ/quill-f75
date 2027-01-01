/* s13: the 16 kHz tick, the whole usual way of a key in one piece (the idea: t16.c). RAM, interrupts masked. The rare cases
   (Fn, a lock still running, two changes at once, main loop busy ..) go to t16_ev in t16.c, which does the same things in C:
   LN->cway = 2 sends every key that way, for comparing the two (POKE=2000477c:2 for tools/u/t16keys.py and combos.py). */
#include "t16_off.h"
#include "t16_fl.h"
#define LN 0x20004700
#define UI 0x20006000
#define HS 0x20004200
#define MU 0x20006400
#define EV 0x20000040
#define T16K 0x20002d60
#define KEYP 0x200045d0
#define LTBUSY 0x20006f05
#define LOCKLEN 0x200045dc
#define RAW 0x2000136f
#define SYST_CVR 0xe000e018
#define ICSR 0xe000ed04
#define EP1CTL 0x4005c01c
#define FIFO 0x4005c084
#define ROWS_B 0x0008c000
/* waits, 4 cycles each: a pressed column low -> next read at least 104 cycles (86 is proven on the keyboard) */
#define W33 13
#define W50 3
#define W54 17
    .syntax unified
    .cpu cortex-m0
    .thumb
    .section .text.t16_tick, "ax", %progbits
    .p2align 2
/* ================ the tick. r0 = &LN->pa. Returns 0 or what the flash code has to do */
    .global t16_tick
    .type t16_tick, %function
    .thumb_func
t16_tick:
    push  {r4-r7, lr}
    ldmia r0!, {r1-r7}              /* A B C D, free columns on A, on C, &timer flag */
    str   r5, [r1, #0x24]
    str   r6, [r3, #0x24]           /* all columns without a held key high */
    movs  r5, #1
    str   r5, [r7]                  /* timer flag off */
    ldr   r5, [r0]                  /* flash control: the accelerator must be off */
    ldr   r5, [r5]
    uxtb  r5, r5
    cmp   r5, #0x31
    bne   90f
91: mov   lr, r6
    ldr   r6, [r0, #L_due - L_lp]
    subs  r6, r6, #1
    str   r6, [r0, #L_due - L_lp]
    mov   r12, r6
    ldr   r6, =ROWS_B
    ldr   r7, =0x000c000c
    nop
    ldr   r2, [r2]                  /* rows: B, D, A (with the knob pins) */
    ldr   r4, [r4]
    ldr   r5, [r1]
    ands  r2, r6
    ands  r5, r7
    lsrs  r4, r4, #20               /* D19 */
    bcs   20f
    cmp   r2, #0                    /* B14 B15 B19 */
    bne   21f
    ldr   r7, [r0, #L_kn - L_lp]    /* A19 A18 low, the knob as it was */
    cmp   r5, r7
    bne   22f
    movs  r6, #0xf0
    str   r6, [r1, #0x28]           /* columns low */
    mov   r6, lr
    str   r6, [r3, #0x28]
    ldr   r5, [r0, #L_nh - L_lp]    /* held columns */
    cmp   r5, #0
    bne   30f
10: mov   r6, r12                   /* nothing new */
    cmp   r6, #0
    beq   15f
    movs  r0, #0
.Lout:
    ldr   r4, =T16_FL               /* four flash words, their xor must be right */
    ldr   r5, =T16_FLX
    ldr   r1, [r4]
    ldr   r2, [r4, #0x20]
    ldr   r3, [r4, #0x40]
    ldr   r4, [r4, #0x60]
    eors  r5, r1
    eors  r5, r2
    eors  r5, r3
    eors  r5, r4
    bne   11f
    pop   {r4-r7, pc}
11: movs  r4, r0
    bl    settle
    movs  r0, r4
    pop   {r4-r7, pc}
.Lslow:
15: bl    t16_slow                  /* the slow part is due, or the knob moved */
    b     .Lout
90: ldr   r5, [r0]                  /* the stock clock code switched the accelerator on: off again */
    ldr   r7, =0x5afa0031
    str   r7, [r5]
    ldr   r7, [r0, #L_lpw - L_lp]
    adds  r7, r7, #1
    str   r7, [r0, #L_lpw - L_lp]
    push  {r0-r4, r6}
    bl    settle
    pop   {r0-r4, r6}
    b     91b
/* ---- a key in a free column: r6 = a port that shows it, r7 = its rows there */
20: movs  r7, #1
    lsls  r7, r7, #19
    movs  r6, #0x60
    b     23f
21: movs  r7, r2
    movs  r6, #0x20
23: lsls  r6, r6, #8
    adds  r6, r6, r1
    b     50f
22: lsrs  r7, r5, #18
    beq   24f
    lsls  r7, r7, #18
    movs  r6, r1
    b     50f
24: movs  r6, #0xf0                 /* only the knob */
    str   r6, [r1, #0x28]
    mov   r6, lr
    str   r6, [r3, #0x28]
    b     15b
    .ltorg
/* ---- more than six held columns: one half in this tick, the other in the next, so that no tick gets longer than with six (at most
   8 of 15); a change is seen one tick later then. The top bit of the word at L_miss says which half */
34: ldr   r6, [r0, #L_miss - L_lp]
    movs  r7, #1
    lsls  r7, r7, #31
    eors  r6, r7
    str   r6, [r0, #L_miss - L_lp]
    adds  r0, r0, #L_held - L_lp
    lsls  r7, r5, #2
    adds  r7, r7, r0                /* the end */
    lsrs  r5, r5, #1
    lsls  r5, r5, #2
    adds  r5, r5, r0                /* the middle */
    mov   lr, r5
    cmp   r6, #0
    bpl   36f
    movs  r0, r5
    mov   lr, r7
    b     36f
/* ---- the held columns, one alone: LN->held = raw rows | column number, 0 at the end; r5: how many */
30: cmp   r5, #6
    bhi   34b
    adds  r0, r0, #L_held - L_lp
    lsls  r5, r5, #2
    adds  r5, r5, r0
    mov   lr, r5                    /* the end */
36: ldmia r0!, {r7}
31: lsls  r6, r7, #28
    lsrs  r6, r6, #25
    ldr   r5, =t16_tab
    adds  r5, r5, r6
    ldmia r5, {r5, r6}              /* port, bit */
    str   r6, [r5, #0x24]
    movs  r2, #0x20                 /* B = A + 0x2000, D = A + 0x6000 */
    lsls  r2, r2, #8
    movs  r4, #0x60
    lsls  r4, r4, #8
    movs  r3, #4
32: subs  r3, r3, #1
    bne   32b
    nop
    nop
    nop
    ldr   r2, [r1, r2]
    ldr   r4, [r1, r4]
    ldr   r3, [r1]
    str   r6, [r5, #0x28]
    ldr   r6, =ROWS_B
    ands  r2, r6
    lsls  r3, r3, #12
    lsrs  r3, r3, #30
    lsls  r3, r3, #20
    lsls  r4, r4, #12
    lsrs  r4, r4, #31
    lsls  r4, r4, #23
    eors  r7, r2
    eors  r7, r3
    eors  r7, r4
    lsrs  r7, r7, #14
    bne   40f
    cmp   r0, lr
    beq   10b
    ldmia r0!, {r7}
    movs  r3, #W33                  /* the rows of the last column must fall first */
33: subs  r3, r3, #1
    bne   33b
    b     31b
/* ---- is everything plain? lr = 0: yes, else the C way. r12 = where the notes about this change go: the next queue entry of
   the main loop, or LN->q. Then the clock: [1] SysTick, [2] its count of half ms; hot_rest makes us of it. uses r1-r4 */
    .macro LOOK
    ldr   r3, =LN + L_pm
    ldmia r3, {r1, r3}              /* pm; no full susp inj */
    orrs  r3, r1
    ldr   r1, =KEYP                 /* main loop in the key / report code */
    ldr   r1, [r1]
    orrs  r3, r1
    ldr   r1, =LTBUSY
    ldrb  r1, [r1]
    orrs  r3, r1
    ldr   r1, =EV                   /* a pass is with the main loop */
    ldrb  r1, [r1, #2]
    orrs  r3, r1
    ldr   r4, =HS
    ldr   r1, [r4, #H_qh]
    ldr   r2, [r4, #H_qt]
    subs  r2, r1, r2
    lsrs  r2, r2, #3                /* the queue is full */
    orrs  r3, r2
    mov   lr, r3
    lsls  r1, r1, #29
    lsrs  r1, r1, #25
    adds  r4, r4, r1
    adds  r4, r4, #H_q
    cmp   r3, #0
    beq   1f
    ldr   r4, =LN + L_q
1:  mov   r12, r4
    ldr   r2, =UI
    ldr   r2, [r2, #U_ms]
    ldr   r1, =SYST_CVR
    ldr   r1, [r1]
    ldr   r3, =ICSR                 /* its interrupt is waiting: the count is one behind */
    ldr   r3, [r3]
    lsls  r3, r3, #5
    bpl   1f
    lsrs  r3, r1, #13
    beq   1f
    adds  r2, r2, #1
1:  str   r1, [r4, #4]
    str   r2, [r4, #8]
    .endm
/* ---- a held column changed: r0 = behind its entry, r7 = (rows known ^ now) >> 14 */
40: mov   r5, r12
    cmp   r5, #0
    beq   48f
49: subs  r0, r0, #4
    ldr   r5, [r0]
    lsls  r7, r7, #14
    movs  r6, #15
    ands  r6, r5                    /* column */
    eors  r5, r7                    /* rows now | column */
    tst   r5, r7
    bne   45f
46: LOOK
41: ldr   r2, [r0, #4]              /* take it out of the list .. */
    stmia r0!, {r2}
    cmp   r2, #0
    bne   41b
    ldr   r3, =LN
    lsrs  r2, r5, #14
    beq   42f
    subs  r0, r0, #4                /* .. another key of the column is still down: at the end again */
    movs  r1, #0
    stmia r0!, {r5}
    str   r1, [r0]
    b     43f
42: ldr   r1, [r3, #L_nh]           /* .. free now */
    subs  r1, r1, #1
    str   r1, [r3, #L_nh]
    movs  r1, #1
    lsls  r1, r6
    ldr   r2, [r3, #L_fm]
    eors  r2, r1
    str   r2, [r3, #L_fm]
    ldr   r1, =t16_tab
    lsls  r2, r6, #3
    adds  r1, r1, r2
    ldmia r1, {r1, r2}
    lsrs  r1, r1, #15               /* port A: 0x40044000, C: 0x40048000 */
    bcs   44f
    ldr   r1, [r3, #L_gc]
    eors  r1, r2
    str   r1, [r3, #L_gc]
    b     43f
44: ldr   r1, [r3, #L_ga]
    eors  r1, r2
    str   r1, [r3, #L_ga]
43: movs  r0, r6
    lsrs  r2, r5, #14
    lsls  r2, r2, #14
    movs  r1, r7
    b     .Lkey
48: ldr   r5, =LN                   /* the slow part is due: its turn if it was put off already, the change is still there in the next tick */
    ldr   r5, [r5, #L_miss]
    lsls  r5, r5, #8                /* put */
    lsrs  r5, r5, #24
    beq   49b
    b     .Lslow
45: eors  r5, r7                    /* a second key in this column, or a row still high from the one read before: all alone once more */
    push  {r0}
    movs  r3, #20
47: subs  r3, r3, #1
    bne   47b
    movs  r0, r6
    bl    t16_read
    lsrs  r7, r5, #14
    lsls  r7, r7, #14
    eors  r7, r0
    eors  r5, r7
    pop   {r0}
    cmp   r7, #0
    bne   46b
    b     .Lgone
    .ltorg
/* ---- a free column: which one? 4 .. 7 stay high; LOOK takes most of the time the rows of the others need to fall */
50: mov   r5, r12
    cmp   r5, #0
    bne   59f
    ldr   r5, [r0, #L_miss - L_lp]  /* as at 48 */
    lsls  r5, r5, #8
    lsrs  r5, r5, #24
    beq   59f
    b     24b
59: movs  r5, #0x30
    str   r5, [r1, #0x28]
    mov   r5, lr
    movs  r4, #0x0c
    bics  r5, r4
    str   r5, [r3, #0x28]
    LOOK
    ldr   r3, =LN
    ldr   r5, [r3, #L_gc]
    ldr   r1, [r3, #L_pa]
    ldr   r2, [r3, #L_pc]
    movs  r0, #0xf0
    ands  r0, r5
    movs  r4, #W50
51: subs  r4, r4, #1
    bne   51b
    ldr   r4, [r6]
    movs  r3, #0xf0
    tst   r4, r7
    bne   52f
    str   r0, [r2, #0x24]           /* 8 .. 11 as well */
    movs  r4, #5
51: subs  r4, r4, #1
    bne   51b
    nop
    nop
    nop
    ldr   r4, [r6]
    tst   r4, r7
    bne   53f
    str   r3, [r1, #0x28]           /* neither: 1 2 3 0 12 13 14, and nothing has to fall */
    str   r5, [r2, #0x28]
    ldr   r1, =t16_s3
    b     55f
52: str   r3, [r1, #0x28]
    str   r5, [r2, #0x28]
    ldr   r1, =t16_s1
    b     54f
53: str   r3, [r1, #0x28]
    str   r5, [r2, #0x28]
    ldr   r1, =t16_s2
54: movs  r4, #W54                  /* the rows fall */
58: subs  r4, r4, #1
    bne   58b
55: ldr   r0, =LN
    ldr   r0, [r0, #L_fm]
56: ldmia r1!, {r3, r4, r5}         /* port, bit, 1 << column | column << 16; 0 at the end */
    cmp   r3, #0
    beq   .Lgone
    tst   r5, r0
    beq   56b
    str   r4, [r3, #0x24]
    movs  r2, #5
58: subs  r2, r2, #1
    bne   58b
    nop
    nop
    nop
    ldr   r2, [r6]
    tst   r2, r7
    bne   61f
    str   r4, [r3, #0x28]
    b     56b
.Lgone:
    ldr   r3, =LN                   /* gone again. The slow part goes first in the next tick: a row that always shows would keep it away for good */
    ldr   r2, [r3, #L_fa]
    adds  r2, r2, #1
    str   r2, [r3, #L_fa]
    ldr   r2, [r3, #L_due]
    cmp   r2, #0
    beq   1f
    b     .Lend
1:  movs  r2, #L_put
    movs  r5, #1
    strb  r5, [r3, r2]
    b     .Llater
/* ---- this one (still high): all its rows together. r3 port, r4 bit, r5 mask | number << 16 */
61: ldr   r0, =0x40044000
    movs  r1, #0x20
    lsls  r1, r1, #8
    movs  r2, #0x60
    lsls  r2, r2, #8
    ldr   r1, [r0, r1]
    ldr   r2, [r0, r2]
    ldr   r0, [r0]
    str   r4, [r3, #0x28]
    ldr   r6, =ROWS_B
    ands  r1, r6
    lsls  r0, r0, #12
    lsrs  r0, r0, #30
    lsls  r0, r0, #20
    orrs  r1, r0
    lsls  r2, r2, #12
    lsrs  r2, r2, #31
    lsls  r2, r2, #23
    orrs  r1, r2                    /* rows */
    beq   .Lgone
    subs  r2, r1, #1
    tst   r2, r1
    bne   65f
63: ldr   r2, =LN                   /* it is a held column now */
    lsrs  r3, r3, #15
    bcs   62f
    ldr   r3, [r2, #L_gc]
    eors  r3, r4
    str   r3, [r2, #L_gc]
    b     64f
62: ldr   r3, [r2, #L_ga]
    eors  r3, r4
    str   r3, [r2, #L_ga]
64: lsrs  r0, r5, #16               /* column */
    uxth  r5, r5
    ldr   r3, [r2, #L_fm]
    eors  r3, r5
    str   r3, [r2, #L_fm]
    ldr   r3, [r2, #L_nh]
    adds  r4, r3, #1
    str   r4, [r2, #L_nh]
    lsls  r3, r3, #2
    adds  r2, r2, r3
    adds  r2, r2, #L_held
    movs  r4, r1
    orrs  r4, r0
    movs  r3, #0
    str   r4, [r2]
    str   r3, [r2, #4]
    movs  r2, r1
    b     .Lkey
65: cmp   r7, #0                    /* two rows: one may be left over from a column tried just before. Again, on its own */
    beq   63b
    movs  r7, #0
    movs  r2, #28
58: subs  r2, r2, #1
    bne   58b
    str   r4, [r3, #0x24]
    movs  r2, #5
58: subs  r2, r2, #1
    bne   58b
    b     61b
    .ltorg
/* -------- released */
.Lrel:
    ldr   r5, =MU + M_sup           /* its press was not for the PC */
    ldrb  r5, [r5, r0]
    lsrs  r5, r3
    lsrs  r5, r5, #1
    bcs   .Lcway
    ldr   r5, =LOCKLEN
    ldrb  r5, [r5, #4]
    adds  r5, r5, r1
    strb  r5, [r6]
    ldr   r5, =UI + U_lkm
    movs  r1, #1
    strb  r1, [r5, r0]
    lsls  r1, r3
    ldr   r5, =RAW
    adds  r5, r5, r0
    ldrb  r3, [r5, #30]
    bics  r3, r1
    strb  r3, [r5]
    strb  r3, [r5, #15]
    strb  r3, [r5, #30]
    ldr   r5, =UI + U_sh
    strb  r3, [r5, r0]
    lsls  r1, r7, #16
    adds  r1, r1, #2
    lsls  r1, r1, #8
    orrs  r1, r7
    lsls  r1, r1, #8
    orrs  r1, r4
    mov   r5, r12
    str   r1, [r5]
    ldr   r1, =EV
    cmp   r7, #0xe0
    bhs   75f
    ldrb  r2, [r1, #7]
    movs  r3, r1
    adds  r3, r3, #0x63
    movs  r5, #0
71: cmp   r5, r2
    beq   76f                       /* not in the six: the other report */
    ldrb  r6, [r3, r5]
    cmp   r6, r7
    beq   72f
    adds  r5, r5, #1
    b     71b
72: subs  r2, r2, #1
    strb  r2, [r1, #7]
    adds  r3, r3, r5
73: cmp   r5, r2
    beq   74f
    ldrb  r6, [r3, #1]
    strb  r6, [r3]
    adds  r3, r3, #1
    adds  r5, r5, #1
    b     73b
74: movs  r6, #0
    strb  r6, [r3]
    b     .Lrep
75: b     .Lmod
76: b     .Lnkro
.Lcway:
    mov   r3, lr
    cmp   r3, #0
    beq   .Lcwayt
    movs  r0, #1                    /* t16_key: not here */
    pop   {r4-r7, pc}
.Lcwayt:                            /* the C way: column, rows */
    mov   r5, r12
    ldr   r1, [r5]
    bl    t16_ev
    b     .Lend
/* ================ for t16.c: t16_key(column, the raw row that changed, the same if it is pressed now / 0, notes): 0 done, 1 not here */
    .global t16_key
    .type t16_key, %function
    .thumb_func
t16_key:
    push  {r4-r7, lr}
    mov   r12, r3
    b     .Lkey2
78: b     .Lspec
/* ================ one key: r0 = column, r1 = the rows that changed, r2 = the rows now, r12 = notes, lr = 0: plain */
.Lkey:
    mov   r5, r12
    str   r2, [r5]                  /* for .Lcwayt */
    mov   r3, lr
    cmp   r3, #0
    bne   .Lcwayt
    subs  r3, r1, #1
    tst   r3, r1
    bne   .Lcwayt                   /* two at once */
.Lkey2:                             /* from here on lr = 0 in the tick, else t16.c has called t16_key */
    ands  r2, r1                    /* not 0: pressed */
    lsrs  r3, r1, #14               /* the row's number, by table: (x + x / 8) & 31 for x = 1 2 20 40 80 200 */
    lsrs  r1, r3, #3
    adds  r3, r3, r1
    movs  r1, #31
    ands  r3, r1
    ldr   r1, =t16_bit
    ldrb  r3, [r1, r3]
    lsls  r6, r0, #1
    adds  r6, r6, r0
    lsls  r6, r6, #1
    adds  r6, r6, r3
    ldr   r5, =UI + U_lock
    adds  r6, r6, r5                /* its lock */
    ldr   r5, =LN                   /* the tick we are in, less base[column]: what is still to be taken off its locks */
    ldr   r1, [r5, #L_n]
    ldr   r4, [r5, #L_step]
    adds  r1, r1, r4
    ldr   r4, [r5, #L_due]
    subs  r1, r1, r4
    ldr   r4, [r5, #L_lost]
    adds  r1, r1, r4
    adds  r5, r5, #L_base
    ldrb  r5, [r5, r0]
    subs  r1, r1, r5
    uxtb  r1, r1
    ldrb  r5, [r6]
    cmp   r5, r1
    bhs   .Lcway                    /* still locked */
    lsls  r4, r0, #3
    adds  r4, r4, r3                /* key */
    ldr   r7, =T16K
    lsls  r5, r4, #1
    ldrh  r7, [r7, r5]              /* its code and what is special about it */
    lsrs  r5, r7, #8
    bne   78b
.Lgo:
    cmp   r2, #0
    beq   .Lrel
/* -------- pressed */
    ldr   r5, =LOCKLEN
    ldrb  r5, [r5, #3]
    adds  r5, r5, r1
    strb  r5, [r6]
    ldr   r5, =UI + U_lkm
    movs  r1, #1
    strb  r1, [r5, r0]
    lsls  r1, r3
    ldr   r5, =RAW                  /* raw, previous, stable */
    adds  r5, r5, r0
    ldrb  r3, [r5, #30]
    orrs  r3, r1
    strb  r3, [r5]
    strb  r3, [r5, #15]
    strb  r3, [r5, #30]
    ldr   r5, =UI + U_sh
    strb  r3, [r5, r0]
    lsls  r1, r7, #16               /* notes: key, code, 1 + 2 (times still as SysTick), code */
    adds  r1, r1, #3
    lsls  r1, r1, #8
    orrs  r1, r7
    lsls  r1, r1, #8
    orrs  r1, r4
    mov   r5, r12
    str   r1, [r5]
    ldr   r1, =EV
    cmp   r7, #0xe0
    bhs   .Lmod
    ldrb  r2, [r1, #7]              /* keys in the report */
    cmp   r2, #4
    bhi   .Lnkro
    movs  r3, r1
    adds  r3, r3, #0x63
    movs  r5, #0
    b     73f
72: ldrb  r6, [r3, r5]
    cmp   r6, r7
    beq   .Lsent                       /* it is there already */
    adds  r5, r5, #1
73: cmp   r5, r2
    bne   72b
    strb  r7, [r3, r2]
    adds  r2, r2, #1
    strb  r2, [r1, #7]
/* -------- the report goes to the USB hardware. r1 = EV */
.Lrep:
    ldr   r4, =EP1CTL
    ldr   r5, [r4]
    lsrs  r5, r5, #29
    cmp   r5, #4
    bne   .Lwait                       /* the PC has not taken the last one yet */
    ldr   r5, [r1, #0x60]           /* 0x200000a1 .. a8 */
    ldr   r6, [r1, #0x64]
    ldr   r7, [r1, #0x68]
    lsrs  r5, r5, #8
    lsls  r2, r6, #24
    orrs  r5, r2
    lsrs  r6, r6, #8
    lsls  r7, r7, #24
    orrs  r6, r7
    ldr   r2, =0x20000280
    ldr   r2, [r2]
    ldr   r3, =FIFO
    movs  r7, #1
    str   r2, [r3]
    str   r5, [r3, #4]
    str   r7, [r3, #8]
    adds  r2, r2, #4
76: ldr   r5, [r3, #8]
    tst   r5, r7
    bne   76b
    str   r2, [r3]
    str   r6, [r3, #4]
    str   r7, [r3, #8]
76: ldr   r5, [r3, #8]
    tst   r5, r7
    bne   76b
    ldr   r5, =0xa0000008
    str   r5, [r4]
    movs  r5, #0
.Lflag:
    strb  r5, [r1, #31]
.Lsent:
    ldr   r5, =SYST_CVR
    ldr   r5, [r5]
    mov   r3, r12
    str   r5, [r3, #12]             /* the report is on its way: this late */
    ldr   r3, =HS
    ldr   r5, [r3, #H_qh]
    adds  r5, r5, #1
    str   r5, [r3, #H_qh]           /* the main loop may have it */
    mov   r3, lr
    cmp   r3, #0
    bne   .Lret
.Ldone:
    ldr   r3, =LN
    ldr   r5, [r3, #L_due]
    cmp   r5, #0
    beq   .Llater
.Lend:
    movs  r0, #0
    b     .Lout
.Llater:                            /* the slow part was due in this very tick: in the next one. Its clock n stands still, the locks run on */
    ldr   r5, [r3, #L_lost]
    adds  r5, r5, #1
    str   r5, [r3, #L_lost]
    movs  r5, #1
    str   r5, [r3, #L_due]
    b     .Lend
.Lret:
    movs  r0, #0                    /* t16_key: done */
    pop   {r4-r7, pc}
.Lwait:                             /* it waits: from the next tick on t16_slow tries to send it (as the main loop does) */
    ldr   r3, =LN
    ldr   r5, [r3, #L_due]
    subs  r5, r5, #1
    ble   1f
    ldr   r6, [r3, #L_step]
    subs  r6, r6, r5
    str   r6, [r3, #L_step]
    movs  r5, #1
    str   r5, [r3, #L_due]
1:  movs  r5, #1
    b     .Lflag
/* -------- Ctrl Shift Alt Win: r7 = code, r2 = 0 released, r1 = EV */
.Lmod:
    movs  r3, r1
    adds  r3, r3, #0x60
    movs  r5, #7
    ands  r5, r7
    movs  r6, #1
    lsls  r6, r5
    ldrb  r5, [r3, #1]
    bics  r5, r6
    cmp   r2, #0
    beq   86f
    orrs  r5, r6
    movs  r2, #1
86: strb  r5, [r3, #1]
    movs  r5, #4
    orrs  r5, r7
    cmp   r5, #0xe6
    bne   .Lrep
    strb  r2, [r1, #15]             /* Alt */
    b     .Lrep
/* -------- not in the six-key report: r7 = code */
.Lnkro:
    mov   r5, r12
    ldrb  r1, [r5, #2]
    lsls  r1, r1, #31
    lsrs  r1, r1, #31
    movs  r0, r7
    mov   r6, lr
    push  {r5, r6}
    bl    t16_nk
    pop   {r5, r6}
    mov   r12, r5
    mov   lr, r6
    b     .Lsent
    .ltorg
/* -------- r5 = flags of the key (K_.. >> 8) */
.Lspec:
    push  {r1}
    lsls  r1, r5, #28
    bcs   79f                       /* the test key */
    bmi   81f                       /* A D W S */
    lsls  r1, r5, #25
    bcs   79f                       /* always the main loop's */
    bmi   88f
    ldr   r1, =EV                   /* Tab, F4: special with Alt when bits 5 / 6 of 0x200000ba say so (stock 0x34a6) */
    ldrb  r5, [r1, #15]
    cmp   r5, #0
    beq   89f
    adds  r1, r1, #0x7a
    ldrb  r1, [r1]
    lsls  r1, r1, #25
    lsrs  r1, r1, #30
    bne   79f
89: uxtb  r7, r7
    pop   {r1}
    b     .Lgo
88: cmp   r2, #0                    /* the arrows: with Fn something else */
    beq   82f
    ldr   r1, =RAW + 30 + 11
    ldrb  r1, [r1]
    lsrs  r1, r1, #6                /* bit 5: Fn */
    bcs   79f
    b     89b
82: ldr   r1, =MU + M_fnnav - 12
    ldrb  r1, [r1, r0]
    lsrs  r1, r3
    lsrs  r1, r1, #1
    bcs   79f
    b     89b
81: push  {r3, r4, r6}
    lsls  r6, r7, #22
    lsrs  r6, r6, #30               /* number */
    movs  r3, #1
    movs  r4, r3
    eors  r4, r6
    lsls  r3, r6                    /* its bit */
    movs  r1, #1
    lsls  r1, r4
    movs  r4, r1                    /* the bit of the opposite one */
    ldr   r5, =UI + U_socd          /* socd on, physical, sent */
    ldrb  r6, [r5, #2]
    ldrb  r1, [r5]
    cmp   r2, #0
    beq   82f
    cmp   r1, #0
    beq   81f
    tst   r6, r4
    bne   84f                       /* both down: the main loop */
81: orrs  r6, r3
    strb  r6, [r5, #2]
    ldrb  r1, [r5, #1]
    orrs  r1, r3
    b     83f
82: tst   r6, r3
    beq   84f
    cmp   r1, #0
    beq   81f
    ldrb  r1, [r5, #1]
    tst   r1, r4
    beq   81f
    tst   r6, r4
    beq   84f
81: bics  r6, r3
    strb  r6, [r5, #2]
    ldrb  r1, [r5, #1]
    bics  r1, r3
83: strb  r1, [r5, #1]
    pop   {r3, r4, r6}
    b     89b
84: pop   {r3, r4, r6}
79: pop   {r1}
    b     .Lcway
    .ltorg
/* ================ for t16.c: t16_read(column): this column alone, its raw rows */
    .global t16_read
    .type t16_read, %function
    .thumb_func
t16_read:
    push  {r4-r6, lr}
    ldr   r3, =t16_tab
    lsls  r0, r0, #3
    adds  r3, r3, r0
    ldmia r3, {r3, r4}
    ldr   r5, =0x40044000
    str   r4, [r3, #0x24]
    movs  r1, #0x20
    lsls  r1, r1, #8
    movs  r2, #0x60
    lsls  r2, r2, #8
    movs  r6, #5
1:  subs  r6, r6, #1
    bne   1b
    ldr   r1, [r5, r1]
    ldr   r2, [r5, r2]
    ldr   r0, [r5]
    str   r4, [r3, #0x28]
    ldr   r6, =ROWS_B
    ands  r1, r6
    lsls  r0, r0, #12
    lsrs  r0, r0, #30
    lsls  r0, r0, #20
    orrs  r0, r1
    lsls  r2, r2, #12
    lsrs  r2, r2, #31
    lsls  r2, r2, #23
    orrs  r0, r2
    pop   {r4-r6, pc}
    .ltorg
    .p2align 2
/* the columns by number: port, bit */
    .global t16_tab
t16_tab:
    .word 0x40044000, 0x10, 0x40044000, 0x20, 0x40048000, 1, 0x40048000, 2, 0x40048000, 4, 0x40048000, 8, 0x40044000, 0x40, 0x40044000, 0x80
    .word 0x40048000, 0x10, 0x40048000, 0x20, 0x40048000, 0x40, 0x40048000, 0x80, 0x40048000, 0x4000, 0x40048000, 0x100, 0x40048000, 0x200
/* the columns to look through: port, bit, 1 << column | column << 16 */
t16_s1:
    .word 0x40048000, 4, 0x00040010, 0x40048000, 8, 0x00050020, 0x40044000, 0x40, 0x00060040, 0x40044000, 0x80, 0x00070080, 0, 0, 0
t16_s2:
    .word 0x40048000, 0x10, 0x00080100, 0x40048000, 0x20, 0x00090200, 0x40048000, 0x40, 0x000a0400, 0x40048000, 0x80, 0x000b0800, 0, 0, 0
t16_s3:
    .word 0x40044000, 0x20, 0x00010002, 0x40048000, 1, 0x00020004, 0x40048000, 2, 0x00030008, 0x40044000, 0x10, 0x00000001
    .word 0x40048000, 0x4000, 0x000c1000, 0x40048000, 0x100, 0x000d2000, 0x40048000, 0x200, 0x000e4000, 0, 0, 0
t16_bit:                            /* B14 B15 B19 D19 A19 A18 -> 0 .. 5 (raw bits 14 15 19 23 21 20) */
    .byte 3, 0, 1, 255, 2, 255, 255, 255, 5, 255, 255, 255, 255, 255, 255, 255, 4, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255
