/*
 * Copyright (c) 2026 Michal Hucik
 * SPDX-License-Identifier: MIT
 * https://github.com/michalhucik/z80-mz800
 */
/**
 * @file test_int_vector_source.c
 * @brief Zdroj vektoru maskovaného přerušení: explicitní (z80_irq, i 00h)
 *        proti čtení ze sběrnice (z80_int, callback intread_cb).
 *
 * Dřív rozhodovala podmínka int_vector == 0, takže z80_irq(cpu, 0x00) četlo
 * vektor ze sběrnice. Nově rozhoduje příznak int_vector_valid.
 *
 * IM 2, I = 80h, na 8000h záznam 6000h, na 8042h záznam 7000h; v obsluhách
 * (6000h, 7000h, 0038h, 0066h) je HALT. Callback intread_cb počítá volání
 * a vrací ivs_bus. Žádost se zadá mezi kroky a přijme ji vstup dalšího
 * kroku, který pak provede HALT obsluhy (4 T); PC tak zůstane na adrese
 * obsluhy.
 */

#include "test_framework.h"

/** Co vrátí intread_cb. */
static u8  ivs_bus;
/** Počet volání intread_cb. */
static int ivs_intread_calls;
/** Počet volání intack_cb. */
static int ivs_intack_calls;
/** intack_cb jednou zadá z80_irq(0x42). */
static int ivs_irq_from_intack;

/**
 * @brief Callback čtení vektoru ze sběrnice.
 * @param c Ukazatel na CPU instanci (nepoužit).
 * @param u Uživatelská data (nepoužita).
 * @return ivs_bus.
 */
static u8 ivs_intread(z80_t *c, void *u) {
    (void)c; (void)u;
    ivs_intread_calls++;
    return ivs_bus;
}

/**
 * @brief Callback potvrzení přerušení; při ivs_irq_from_intack jednou zadá
 *        novou žádost z80_irq(0x42).
 * @param c Ukazatel na CPU instanci.
 * @param u Uživatelská data (nepoužita).
 */
static void ivs_intack(z80_t *c, void *u) {
    (void)u;
    ivs_intack_calls++;
    if (ivs_irq_from_intack) {
        ivs_irq_from_intack = 0;
        z80_irq(c, 0x42);
    }
}

/** @brief Nová CPU instance ve výchozím stavu souboru (IM 2, I = 80h, IFF 1/1). */
static void ivs_setup(void) {
    setup();
    ivs_bus = 0xFF;
    ivs_intread_calls = 0;
    ivs_intack_calls = 0;
    ivs_irq_from_intack = 0;
    z80_set_intread(cpu, ivs_intread, NULL);
    z80_set_intack(cpu, ivs_intack, NULL);
    test_ram[0x8000] = 0x00; test_ram[0x8001] = 0x60;   /* vektor 00h -> 6000h */
    test_ram[0x8042] = 0x00; test_ram[0x8043] = 0x70;   /* vektor 42h -> 7000h */
    test_ram[0x6000] = 0x76;                            /* HALT */
    test_ram[0x7000] = 0x76;
    test_ram[0x0038] = 0x76;
    test_ram[0x0066] = 0x76;
    cpu->pc = 0x2000;
    cpu->sp = 0xF000;
    cpu->im = 2;
    cpu->i = 0x80;
    cpu->iff1 = 1;
    cpu->iff2 = 1;
}

/** @brief Krok s přijetím čekající žádosti; ověří 19 T (IM 2) nebo 13 T (IM 1) + HALT 4 T. */
static void ivs_accept(void) {
    int t = step();
    ASSERT_EQ(t, (cpu->im == 2 ? 19 : 13) + 4);
}

/**
 * @brief Řádek tabulky: druh žádosti, co vrací sběrnice, počet volání, cíl.
 * @param explicit_req 1 = z80_irq(vec), 0 = z80_int.
 * @param vec          Vektor explicitní žádosti.
 * @param bus          Co vrátí intread_cb.
 * @param want_calls   Očekávaný počet volání intread_cb.
 * @param want_pc      Očekávaná adresa obsluhy.
 */
static void ivs_check_row(int explicit_req, u8 vec, u8 bus, int want_calls, u16 want_pc) {
    ivs_bus = bus;
    if (explicit_req) z80_irq(cpu, vec); else z80_int(cpu);
    ivs_accept();
    ASSERT_EQ(ivs_intread_calls, want_calls);
    ASSERT_EQ(ivs_intack_calls, 1);
    ASSERT_EQ(cpu->pc, want_pc);
    ASSERT_EQ(cpu->wz.w, want_pc);
    ASSERT_FALSE(cpu->int_pending);
    ASSERT_FALSE(cpu->int_vector_valid);
}

/** @brief z80_irq(00h), sběrnice by dala 42h: callback se nevolá, cíl 6000h. */
static void test_irq_00_is_explicit(void) {
    TEST_BEGIN("z80_irq(00h) is an explicit vector, bus not read");
    ivs_setup();
    ivs_check_row(1, 0x00, 0x42, 0, 0x6000);
    ASSERT_EQ(cpu->int_vector, 0x00);   /* použitý vektor */
    TEST_END();
}

/** @brief z80_irq(42h), sběrnice 00h: callback se nevolá, cíl 7000h. */
static void test_irq_42_is_explicit(void) {
    TEST_BEGIN("z80_irq(42h) is an explicit vector, bus not read");
    ivs_setup();
    ivs_check_row(1, 0x42, 0x00, 0, 0x7000);
    TEST_END();
}

/** @brief z80_int, sběrnice 42h: jedno čtení, cíl 7000h, int_vector = 42h. */
static void test_int_reads_bus_42(void) {
    TEST_BEGIN("z80_int reads the vector from the bus (42h)");
    ivs_setup();
    ivs_check_row(0, 0, 0x42, 1, 0x7000);
    ASSERT_EQ(cpu->int_vector, 0x42);
    TEST_END();
}

/** @brief z80_int, sběrnice 00h: jedno čtení, cíl 6000h. */
static void test_int_reads_bus_00(void) {
    TEST_BEGIN("z80_int reads the vector from the bus (00h)");
    ivs_setup();
    ivs_check_row(0, 0, 0x00, 1, 0x6000);
    TEST_END();
}

/** @brief IM 1 skončí na 0038h pro explicitní i čtený vektor. */
static void test_ivs_im1_always_0038(void) {
    TEST_BEGIN("IM 1 goes to 0038h for explicit and bus vectors");
    ivs_setup();
    cpu->im = 1;
    z80_irq(cpu, 0x00);
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x0038);

    cpu->iff1 = cpu->iff2 = 1;
    z80_int(cpu);
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ(ivs_intack_calls, 2);
    TEST_END();
}

/** @brief Přepis čekající žádosti: pozdější volání platí (irq -> int čte sběrnici). */
static void test_override_irq_then_int(void) {
    TEST_BEGIN("pending z80_irq overridden by z80_int reads the bus");
    ivs_setup();
    ivs_bus = 0x42;
    z80_irq(cpu, 0x00);
    z80_int(cpu);
    ivs_accept();
    ASSERT_EQ(ivs_intread_calls, 1);
    ASSERT_EQ(cpu->pc, 0x7000);
    TEST_END();
}

/** @brief Přepis čekající žádosti: int -> irq(00h) je explicitní. */
static void test_override_int_then_irq00(void) {
    TEST_BEGIN("pending z80_int overridden by z80_irq(00h) is explicit");
    ivs_setup();
    ivs_bus = 0x42;
    z80_int(cpu);
    z80_irq(cpu, 0x00);
    ivs_accept();
    ASSERT_EQ(ivs_intread_calls, 0);
    ASSERT_EQ(cpu->pc, 0x6000);
    TEST_END();
}

/** @brief Dvě přerušení po sobě s různým zdrojem (druhé přijetí z HALT). */
static void test_two_requests_different_source(void) {
    TEST_BEGIN("two requests in a row with a different vector source");
    ivs_setup();
    ivs_bus = 0x42;
    z80_irq(cpu, 0x00);
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x6000);
    cpu->iff1 = cpu->iff2 = 1;
    z80_int(cpu);
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x7000);
    ASSERT_EQ(ivs_intread_calls, 1);
    TEST_END();
}

/** @brief Reset smaže žádost i platnost vektoru. */
static void test_ivs_reset_clears_request(void) {
    TEST_BEGIN("z80_reset clears the request and int_vector_valid");
    ivs_setup();
    z80_irq(cpu, 0x00);
    z80_reset(cpu);
    ASSERT_FALSE(cpu->int_pending);
    ASSERT_FALSE(cpu->int_vector_valid);
    TEST_END();
}

/** @brief Při DI se žádost nepřijme a zůstane čekat i s platností vektoru. */
static void test_di_keeps_request(void) {
    TEST_BEGIN("request with interrupts disabled stays pending with its vector");
    ivs_setup();
    cpu->iff1 = cpu->iff2 = 0;
    z80_irq(cpu, 0x00);
    ASSERT_EQ(step(), 4);         /* NOP na 2000h, nic se nepřijme */
    ASSERT_TRUE(cpu->int_pending);
    ASSERT_TRUE(cpu->int_vector_valid);
    cpu->iff1 = cpu->iff2 = 1;
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x6000);
    ASSERT_EQ(ivs_intread_calls, 0);
    TEST_END();
}

/** @brief NMI má přednost; čekající explicitní žádost 00h se neztratí. */
static void test_nmi_priority_keeps_request(void) {
    TEST_BEGIN("NMI has priority, pending explicit request 00h is kept");
    ivs_setup();
    ivs_bus = 0x42;
    z80_irq(cpu, 0x00);
    z80_nmi(cpu);
    ASSERT_EQ(step(), 11 + 4);    /* přijetí NMI + HALT na 0066h */
    ASSERT_EQ(cpu->pc, 0x0066);
    ASSERT_EQ(ivs_intack_calls, 0);
    ASSERT_TRUE(cpu->int_pending);
    ASSERT_TRUE(cpu->int_vector_valid);
    cpu->iff1 = 1;                /* jako po RETN */
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x6000);
    ASSERT_EQ(ivs_intread_calls, 0);
    TEST_END();
}

/**
 * @brief Nová žádost z callbacku přijetí nezmění právě přijímanou žádost
 *        a sama zůstane čekat se svým vektorem.
 */
static void test_request_from_intack_cb(void) {
    TEST_BEGIN("request from intack_cb keeps its own vector");
    ivs_setup();
    ivs_bus = 0x42;
    ivs_irq_from_intack = 1;
    z80_irq(cpu, 0x00);
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x6000);         /* první žádost: 00h */
    ASSERT_TRUE(cpu->int_pending);
    ASSERT_TRUE(cpu->int_vector_valid);
    ASSERT_EQ(cpu->int_vector, 0x42);
    cpu->iff1 = cpu->iff2 = 1;
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x7000);         /* druhá žádost: 42h */
    ASSERT_EQ(ivs_intread_calls, 0);
    ASSERT_EQ(ivs_intack_calls, 2);
    TEST_END();
}

/** @brief Lichý vektor a přetečení tabulky z FFFFh na 0000h (I = FFh, vektor FFh). */
static void test_odd_vector_table_wrap(void) {
    TEST_BEGIN("odd vector FFh with I = FFh wraps the table read to 0000h");
    ivs_setup();
    cpu->i = 0xFF;
    test_ram[0xFFFF] = 0x34;
    test_ram[0x0000] = 0x12;
    test_ram[0x1234] = 0x76;      /* HALT */
    z80_irq(cpu, 0xFF);
    ivs_accept();
    ASSERT_EQ(cpu->pc, 0x1234);
    TEST_END();
}

/* ========== Hlavní runner ========== */

/**
 * @brief Spustí testy zdroje vektoru maskovaného přerušení.
 */
void test_int_vector_source_all(void) {
    test_irq_00_is_explicit();
    test_irq_42_is_explicit();
    test_int_reads_bus_42();
    test_int_reads_bus_00();
    test_ivs_im1_always_0038();
    test_override_irq_then_int();
    test_override_int_then_irq00();
    test_two_requests_different_source();
    test_ivs_reset_clears_request();
    test_di_keeps_request();
    test_nmi_priority_keeps_request();
    test_request_from_intack_cb();
    test_odd_vector_table_wrap();
}
