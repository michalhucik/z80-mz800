/*
 * Copyright (c) 2026 Michal Hucik
 * SPDX-License-Identifier: MIT
 * https://github.com/michalhucik/z80-mz800
 */
/**
 * @file test_prefix_chain.c
 * @brief Dlouhý řetěz prefixů DD/FD z paměti je jedna instrukce i přes
 *        strop kroku (64 prefixů).
 *
 * Jádro dělí řetěz delší než DDFD_CHAIN_MAX (64) do více kroků, aby paměť
 * plná DDh/FDh nezacyklila krok navždy. Na čipu je celý řetěz s instrukcí
 * jedna instrukce: INT ani NMI se uvnitř nepřijme. Dřív se po stropu bajt
 * vrátil (rPC--) a četl znovu: mezi kroky se přijalo přerušení, post_step
 * proběhl navíc a M1 jedné adresy se počítalo dvakrát. Pokračování teď drží
 * cpu->im0_seq = Z80_IM0_SEQ_MEM a poslední prefix v cpu->im0_prefix.
 *
 * Program na 2000h: EI, N x DDh, INC B (04h), JR $ (18h FEh). IM 1, B = 0,
 * IFF1 = IFF2 = 0. Obsluha na 0038h: JR $. Očekávání pro každé N při
 * čekající INT: přijetí až po INC B, B = 1 při vstupu do obsluhy, uložený
 * PC = adresa JR, délka EI + N x 4 + INC B + přijetí 13 T.
 */

#include "test_framework.h"

static int pc_post_step_n;
/** Adresa, jejíž M1 přidá 2 čekací takty (-1 = žádná). */
static int pc_wait_addr;
static int pc_wait_m1_n;


static u8 pc_mread(z80_t *c, u16 addr, int m1, void *u) {
    (void)u;
    if (m1 && (int)addr == pc_wait_addr) {
        z80_add_wait_states(c, 2);
        pc_wait_m1_n++;
    }
    return test_ram[addr];
}


static void pc_post_step(z80_t *c, void *u) {
    (void)c; (void)u;
    pc_post_step_n++;
}


/**
 * @brief Program EI, n prefixů DDh, INC B, JR $; obsluha 0038h JR $.
 * @return Adresa za INC B (adresa JR).
 */
static u16 pc_load_program(int n) {
    memset(test_ram, 0, sizeof(test_ram));
    u16 a = 0x2000;
    test_ram[a++] = 0xFB;
    for (int i = 0; i < n; i++) test_ram[a++] = 0xDD;
    test_ram[a++] = 0x04;
    u16 jr = a;
    test_ram[a++] = 0x18;
    test_ram[a++] = 0xFE;
    test_ram[0x0038] = 0x18;
    test_ram[0x0039] = 0xFE;
    return jr;
}


/** @brief Výchozí registry instance c a volitelně čekající INT. */
static void pc_init(z80_t *c, int with_int) {
    z80_set_mread(c, pc_mread, NULL);
    z80_set_post_step(c, pc_post_step, NULL);
    c->pc = 0x2000;
    c->sp = 0xF000;
    c->im = 1;
    c->r = 0;
    c->bc.w = 0;
    if (with_int) z80_int(c);
}


/** @brief Nová instance ze setup() (program se nahraje až potom). */
static void pc_setup(int with_int) {
    setup();
    pc_post_step_n = 0;
    pc_wait_addr = -1;
    pc_wait_m1_n = 0;
    pc_init(cpu, with_int);
}


/** @brief N = 63 až 66 s čekající INT: přijetí až po INC B (krok i dávka). */
static void test_pc_int_not_accepted_inside_chain(void) {
    TEST_BEGIN("Prefix chain: no INT inside 63 to 66 DD prefixes");
    for (int batch = 0; batch < 2; batch++) {
        for (int n = 63; n <= 66; n++) {
            pc_setup(1);
            u16 jr = pc_load_program(n);
            for (int i = 0; i < 16 && cpu->pc != 0x0038; i++) {
                if (batch) z80_execute(cpu, 1);
                else step();
                if (cpu->pc != 0x0038) ASSERT_TRUE(cpu->int_pending);
            }
            ASSERT_EQ(cpu->pc, 0x0038);
            ASSERT_EQ(cpu->bc.h, 1);
            ASSERT_EQ(test_ram[cpu->sp] | (test_ram[(u16)(cpu->sp + 1)] << 8), jr);
            ASSERT_EQ(cpu->total_cycles, (u32)(4 + 4 * n + 4 + 13));
            ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
        }
    }
    TEST_END();
}

/** @brief Bez INT: délka, R a post_step jen po EI a po INC B; WAIT jednou. */
static void test_pc_timing_r_post_step(void) {
    TEST_BEGIN("Prefix chain: T-states, R, post_step and WAIT counted once");
    for (int n = 63; n <= 66; n++) {
        for (int w = 0; w < 2; w++) {
            pc_setup(0);
            u16 jr = pc_load_program(n);
            /* M1 posledního prefixu (u N = 65 adresa 2041h, prefix za stropem). */
            if (w) pc_wait_addr = 0x2000 + n;
            for (int i = 0; i < 8 && cpu->pc != jr; i++) step();
            ASSERT_EQ(cpu->pc, jr);
            ASSERT_EQ(cpu->bc.h, 1);
            ASSERT_EQ(cpu->total_cycles, (u32)(4 + 4 * n + 4 + (w ? 2 : 0)));
            ASSERT_EQ(pc_wait_m1_n, w ? 1 : 0);
            ASSERT_EQ(cpu->r, (u8)(n + 2));
            ASSERT_EQ(pc_post_step_n, 2);
        }
    }
    TEST_END();
}

/** @brief Rozdělený krok: im0_seq MEM, poslední prefix, PC za ním, 65 prefixů = 260 T. */
static void test_pc_split_state(void) {
    TEST_BEGIN("Prefix chain: split step keeps Z80_IM0_SEQ_MEM and the prefix");
    pc_setup(0);
    pc_load_program(70);
    ASSERT_EQ(step(), 4);               /* EI */
    ASSERT_EQ(step(), 260);             /* 65 prefixů */
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_MEM);
    ASSERT_EQ(cpu->im0_prefix, 0xDD);
    ASSERT_EQ(cpu->pc, 0x2000 + 1 + 65);
    ASSERT_EQ(step(), 5 * 4 + 4);       /* 5 prefixů a INC B */
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    ASSERT_EQ(cpu->im0_prefix, 0);
    ASSERT_EQ(cpu->bc.h, 1);
    TEST_END();
}

/** @brief Nekonečný proud DDh: INT ani NMI se nepřijme, úseky po 64 prefixech. */
static void test_pc_endless_stream_blocks_interrupts(void) {
    TEST_BEGIN("Prefix chain: endless DD stream accepts neither INT nor NMI");
    pc_setup(1);
    memset(test_ram, 0xDD, sizeof(test_ram));
    test_ram[0x2000] = 0xFB;
    step();                             /* EI */
    /* První úsek: prefix z DISPATCH a 64 dalších = 65 bajtů. */
    ASSERT_EQ(step(), 260);
    ASSERT_EQ(cpu->pc, 0x2001 + 65);
    /* NMI až uvnitř řetězu (na hranici před ním by se přijalo). */
    z80_nmi(cpu);
    for (int i = 0; i < 20; i++) {
        u16 pc = cpu->pc;
        /* Další úseky: čekající prefix je započtený, 64 nových bajtů. */
        ASSERT_EQ(step(), 256);
        ASSERT_EQ(cpu->pc, (u16)(pc + 64));
        ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_MEM);
        ASSERT_TRUE(cpu->int_pending);
        ASSERT_TRUE(cpu->nmi_pending);
    }
    ASSERT_EQ(pc_post_step_n, 1);       /* jen po EI */
    TEST_END();
}

/** @brief Střídání DD a FD přes strop: platí poslední prefix (FD 21 = LD IY,nn). */
static void test_pc_alternating_last_prefix_wins(void) {
    TEST_BEGIN("Prefix chain: alternating DD FD across the cap, last one wins");
    pc_setup(0);
    memset(test_ram, 0, sizeof(test_ram));
    /* 66 prefixů DD FD ... FD (poslední FD), pak 21h 34h 12h. */
    u16 a = 0x2000;
    for (int i = 0; i < 66; i++) test_ram[a++] = (i & 1) ? 0xFD : 0xDD;
    test_ram[a++] = 0x21;
    test_ram[a++] = 0x34;
    test_ram[a++] = 0x12;
    cpu->hl.w = 0x1111;
    cpu->ix.w = 0x2222;
    cpu->iy.w = 0x3333;
    for (int i = 0; i < 4 && cpu->pc != a; i++) step();
    ASSERT_EQ(cpu->pc, a);
    ASSERT_EQ(cpu->iy.w, 0x1234);
    ASSERT_EQ(cpu->ix.w, 0x2222);
    ASSERT_EQ(cpu->hl.w, 0x1111);
    ASSERT_EQ(cpu->total_cycles, 65 * 4 + 14);
    TEST_END();
}

/** @brief Stav uprostřed řetězu přenesený do jiné instance pokračuje stejně. */
static void test_pc_split_state_copy_resumes(void) {
    TEST_BEGIN("Prefix chain: split state copied to another instance resumes");
    pc_setup(1);
    u16 jr = pc_load_program(70);
    step();                             /* EI */
    step();                             /* 65 prefixů */
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_MEM);
    z80_t *d = z80_create(pc_mread, NULL, test_mwrite, NULL, test_pread, NULL,
                          test_pwrite, NULL, NULL, NULL);
    ASSERT_TRUE(d != NULL);
    if (d) {
        pc_init(d, 1);
        /* Jen pole, která hostitel ukládá (registry a skrytý stav). */
        d->pc = cpu->pc; d->r = cpu->r; d->bc = cpu->bc;
        d->iff1 = cpu->iff1; d->iff2 = cpu->iff2;
        d->im0_seq = cpu->im0_seq; d->im0_prefix = cpu->im0_prefix;
        d->total_cycles = cpu->total_cycles;
        z80_step(d);
        ASSERT_EQ(d->pc, 0x0038);
        ASSERT_EQ(d->bc.h, 1);
        ASSERT_EQ(test_ram[d->sp] | (test_ram[(u16)(d->sp + 1)] << 8), jr);
        z80_destroy(d);
    }
    TEST_END();
}

/** @brief Reset uprostřed řetězu pokračování zruší. */
static void test_pc_reset_clears_split(void) {
    TEST_BEGIN("Prefix chain: reset clears the split chain");
    pc_setup(0);
    pc_load_program(70);
    step();
    step();
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_MEM);
    z80_reset(cpu);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    ASSERT_EQ(cpu->im0_prefix, 0);
    TEST_END();
}

/* ========== Hlavní runner ========== */

/**
 * @brief Spustí testy dlouhého řetězu prefixů DD/FD z paměti.
 */
void test_prefix_chain_all(void) {
    test_pc_int_not_accepted_inside_chain();
    test_pc_timing_r_post_step();
    test_pc_split_state();
    test_pc_endless_stream_blocks_interrupts();
    test_pc_alternating_last_prefix_wins();
    test_pc_split_state_copy_resumes();
    test_pc_reset_clears_split();
}
