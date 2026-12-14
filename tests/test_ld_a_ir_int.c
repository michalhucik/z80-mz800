/*
 * Copyright (c) 2026 Michal Hucik
 * SPDX-License-Identifier: MIT
 * https://github.com/michalhucik/z80-mz800
 */
/**
 * @file test_ld_a_ir_int.c
 * @brief P/V po LD A,I a LD A,R, když CPU hned na konci instrukce přijme přerušení.
 *
 * LD A,I a LD A,R zapíší A a příznaky až během výběru opkódu následující
 * instrukce (floooh, Z80 instruction timing, simulace netlistu). Přijme-li
 * CPU na konci instrukce maskované přerušení, je tím cyklem M1 přijetí, kdy
 * jsou IFF1 i IFF2 už vynulované: P/V = 0. Zilog UM0080 u obou instrukcí:
 * "If an interrupt occurs during execution of this instruction, the parity
 * flag contains a 0." Změřeno na MZ-800 (Sharp LH0080A) 2026-12-13: P/V = 0,
 * za další instrukcí P/V = 1.
 *
 * Přijetí NMI P/V nemění (NMI IFF2 nenuluje; hypotéza, neměřeno).
 *
 * Jádro přijímá přerušení samo: na konci kroku (žádost čekala nebo ji zadal
 * callback během instrukce či post_step) a na vstupu dalšího kroku (žádost
 * zadaná mezi kroky). Hranice za LD A,I platí v obou případech, dokud
 * nezačne další instrukce. Přijetí na vstupu kroku provede ještě první
 * instrukci obsluhy (na 0038h HALT, 4 T).
 *
 * Výchozí stav: IFF 1/1, IM 1, SP 9000h, I 40h, R 10h, carry 1; na 2000h
 * ED op, pak NOP, NOP; na 0038h HALT.
 */

#include "test_framework.h"

/** Post_step jednou zadá z80_int (žádost hned za dokončenou instrukcí). */
static int ldir_int_from_post_step;

/**
 * @brief Post_step: při nastaveném ldir_int_from_post_step jednou zadá INT.
 * @param c Ukazatel na CPU instanci.
 * @param u Uživatelská data (nepoužita).
 */
static void ldir_post_step(z80_t *c, void *u) {
    (void)u;
    if (ldir_int_from_post_step) {
        ldir_int_from_post_step = 0;
        z80_int(c);
    }
}

/** @brief Příznak P/V v F (0 / 1). */
static int ldir_pv(void) { return (cpu->af.l & Z80_FLAG_PV) ? 1 : 0; }

/** @brief 16bitové slovo na adrese (little endian). */
static u16 ldir_word_at(u16 a) {
    return (u16)(test_ram[a] | (test_ram[(u16)(a + 1)] << 8));
}

/**
 * @brief Nová CPU instance ve výchozím stavu souboru.
 * @param op Druhý bajt instrukce (57h LD A,I, 5Fh LD A,R).
 */
static void ldir_setup(u8 op) {
    setup();
    ldir_int_from_post_step = 0;
    test_ram[0x2000] = 0xED;
    test_ram[0x2001] = op;
    test_ram[0x2002] = 0x00;  /* NOP */
    test_ram[0x2003] = 0x00;  /* NOP */
    test_ram[0x0038] = 0x76;  /* HALT */
    cpu->pc = 0x2000;
    cpu->sp = 0x9000;
    cpu->im = 1;
    cpu->iff1 = 1;
    cpu->iff2 = 1;
    cpu->i = 0x40;
    cpu->r = 0x10;
    cpu->af.l = Z80_FLAG_C;
}

/**
 * @brief Provede LD A,I / LD A,R a ověří výsledek instrukce (9 T, P/V = IFF2).
 *
 * Nic nečeká, kontrola na konci kroku nic nepřijme a značku ld_a_ir
 * nespotřebuje.
 *
 * @param op Druhý bajt instrukce.
 */
static void ldir_step_ld(u8 op) {
    ASSERT_EQ(step(), 9);
    ASSERT_EQ(cpu->pc, 0x2002);
    /* LD A,R: dva M1 (ED, 5F) zvýší R na 12h dřív, než se R čte. */
    ASSERT_EQ(cpu->af.h, op == 0x57 ? 0x40 : 0x12);
    ASSERT_EQ(ldir_pv(), 1);
    ASSERT_TRUE(cpu->af.l & Z80_FLAG_C);
    ASSERT_TRUE(cpu->ld_a_ir);
}

/**
 * @brief Žádost INT mezi kroky; další krok ji přijme na vstupu a provede
 *        HALT na 0038h.
 * @return T-stavy kroku (13 přijetí + 4 HALT).
 */
static int ldir_accept_int(void) {
    z80_int(cpu);
    return step();
}

/** @brief INT hned za LD A,I / LD A,R: P/V = 0, návrat 2002h. */
static void ldir_check_int_right_after(u8 op) {
    ldir_setup(op);
    ldir_step_ld(op);
    ASSERT_EQ(ldir_accept_int(), 13 + 4);
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_TRUE(cpu->halted);
    ASSERT_EQ(cpu->sp, 0x8FFE);
    ASSERT_EQ(ldir_word_at(0x8FFE), 0x2002);
    ASSERT_EQ(ldir_pv(), 0);
    ASSERT_TRUE(cpu->af.l & Z80_FLAG_C);
    ASSERT_FALSE(cpu->ld_a_ir);
    ASSERT_EQ(cpu->iff1, 0);
    ASSERT_EQ(cpu->iff2, 0);
}

/** @brief LD A,I, hned INT: P/V = 0. */
static void test_ldai_int_right_after(void) {
    TEST_BEGIN("LD A,I followed by INT clears P/V");
    ldir_check_int_right_after(0x57);
    TEST_END();
}

/** @brief LD A,R, hned INT: P/V = 0. */
static void test_ldar_int_right_after(void) {
    TEST_BEGIN("LD A,R followed by INT clears P/V");
    ldir_check_int_right_after(0x5F);
    TEST_END();
}

/** @brief LD A,I, NOP, INT: značka zanikla, P/V = 1, návrat 2003h. */
static void test_ldai_nop_then_int(void) {
    TEST_BEGIN("LD A,I, NOP, INT keeps P/V = 1");
    ldir_setup(0x57);
    ldir_step_ld(0x57);
    ASSERT_EQ(step(), 4);         /* NOP */
    ASSERT_FALSE(cpu->ld_a_ir);
    ASSERT_EQ(ldir_accept_int(), 13 + 4);
    ASSERT_EQ(ldir_word_at(0x8FFE), 0x2003);
    ASSERT_EQ(ldir_pv(), 1);
    TEST_END();
}

/** @brief LD A,I, NOP bez přijetí: značka zanikne i bez přerušení. */
static void test_ldai_nop_no_accept(void) {
    TEST_BEGIN("LD A,I, NOP without INT drops the flag");
    ldir_setup(0x57);
    ldir_step_ld(0x57);
    ASSERT_EQ(step(), 4);         /* NOP */
    ASSERT_FALSE(cpu->ld_a_ir);
    ASSERT_EQ(ldir_pv(), 1);
    ASSERT_EQ(cpu->sp, 0x9000);
    TEST_END();
}

/**
 * @brief INT zadaný v post_step hned za LD A,I se přijme na téže hranici
 *        v témže kroku (9 + 13 T): P/V = 0, obsluha ještě neběžela.
 */
static void test_ldai_int_from_post_step(void) {
    TEST_BEGIN("LD A,I with INT from post_step clears P/V in the same step");
    ldir_setup(0x57);
    z80_set_post_step(cpu, ldir_post_step, NULL);
    ldir_int_from_post_step = 1;
    ASSERT_EQ(step(), 9 + 13);
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_FALSE(cpu->halted);
    ASSERT_EQ(ldir_word_at(0x8FFE), 0x2002);
    ASSERT_EQ(ldir_pv(), 0);
    ASSERT_FALSE(cpu->ld_a_ir);
    TEST_END();
}

/** @brief NMI hned za LD A,I: P/V se nemění (IFF2 = 1), značka zanikne. */
static void test_ldai_nmi_right_after(void) {
    TEST_BEGIN("LD A,I followed by NMI keeps P/V");
    ldir_setup(0x57);
    ldir_step_ld(0x57);
    z80_nmi(cpu);
    ASSERT_EQ(step(), 11 + 4);    /* přijetí NMI + NOP na 0066h */
    ASSERT_EQ(cpu->pc, 0x0067);
    ASSERT_EQ(ldir_word_at(0x8FFE), 0x2002);
    ASSERT_EQ(ldir_pv(), 1);
    ASSERT_FALSE(cpu->ld_a_ir);
    ASSERT_EQ(cpu->iff1, 0);
    ASSERT_EQ(cpu->iff2, 1);
    TEST_END();
}

/** @brief Dvě LD A,I/R za sebou, INT po druhé: platí značka druhé (P/V = 0). */
static void test_two_ld_then_int(void) {
    TEST_BEGIN("LD A,I, LD A,R, INT clears P/V");
    ldir_setup(0x57);
    test_ram[0x2002] = 0xED;
    test_ram[0x2003] = 0x5F;      /* LD A,R */
    ldir_step_ld(0x57);
    ASSERT_EQ(step(), 9);         /* LD A,R */
    ASSERT_TRUE(cpu->ld_a_ir);
    ASSERT_EQ(ldir_pv(), 1);
    ASSERT_EQ(ldir_accept_int(), 13 + 4);
    ASSERT_EQ(ldir_word_at(0x8FFE), 0x2004);
    ASSERT_EQ(ldir_pv(), 0);
    TEST_END();
}

/** @brief z80_reset značku smaže. */
static void test_ldir_reset_clears_flag(void) {
    TEST_BEGIN("z80_reset clears the LD A,I/R flag");
    ldir_setup(0x57);
    ldir_step_ld(0x57);
    z80_reset(cpu);
    ASSERT_FALSE(cpu->ld_a_ir);
    TEST_END();
}

/**
 * @brief EI; LD A,I s čekajícím INT: INT se přijme na konci LD A,I (ne po EI).
 *
 * Celkem 4 + 9 + 13 = 26 T, P/V = 0, návrat 2002h.
 */
static void test_ei_ldai_pending_int(void) {
    TEST_BEGIN("EI; LD A,I with pending INT clears P/V");
    ldir_setup(0x57);
    cpu->pc = 0x1FFF;
    test_ram[0x1FFF] = 0xFB;      /* EI */
    cpu->iff1 = 0;
    cpu->iff2 = 0;
    z80_int(cpu);
    u32 t0 = cpu->total_cycles;

    ASSERT_EQ(step(), 4);         /* EI, INT odložen */
    ASSERT_EQ(cpu->pc, 0x2000);
    ASSERT_EQ(step(), 9 + 13);    /* LD A,I + přijetí INT */
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ((u32)(cpu->total_cycles - t0), 26);
    ASSERT_EQ(ldir_word_at(0x8FFE), 0x2002);
    ASSERT_EQ(ldir_pv(), 0);
    ASSERT_FALSE(cpu->ld_a_ir);
    TEST_END();
}

/* ========== Hlavní runner ========== */

/**
 * @brief Spustí testy P/V po LD A,I a LD A,R při přijetí přerušení.
 */
void test_ld_a_ir_int_all(void) {
    test_ldai_int_right_after();
    test_ldar_int_right_after();
    test_ldai_nop_then_int();
    test_ldai_nop_no_accept();
    test_ldai_int_from_post_step();
    test_ldai_nmi_right_after();
    test_two_ld_then_int();
    test_ldir_reset_clears_flag();
    test_ei_ldai_pending_int();
}
