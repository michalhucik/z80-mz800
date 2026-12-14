/*
 * Copyright (c) 2026 Michal Hucik
 * SPDX-License-Identifier: MIT
 * https://github.com/michalhucik/z80-mz800
 */
/**
 * @file test_int_ack.c
 * @brief Výsledek přijetí INT nezávislý na nové žádosti z callbacku přijetí
 *        a čas (op_tstate), který callbacky přijetí vidí.
 *
 * Nová žádost zadaná v intack_cb (z80_int i z80_irq) patří dalšímu přijetí:
 * nesmí převzít vektor právě přijímané žádosti (dřív z80_int bez intread_cb
 * dostalo starý vektor 42h místo 00h) a nesmí změnit int_ack_vector, podle
 * kterého hostitel zapisuje log a rámec callstacku. Callbacky přijetí vidí
 * op_tstate = 0 (začátek cyklu potvrzení), ne čas předchozí instrukce.
 *
 * IM 2: I = 80h, tabulka 8000h -> 6000h, 8042h -> 7000h, 8010h -> 5000h.
 * Obsluhy 6000h, 7000h a 5000h: EI, NOP, NOP. Program 2000h: NOP (žádost
 * čeká už před prvním krokem, takže se přijme dřív, než se provede).
 * SP = F000h, IFF1 = IFF2 = 1.
 */

#include "test_framework.h"

/** Co zadá intack_cb při prvním potvrzení: 0 nic, 1 z80_int, 2 z80_irq. */
static int ak_req_kind;
static u8  ak_req_vec;
static int ak_ack_n;
/** Hodnota, kterou vrací intread_cb. */
static u8  ak_bus;
/** op_tstate viděný v callbacích přijetí (-1 = nevoláno). */
static int ak_ack_tstate;
static int ak_read_tstate;


static u8 ak_intread(z80_t *c, void *u) {
    (void)u;
    ak_read_tstate = c->op_tstate;
    return ak_bus;
}


/** @brief intack_cb: při prvním potvrzení zadá novou žádost (ak_req_kind). */
static void ak_intack(z80_t *c, void *u) {
    (void)u;
    ak_ack_tstate = c->op_tstate;
    if (ak_ack_n++ != 0) return;
    if (ak_req_kind == 1) z80_int(c);
    else if (ak_req_kind == 2) z80_irq(c, ak_req_vec);
}


/** Adresa, při jejímž M1 mread zadá z80_int (-1 = žádná). */
static int ak_int_at_m1;


/** @brief mread: při M1 na ak_int_at_m1 zadá žádost (přijme se za instrukcí). */
static u8 ak_mread(z80_t *c, u16 addr, int m1, void *u) {
    (void)u;
    if (m1 && (int)addr == ak_int_at_m1) {
        z80_int(c);
        ak_int_at_m1 = -1;
    }
    return test_ram[addr];
}


/** @brief Zápis slova do paměti testu. */
static void ak_put16(u16 a, u16 v) {
    test_ram[a] = (u8)v;
    test_ram[(u16)(a + 1)] = (u8)(v >> 8);
}


/** @brief Instance v IM 2 podle hlavičky; with_intread = připojit intread_cb. */
static void ak_setup(int with_intread) {
    static const u16 isr[] = { 0x6000, 0x7000, 0x5000 };
    setup();
    z80_set_intread(cpu, with_intread ? ak_intread : NULL, NULL);
    z80_set_intack(cpu, ak_intack, NULL);
    z80_set_mread(cpu, ak_mread, NULL);
    ak_int_at_m1 = -1;
    ak_put16(0x8000, 0x6000);
    ak_put16(0x8042, 0x7000);
    ak_put16(0x8010, 0x5000);
    for (int i = 0; i < 3; i++) test_ram[isr[i]] = 0xFB;    /* EI, pak NOP, NOP */
    ak_req_kind = 0;
    ak_req_vec = 0;
    ak_ack_n = 0;
    ak_bus = 0x00;
    ak_ack_tstate = -1;
    ak_read_tstate = -1;
    cpu->pc = 0x2000;
    cpu->sp = 0xF000;
    cpu->i = 0x80;
    cpu->im = 2;
    cpu->iff1 = 1;
    cpu->iff2 = 1;
}


/** @brief Jeden krok: z80_step, nebo dávka s rozpočtem 1 T. */
static void ak_run1(int batch) {
    if (batch) z80_execute(cpu, 1);
    else step();
}


/**
 * @brief Dvě přijetí: první z žádosti (explicitní / ze sběrnice), druhé
 *        z žádosti zadané v intack_cb. Ověří cíle a pole přijetí.
 */
static void ak_two_accepts(int batch, int first_explicit, u8 first_vec,
                           u16 want1, u8 ack1, u16 want2, u8 ack2,
                           int explicit2) {
    if (first_explicit) z80_irq(cpu, first_vec);
    else z80_int(cpu);

    /* Krok žádost přijme na vstupu a provede první instrukci obsluhy (EI). */
    ak_run1(batch);
    ASSERT_EQ(cpu->pc, (u16)(want1 + 1));
    ASSERT_EQ(cpu->int_ack_vector, ack1);
    ASSERT_EQ(cpu->int_ack_explicit, first_explicit);
    ASSERT_TRUE(cpu->int_pending);

    /* NOP (odklad po EI končí) a na jeho konci přijetí druhé žádosti. */
    ak_run1(batch);
    ASSERT_EQ(cpu->pc, want2);
    ASSERT_EQ(cpu->int_ack_vector, ack2);
    ASSERT_EQ(cpu->int_ack_explicit, explicit2);
    /* Návrat z první obsluhy: za EI a NOP (want1 + 2). */
    ASSERT_EQ(test_ram[cpu->sp] | (test_ram[(u16)(cpu->sp + 1)] << 8),
              (u16)(want1 + 2));
}


/** @brief z80_irq(42h), v ACK z80_int bez intread_cb: druhé přijetí vektor 00h. */
static void test_ak_int_during_ack_without_intread(void) {
    TEST_BEGIN("INT ack: z80_int from intack_cb without intread_cb uses 00h");
    for (int batch = 0; batch < 2; batch++) {
        ak_setup(0);
        ak_req_kind = 1;
        ak_two_accepts(batch, 1, 0x42, 0x7000, 0x42, 0x6000, 0x00, 0);
    }
    TEST_END();
}

/** @brief z80_int bez intread_cb (00h), v ACK z80_irq(42h): druhé přijetí 42h. */
static void test_ak_irq_during_ack_after_bus_request(void) {
    TEST_BEGIN("INT ack: z80_irq from intack_cb after a bus request");
    for (int batch = 0; batch < 2; batch++) {
        ak_setup(0);
        ak_req_kind = 2;
        ak_req_vec = 0x42;
        ak_two_accepts(batch, 0, 0, 0x6000, 0x00, 0x7000, 0x42, 1);
    }
    TEST_END();
}

/** @brief Explicitní 00h, v ACK z80_irq(42h): první 00h, druhé 42h. */
static void test_ak_irq_during_ack_after_explicit_zero(void) {
    TEST_BEGIN("INT ack: z80_irq from intack_cb after explicit 00h");
    for (int batch = 0; batch < 2; batch++) {
        ak_setup(1);
        ak_req_kind = 2;
        ak_req_vec = 0x42;
        ak_two_accepts(batch, 1, 0x00, 0x6000, 0x00, 0x7000, 0x42, 1);
    }
    TEST_END();
}

/** @brief Zdroj s nenulovým bajtem (10h), v ACK z80_int: obě přijetí čtou zdroj. */
static void test_ak_int_during_ack_with_intread(void) {
    TEST_BEGIN("INT ack: z80_int from intack_cb with intread_cb");
    for (int batch = 0; batch < 2; batch++) {
        ak_setup(1);
        ak_req_kind = 1;
        ak_bus = 0x10;
        ak_two_accepts(batch, 0, 0, 0x5000, 0x10, 0x5000, 0x10, 0);
    }
    TEST_END();
}

/** @brief Bez nové žádosti zůstává int_vector po přijetí = použitý vektor. */
static void test_ak_int_vector_meaning_unchanged(void) {
    TEST_BEGIN("INT ack: int_vector after acceptance is the vector used");
    ak_setup(1);
    ak_bus = 0x42;
    z80_int(cpu);
    step();                             /* přijetí a EI na 7000h */
    ASSERT_EQ(cpu->pc, 0x7001);
    ASSERT_EQ(cpu->int_vector, 0x42);
    ASSERT_EQ(cpu->int_ack_vector, 0x42);
    ASSERT_EQ(cpu->int_ack_im, 2);
    ASSERT_FALSE(cpu->int_pending);
    TEST_END();
}

/** @brief intack_cb a intread_cb vidí op_tstate = 0 po NOP i po LD BC,nn. */
static void test_ak_callbacks_see_start_of_ack(void) {
    static const u8 ops[] = { 0x00, 0x01 };
    static const int len[] = { 4, 10 };
    TEST_BEGIN("INT ack: callbacks see op_tstate 0 after NOP and LD BC,nn");
    for (int i = 0; i < 2; i++) {
        ak_setup(1);
        cpu->im = 1;
        test_ram[0x2000] = ops[i];
        ak_int_at_m1 = 0x2000;          /* žádost během instrukce */
        ASSERT_EQ(step(), len[i] + 13);
        ASSERT_EQ(cpu->pc, 0x0038);
        ASSERT_EQ(ak_ack_tstate, 0);
        ASSERT_EQ(ak_read_tstate, 0);
    }
    TEST_END();
}

/* ========== Hlavní runner ========== */

/**
 * @brief Spustí testy výsledku přijetí INT a času callbacků přijetí.
 */
void test_int_ack_all(void) {
    test_ak_int_during_ack_without_intread();
    test_ak_irq_during_ack_after_bus_request();
    test_ak_irq_during_ack_after_explicit_zero();
    test_ak_int_during_ack_with_intread();
    test_ak_int_vector_meaning_unchanged();
    test_ak_callbacks_see_start_of_ack();
}
