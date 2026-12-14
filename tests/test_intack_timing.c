/*
 * Copyright (c) 2026 Michal Hucik
 * SPDX-License-Identifier: MIT
 * https://github.com/michalhucik/z80-mz800
 */
/**
 * @file test_intack_timing.c
 * @brief Testy T-stavu přístupů při přijetí přerušení (NMI, IM 0, IM 1, IM 2).
 *
 * Přijetí INT a NMI není instrukce, ale vlastní sled M-cyklů. Zilog UM0080
 * (Interrupt Response, Mode 2): "This mode of response requires 19 clock
 * periods to complete (seven to fetch the lower eight bits from the
 * interrupting device, six to save the program counter, and six to obtain
 * the jump address)". Cyklus potvrzení INT je zvláštní M1 se dvěma
 * automatickými čekacími takty, s vnitřním taktem 7 T. Z toho:
 *
 *   IM 2  19 T = 7, 3, 3, 3, 3: zápisy PC v T10 a T13, čtení tabulky v T16 a T19,
 *   IM 1  13 T = 7, 3, 3: zápisy v T10 a T13,
 *   IM 0  s RST na sběrnici 13 T = 7, 3, 3,
 *   NMI   11 T = 5, 3, 3: zápisy v T8 a T11.
 *
 * Callback vidí v cpu->op_tstate konec svého přístupu (jako u instrukcí,
 * test_mcycle_timing.c). Zaznamenávají se jen zápisy a čtení mimo výběr
 * opkódu (M1); step() po přijetí provede i první instrukci obsluhy (NOP).
 * Čekací takty přidané v callbacku zápisu posunou další přístupy, čekací
 * takty přidané v intack_cb (cyklus potvrzení) posunou všechny přístupy
 * přijetí.
 */

#include "test_framework.h"

/** Největší počet zaznamenaných přístupů. */
#define IA_MAX_ACC 8

/** Druh ('R', 'W') a op_tstate každého přístupu kromě M1. */
static char ia_kind[IA_MAX_ACC];
static int ia_tst[IA_MAX_ACC];
static int ia_nacc;
/** Čekací takty přidané při prvním zápisu (0 = žádné). */
static int ia_wait_on_first_write;


static u8 ia_mread(z80_t *c, u16 addr, int m1_state, void *user_data) {
    (void)user_data;
    if (!m1_state) {
        if (ia_nacc < IA_MAX_ACC) {
            ia_kind[ia_nacc] = 'R';
            ia_tst[ia_nacc] = c->op_tstate;
        }
        ia_nacc++;
    }
    return test_ram[addr];
}


static void ia_mwrite(z80_t *c, u16 addr, u8 value, void *user_data) {
    (void)user_data;
    if (ia_nacc < IA_MAX_ACC) {
        ia_kind[ia_nacc] = 'W';
        ia_tst[ia_nacc] = c->op_tstate;
    }
    ia_nacc++;
    test_ram[addr] = value;
    if (ia_wait_on_first_write) {
        z80_add_wait_states(c, ia_wait_on_first_write);
        ia_wait_on_first_write = 0;
    }
}


/** @brief Instance ze setup() s callbacky tohoto testu; PC 1000h s NOP, SP 8000h. */
static void ia_setup(void) {
    setup();
    z80_set_mread(cpu, ia_mread, NULL);
    z80_set_mwrite(cpu, ia_mwrite, NULL);
    ia_nacc = 0;
    ia_wait_on_first_write = 0;
    cpu->sp = 0x8000;
    cpu->pc = 0x1000;
    test_ram[0x1000] = 0x00;
}


/** Čekací takty, které přidá intack_cb (0 = žádné). */
static int ia_wait_in_intack;

/** @brief intack_cb: přidá ia_wait_in_intack čekacích taktů (jednou). */
static void ia_intack(z80_t *c, void *user_data) {
    (void)user_data;
    if (ia_wait_in_intack) z80_add_wait_states(c, ia_wait_in_intack);
    ia_wait_in_intack = 0;
}

/** @brief Ověří zaznamenané přístupy (druh a op_tstate). */
static void ia_check(const char *kinds, const int *tst, int n) {
    ASSERT_EQ(ia_nacc, n);
    for (int i = 0; i < n && i < ia_nacc; i++) {
        ASSERT_EQ(ia_kind[i], kinds[i]);
        ASSERT_EQ(ia_tst[i], tst[i]);
    }
}


/** @brief NMI: 11 T = 5, 3, 3; zápisy v T8 a T11. */
static void test_ia_nmi(void) {
    static const int tst[] = { 8, 11 };
    TEST_BEGIN("NMI acknowledge writes at T8 and T11");
    ia_setup();
    z80_nmi(cpu);
    step();
    ia_check("WW", tst, 2);
    TEST_END();
}


/** @brief IM 1: 13 T = 7, 3, 3; zápisy v T10 a T13. */
static void test_ia_im1(void) {
    static const int tst[] = { 10, 13 };
    TEST_BEGIN("IM 1 acknowledge writes at T10 and T13");
    ia_setup();
    cpu->iff1 = cpu->iff2 = 1;
    cpu->im = 1;
    z80_irq(cpu, 0xFF);
    step();
    ia_check("WW", tst, 2);
    TEST_END();
}


/** @brief IM 0 s RST 38h: 13 T = 7, 3, 3; zápisy v T10 a T13. */
static void test_ia_im0(void) {
    static const int tst[] = { 10, 13 };
    TEST_BEGIN("IM 0 (RST) acknowledge writes at T10 and T13");
    ia_setup();
    cpu->iff1 = cpu->iff2 = 1;
    cpu->im = 0;
    z80_irq(cpu, 0xFF);
    step();
    ia_check("WW", tst, 2);
    TEST_END();
}


/** @brief IM 2: 19 T = 7, 3, 3, 3, 3; zápisy v T10 a T13, čtení tabulky v T16 a T19. */
static void test_ia_im2(void) {
    static const int tst[] = { 10, 13, 16, 19 };
    TEST_BEGIN("IM 2 acknowledge writes at T10, T13, table reads at T16, T19");
    ia_setup();
    cpu->iff1 = cpu->iff2 = 1;
    cpu->im = 2;
    cpu->i = 0x50;
    test_ram[0x5020] = 0x00;
    test_ram[0x5021] = 0x40;
    test_ram[0x4000] = 0x00;
    z80_irq(cpu, 0x20);
    step();
    ia_check("WWRR", tst, 4);
    ASSERT_EQ(cpu->pc, 0x4001);
    TEST_END();
}


/** @brief IM 2 s čekáním 2 T v prvním zápisu: další přístupy o 2 T později. */
static void test_ia_im2_wait(void) {
    static const int tst[] = { 10, 15, 18, 21 };
    TEST_BEGIN("IM 2 acknowledge: a wait in the first write delays the rest");
    ia_setup();
    cpu->iff1 = cpu->iff2 = 1;
    cpu->im = 2;
    cpu->i = 0x50;
    test_ram[0x5020] = 0x00;
    test_ram[0x5021] = 0x40;
    ia_wait_on_first_write = 2;
    z80_irq(cpu, 0x20);
    step();
    ia_check("WWRR", tst, 4);
    TEST_END();
}

/**
 * @brief Čekací takty z intack_cb prodlouží cyklus potvrzení: IM 1 zápisy
 *        v T12 a T15, přijetí 15 T (+4 T NOP obsluhy).
 */
static void test_ia_intack_wait_im1(void) {
    static const int tst[] = { 12, 15 };
    TEST_BEGIN("IM 1 wait in intack_cb shifts writes to T12 and T15");
    ia_setup();
    z80_set_intack(cpu, ia_intack, NULL);
    ia_wait_in_intack = 2;
    cpu->iff1 = cpu->iff2 = 1;
    cpu->im = 1;
    z80_irq(cpu, 0xFF);
    ASSERT_EQ(step(), 15 + 4);
    ia_check("WW", tst, 2);
    TEST_END();
}

/** @brief Totéž v IM 0 s RST 38h: zápisy v T12 a T15. */
static void test_ia_intack_wait_im0(void) {
    static const int tst[] = { 12, 15 };
    TEST_BEGIN("IM 0 wait in intack_cb shifts RST writes to T12 and T15");
    ia_setup();
    z80_set_intack(cpu, ia_intack, NULL);
    ia_wait_in_intack = 2;
    cpu->iff1 = cpu->iff2 = 1;
    cpu->im = 0;
    z80_irq(cpu, 0xFF);
    ASSERT_EQ(step(), 15 + 4);
    ia_check("WW", tst, 2);
    TEST_END();
}

/* ========== Hlavní runner ========== */

/**
 * @brief Spustí testy T-stavu přístupů při přijetí přerušení.
 */
void test_intack_timing_all(void) {
    test_ia_nmi();
    test_ia_im1();
    test_ia_im0();
    test_ia_im2();
    test_ia_im2_wait();
    test_ia_intack_wait_im1();
    test_ia_intack_wait_im0();
}
