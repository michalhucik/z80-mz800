/*
 * Copyright (c) 2026 Michal Hucik
 * SPDX-License-Identifier: MIT
 * https://github.com/michalhucik/z80-mz800
 */
/**
 * @file test_batch_boundary.c
 * @brief Hranice instrukcí v dávce z80_execute() proti z80_step(): odklad
 *        po EI, přijetí žádosti z callbacku, post_step po instrukci a
 *        čekací takty z post_step započtené jednou.
 *
 * Dřív dávka kontrolovala přerušení a volala post_step jen po vyčerpání
 * rozpočtu a odklad po EI mazala i při návratu. Výsledek (B, návratová
 * adresa) proto závisel na velikosti dávky: dvě dávky po 4 T přijaly INT
 * hned po EI, jedna dávka 16 T až po třech instrukcích. Čekací takty
 * přidané v post_step se započetly dvakrát (i v z80_step).
 *
 * Výchozí stav: 64 KiB nulové RAM (obsluha na 0038h = NOP), PC = 2000h,
 * SP = F000h, B = 0, IM 1, IFF1 = IFF2 = 1, pokud test neurčí jinak.
 */

#include "test_framework.h"

/** @brief Co udělá zápis na port nebo do paměti 3000h. */
typedef enum {
    BB_TRIG_NONE = 0,  /**< nic */
    BB_TRIG_IRQ,       /**< z80_irq(cpu, 0xFF) */
    BB_TRIG_INT,       /**< z80_int(cpu) (vektor ze sběrnice) */
    BB_TRIG_NMI,       /**< z80_nmi(cpu) */
} bb_trig_t;

static bb_trig_t bb_trig_out;   /**< Spouštěč při OUT (jednou). */
static bb_trig_t bb_trig_mem;   /**< Spouštěč při zápisu na 3000h (jednou). */
static bb_trig_t bb_trig_post;  /**< Spouštěč v prvním post_step. */
static int bb_post_wait;        /**< WAIT přidaný v prvním post_step. */
static int bb_post_calls;       /**< Počet volání post_step. */
static u16 bb_post_pc[16];      /**< PC při jednotlivých voláních post_step. */
/** Název testu s rozpočtem dávky (pro výpis selhání v cyklu přes rozpočty). */
static char bb_name[128];

/**
 * @brief Provede spouštěč a vypne ho.
 * @param c Ukazatel na CPU instanci.
 * @param t Spouštěč (po návratu BB_TRIG_NONE).
 */
static void bb_fire(z80_t *c, bb_trig_t *t) {
    switch (*t) {
        case BB_TRIG_IRQ: z80_irq(c, 0xFF); break;
        case BB_TRIG_INT: z80_int(c); break;
        case BB_TRIG_NMI: z80_nmi(c); break;
        default: break;
    }
    *t = BB_TRIG_NONE;
}

/** @brief Zápis do paměti; zápis na 3000h provede bb_trig_mem. */
static void bb_mwrite(z80_t *c, u16 addr, u8 v, void *u) {
    (void)u;
    test_ram[addr] = v;
    if (addr == 0x3000) bb_fire(c, &bb_trig_mem);
}

/** @brief Zápis na port; provede bb_trig_out. */
static void bb_pwrite(z80_t *c, u16 port, u8 v, void *u) {
    (void)port; (void)v; (void)u;
    bb_fire(c, &bb_trig_out);
}

/** @brief Vektor ze sběrnice (z80_int): FFh. */
static u8 bb_intread(z80_t *c, void *u) {
    (void)c; (void)u;
    return 0xFF;
}

/** @brief Post_step: zaznamená PC, v prvním volání přidá WAIT a provede bb_trig_post. */
static void bb_post_step(z80_t *c, void *u) {
    (void)u;
    if (bb_post_calls < 16) bb_post_pc[bb_post_calls] = z80_get_reg(c, Z80_REG_PC);
    if (bb_post_calls == 0) {
        if (bb_post_wait) z80_add_wait_states(c, bb_post_wait);
        bb_fire(c, &bb_trig_post);
    }
    bb_post_calls++;
}

/** @brief Nová CPU instance ve výchozím stavu souboru. */
static void bb_setup(void) {
    setup();
    bb_trig_out = bb_trig_mem = bb_trig_post = BB_TRIG_NONE;
    bb_post_wait = 0;
    bb_post_calls = 0;
    z80_set_mwrite(cpu, bb_mwrite, NULL);
    z80_set_pwrite(cpu, bb_pwrite, NULL);
    z80_set_intread(cpu, bb_intread, NULL);
    cpu->pc = 0x2000;
    cpu->sp = 0xF000;
    cpu->bc.w = 0x0000;
    cpu->im = 1;
    cpu->iff1 = 1;
    cpu->iff2 = 1;
}

/** @brief Uloží program od 2000h. */
static void bb_load(const u8 *code, int n) {
    load_bytes(0x2000, code, n);
}

/**
 * @brief Běží, dokud total_cycles nedosáhne want_total.
 *
 * budget > 0: opakované z80_execute(budget); budget == 0: z80_step;
 * budget < 0: střídání z80_step a z80_execute(-budget).
 *
 * @param budget     Rozpočet dávky (viz výše).
 * @param want_total Cílová hodnota cpu->total_cycles.
 */
static void bb_run_until(int budget, u32 want_total) {
    int i = 0;
    while (cpu->total_cycles < want_total && i < 1000) {
        if (budget > 0) z80_execute(cpu, budget);
        else if (budget == 0 || (i & 1) == 0) (void)step();
        else z80_execute(cpu, -budget);
        i++;
    }
    ASSERT_TRUE(i < 1000);   /* smyčka skončila */
}

/** @brief Uložená návratová adresa na vrcholu zásobníku. */
static u16 bb_stacked(void) {
    return (u16)(test_ram[cpu->sp] | (test_ram[(u16)(cpu->sp + 1)] << 8));
}

/** @brief Rozpočty dávky pro testy odkladu (0 = z80_step, < 0 = střídání). */
static const int bb_budgets[] = { 0, 1, 4, 5, 7, 8, 16, -1, -5, -16 };
#define BB_N_BUDGETS ((int)(sizeof(bb_budgets) / sizeof(bb_budgets[0])))

/**
 * @brief Připraví jeden běh cyklu přes rozpočty: nová instance, program,
 *        IFF 0/0, čekající INT (z80_irq FFh), název testu s rozpočtem.
 * @param base   Základní název testu.
 * @param k      Index rozpočtu v bb_budgets.
 * @param code   Program od 2000h.
 * @param n      Délka programu.
 */
static void bb_prepare_budget_run(const char *base, int k, const u8 *code, int n) {
    bb_setup();
    bb_load(code, n);
    cpu->iff1 = cpu->iff2 = 0;
    z80_irq(cpu, 0xFF);
    snprintf(bb_name, sizeof(bb_name), "%s (budget %d)", base, bb_budgets[k]);
    current_test_name = bb_name;
}

/* ===== Odklad po EI nezávislý na velikosti dávky ===== */

/** @brief EI a tři INC B, INT čeká od začátku: vždy právě jedno INC B, 21 T. */
static void test_ei_inc_b_any_budget(void) {
    static const u8 code[] = { 0xFB, 0x04, 0x04, 0x04 };
    static const char *name = "EI; INC B: INT after exactly one INC B for any budget";
    TEST_BEGIN(name);
    for (int k = 0; k < BB_N_BUDGETS; k++) {
        bb_prepare_budget_run(name, k, code, (int)sizeof(code));
        bb_run_until(bb_budgets[k], 21);
        ASSERT_EQ(cpu->total_cycles, 21);
        ASSERT_EQ(cpu->bc.h, 1);
        ASSERT_EQ(cpu->pc, 0x0038);
        ASSERT_EQ(cpu->sp, 0xEFFE);
        ASSERT_EQ(bb_stacked(), 0x2002);
    }
    TEST_END();
}

/** @brief Dávka končící hned po EI odklad nemaže. */
static void test_batch_ei_delay_survives_end(void) {
    static const u8 code[] = { 0xFB, 0x00 };
    TEST_BEGIN("batch ending right after EI keeps ei_delay");
    bb_setup();
    bb_load(code, (int)sizeof(code));
    cpu->iff1 = cpu->iff2 = 0;
    z80_execute(cpu, 4);
    ASSERT_TRUE(cpu->ei_delay);
    ASSERT_EQ(cpu->pc, 0x2001);
    TEST_END();
}

/** @brief EI EI INC B: druhé EI odklad obnoví, návrat 2003h, B = 1. */
static void test_ei_ei_inc_b(void) {
    static const u8 code[] = { 0xFB, 0xFB, 0x04, 0x04 };
    static const char *name = "EI; EI; INC B: INT after the INC B";
    TEST_BEGIN(name);
    for (int k = 0; k < BB_N_BUDGETS; k++) {
        bb_prepare_budget_run(name, k, code, (int)sizeof(code));
        bb_run_until(bb_budgets[k], 25);
        ASSERT_EQ(cpu->total_cycles, 25);
        ASSERT_EQ(cpu->bc.h, 1);
        ASSERT_EQ(cpu->pc, 0x0038);
        ASSERT_EQ(bb_stacked(), 0x2003);
    }
    TEST_END();
}

/** @brief EI DI: INT se nepřijme a zůstane čekat (program končí HALT). */
static void test_ei_di(void) {
    static const u8 code[] = { 0xFB, 0xF3, 0x04, 0x04, 0x04, 0x76 };
    static const char *name = "EI; DI: INT is not accepted and stays pending";
    TEST_BEGIN(name);
    for (int k = 0; k < BB_N_BUDGETS; k++) {
        bb_prepare_budget_run(name, k, code, (int)sizeof(code));
        bb_run_until(bb_budgets[k], 24);
        ASSERT_TRUE(z80_is_halted(cpu));
        ASSERT_EQ(cpu->bc.h, 3);
        ASSERT_TRUE(cpu->int_pending);
        ASSERT_EQ(cpu->iff1, 0);
        ASSERT_EQ(cpu->sp, 0xF000);
    }
    TEST_END();
}

/** @brief EI HALT: INT po HALT, návratová adresa za HALT (2002h). */
static void test_ei_halt(void) {
    static const u8 code[] = { 0xFB, 0x76 };
    static const char *name = "EI; HALT: INT after HALT returns behind HALT";
    TEST_BEGIN(name);
    for (int k = 0; k < BB_N_BUDGETS; k++) {
        bb_prepare_budget_run(name, k, code, (int)sizeof(code));
        bb_run_until(bb_budgets[k], 21);
        ASSERT_EQ(cpu->total_cycles, 21);
        ASSERT_FALSE(z80_is_halted(cpu));
        ASSERT_EQ(cpu->pc, 0x0038);
        ASSERT_EQ(bb_stacked(), 0x2002);
    }
    TEST_END();
}

/** @brief EI LD SP,9000h (SP = C000h): návrat 2004h na 8FFEh, BFFEh nedotčené. */
static void test_ei_ld_sp(void) {
    static const u8 code[] = { 0xFB, 0x31, 0x00, 0x90, 0x00 };
    static const char *name = "EI; LD SP,nn: INT pushes to the new stack";
    TEST_BEGIN(name);
    for (int k = 0; k < BB_N_BUDGETS; k++) {
        bb_prepare_budget_run(name, k, code, (int)sizeof(code));
        cpu->sp = 0xC000;
        bb_run_until(bb_budgets[k], 27);
        ASSERT_EQ(cpu->total_cycles, 27);
        ASSERT_EQ(cpu->sp, 0x8FFE);
        ASSERT_EQ(test_ram[0x8FFE], 0x04);
        ASSERT_EQ(test_ram[0x8FFF], 0x20);
        ASSERT_EQ(test_ram[0xBFFE], 0x00);
        ASSERT_EQ(test_ram[0xBFFF], 0x00);
    }
    TEST_END();
}

/** @brief Ignorovaný prefix DD před INC B: INT až za celou instrukcí (2003h). */
static void test_ei_ignored_prefix(void) {
    static const u8 code[] = { 0xFB, 0xDD, 0x04, 0x04 };
    static const char *name = "EI; DD INC B: INT after the whole instruction";
    TEST_BEGIN(name);
    for (int k = 0; k < BB_N_BUDGETS; k++) {
        bb_prepare_budget_run(name, k, code, (int)sizeof(code));
        bb_run_until(bb_budgets[k], 25);
        ASSERT_EQ(cpu->total_cycles, 25);
        ASSERT_EQ(cpu->bc.h, 1);
        ASSERT_EQ(bb_stacked(), 0x2003);
    }
    TEST_END();
}

/** @brief Platný prefix: EI LD IX,1234h, INT za LD IX (2005h). */
static void test_ei_valid_prefix(void) {
    static const u8 code[] = { 0xFB, 0xDD, 0x21, 0x34, 0x12, 0x04 };
    static const char *name = "EI; LD IX,nn: INT after LD IX";
    TEST_BEGIN(name);
    for (int k = 0; k < BB_N_BUDGETS; k++) {
        bb_prepare_budget_run(name, k, code, (int)sizeof(code));
        bb_run_until(bb_budgets[k], 31);
        ASSERT_EQ(cpu->total_cycles, 31);
        ASSERT_EQ(cpu->ix.w, 0x1234);
        ASSERT_EQ(bb_stacked(), 0x2005);
    }
    TEST_END();
}

/**
 * @brief EI LDIR s BC = 3 a čekajícím INT: přijetí po prvním opakování,
 *        návrat na LDIR (2001h).
 *
 * Bez EI by jádro přijalo INT už na vstupu před LDIR.
 */
static void test_ldir_interruptible(void) {
    static const u8 code[] = { 0xFB, 0xED, 0xB0 };
    static const char *name = "EI; LDIR: INT after the first repeat";
    TEST_BEGIN(name);
    for (int k = 0; k < BB_N_BUDGETS; k++) {
        bb_prepare_budget_run(name, k, code, (int)sizeof(code));
        cpu->hl.w = 0x4000;
        cpu->de.w = 0x5000;
        cpu->bc.w = 0x0003;
        bb_run_until(bb_budgets[k], 4 + 21 + 13);
        ASSERT_EQ(cpu->total_cycles, 4 + 21 + 13);
        ASSERT_EQ(cpu->bc.w, 0x0002);
        ASSERT_EQ(cpu->pc, 0x0038);
        ASSERT_EQ(bb_stacked(), 0x2001);
    }
    TEST_END();
}

/* ===== Žádost z callbacku, post_step, WAIT jednou ===== */

/** OUT (10h),A a tři INC B. */
static const u8 bb_out_prog[] = { 0xD3, 0x10, 0x04, 0x04, 0x04 };

/** @brief OUT vyvolá INT: dávka 23 T přijme hned za OUT (11 + 13 = 24 T, návrat 2002h). */
static void test_irq_from_out_batch(void) {
    TEST_BEGIN("INT requested by OUT is accepted right after OUT in a batch");
    bb_setup();
    bb_load(bb_out_prog, (int)sizeof(bb_out_prog));
    bb_trig_out = BB_TRIG_IRQ;
    ASSERT_EQ(z80_execute(cpu, 23), 24);
    ASSERT_EQ(cpu->bc.h, 0);
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ(bb_stacked(), 0x2002);
    TEST_END();
}

/** @brief Zápis do paměti vyvolá INT: LD (3000h),A + přijetí = 13 + 13 T. */
static void test_irq_from_mem_batch(void) {
    static const u8 code[] = { 0x32, 0x00, 0x30, 0x04, 0x04 };
    TEST_BEGIN("INT requested by a memory write is accepted right after it");
    bb_setup();
    bb_load(code, (int)sizeof(code));
    bb_trig_mem = BB_TRIG_IRQ;
    ASSERT_EQ(z80_execute(cpu, 23), 26);
    ASSERT_EQ(cpu->bc.h, 0);
    ASSERT_EQ(bb_stacked(), 0x2003);
    TEST_END();
}

/** @brief post_step zadá INT po OUT: přijetí na téže hranici. */
static void test_irq_from_post_step_batch(void) {
    TEST_BEGIN("INT requested in post_step is accepted at the same boundary");
    bb_setup();
    bb_load(bb_out_prog, (int)sizeof(bb_out_prog));
    z80_set_post_step(cpu, bb_post_step, NULL);
    bb_trig_post = BB_TRIG_IRQ;
    ASSERT_EQ(z80_execute(cpu, 23), 24);
    ASSERT_EQ(cpu->bc.h, 0);
    ASSERT_EQ(bb_stacked(), 0x2002);
    ASSERT_EQ(bb_post_calls, 1);
    TEST_END();
}

/** @brief OUT vyvolá NMI: 11 + 11 T, PC 0066h, návrat 2002h. */
static void test_nmi_from_out_batch(void) {
    TEST_BEGIN("NMI requested by OUT is accepted right after OUT in a batch");
    bb_setup();
    bb_load(bb_out_prog, (int)sizeof(bb_out_prog));
    bb_trig_out = BB_TRIG_NMI;
    ASSERT_EQ(z80_execute(cpu, 20), 22);
    ASSERT_EQ(cpu->pc, 0x0066);
    ASSERT_EQ(bb_stacked(), 0x2002);
    TEST_END();
}

/** @brief Maskovaný INT z OUT dávku nepřeruší: tři INC B, žádost čeká. */
static void test_masked_irq_from_out_batch(void) {
    TEST_BEGIN("masked INT requested by OUT does not stop the batch");
    bb_setup();
    bb_load(bb_out_prog, (int)sizeof(bb_out_prog));
    cpu->iff1 = cpu->iff2 = 0;
    bb_trig_out = BB_TRIG_IRQ;
    ASSERT_EQ(z80_execute(cpu, 23), 23);
    ASSERT_EQ(cpu->bc.h, 3);
    ASSERT_TRUE(cpu->int_pending);
    TEST_END();
}

/** @brief Maskovaný INT čekající od začátku dávku nepřeruší: čtyři NOP, PC 2004h. */
static void test_masked_pending_int_batch(void) {
    TEST_BEGIN("masked pending INT does not stop the batch");
    bb_setup();
    cpu->iff1 = cpu->iff2 = 0;
    z80_int(cpu);
    ASSERT_EQ(z80_execute(cpu, 16), 16);
    ASSERT_EQ(cpu->pc, 0x2004);
    ASSERT_TRUE(cpu->int_pending);
    TEST_END();
}

/** @brief post_step po každé instrukci dávky: čtyři NOP, čtyři volání, PC 2001h až 2004h. */
static void test_post_step_per_instruction(void) {
    TEST_BEGIN("post_step is called after every instruction of a batch");
    bb_setup();
    z80_set_post_step(cpu, bb_post_step, NULL);
    ASSERT_EQ(z80_execute(cpu, 16), 16);
    ASSERT_EQ(bb_post_calls, 4);
    for (int i = 0; i < 4; i++) ASSERT_EQ(bb_post_pc[i], 0x2001 + i);
    TEST_END();
}

/** @brief Přijetí přerušení post_step nevolá: OUT + INT = jedno volání (dávka 1 T). */
static void test_post_step_not_for_accept(void) {
    TEST_BEGIN("interrupt acceptance does not call post_step");
    bb_setup();
    bb_load(bb_out_prog, (int)sizeof(bb_out_prog));
    z80_set_post_step(cpu, bb_post_step, NULL);
    bb_trig_out = BB_TRIG_IRQ;
    ASSERT_EQ(z80_execute(cpu, 1), 24);
    ASSERT_EQ(bb_post_calls, 1);
    TEST_END();
}

/** @brief WAIT z post_step jen v prvním kroku: z80_step 6 T a pak 4 T, wait_cycles 0. */
static void test_post_step_wait_once_step(void) {
    TEST_BEGIN("WAIT from post_step is counted once in z80_step");
    bb_setup();
    z80_set_post_step(cpu, bb_post_step, NULL);
    bb_post_wait = 2;
    ASSERT_EQ(step(), 6);
    ASSERT_EQ(cpu->wait_cycles, 0);
    ASSERT_EQ(step(), 4);
    ASSERT_EQ(cpu->wait_cycles, 0);
    ASSERT_EQ(cpu->total_cycles, 10);
    TEST_END();
}

/** @brief WAIT z post_step a INT z OUT v jednom kroku: 11 + 2 + 13 = 26 T. */
static void test_post_step_wait_with_int_step(void) {
    TEST_BEGIN("WAIT from post_step and INT from OUT in one z80_step");
    bb_setup();
    bb_load(bb_out_prog, (int)sizeof(bb_out_prog));
    z80_set_post_step(cpu, bb_post_step, NULL);
    bb_post_wait = 2;
    bb_trig_out = BB_TRIG_IRQ;
    ASSERT_EQ(step(), 26);
    ASSERT_EQ(cpu->wait_cycles, 0);
    ASSERT_EQ(bb_stacked(), 0x2002);
    TEST_END();
}

/** @brief Totéž v dávce: 26 T a další instrukce obsluhy bez WAIT navíc. */
static void test_post_step_wait_with_int_batch(void) {
    TEST_BEGIN("WAIT from post_step and INT from OUT in one batch");
    bb_setup();
    bb_load(bb_out_prog, (int)sizeof(bb_out_prog));
    z80_set_post_step(cpu, bb_post_step, NULL);
    bb_post_wait = 2;
    bb_trig_out = BB_TRIG_IRQ;
    ASSERT_EQ(z80_execute(cpu, 26), 26);
    ASSERT_EQ(26 + z80_execute(cpu, 1), 30);   /* NOP na 0038h */
    ASSERT_EQ(cpu->total_cycles, 30);
    ASSERT_EQ(cpu->wait_cycles, 0);
    TEST_END();
}

/* ========== Hlavní runner ========== */

/**
 * @brief Spustí testy hranic instrukcí v dávce a v z80_step.
 */
void test_batch_boundary_all(void) {
    test_ei_inc_b_any_budget();
    test_batch_ei_delay_survives_end();
    test_ei_ei_inc_b();
    test_ei_di();
    test_ei_halt();
    test_ei_ld_sp();
    test_ei_ignored_prefix();
    test_ei_valid_prefix();
    test_ldir_interruptible();
    test_irq_from_out_batch();
    test_irq_from_mem_batch();
    test_irq_from_post_step_batch();
    test_nmi_from_out_batch();
    test_masked_irq_from_out_batch();
    test_masked_pending_int_batch();
    test_post_step_per_instruction();
    test_post_step_not_for_accept();
    test_post_step_wait_once_step();
    test_post_step_wait_with_int_step();
    test_post_step_wait_with_int_batch();
}
