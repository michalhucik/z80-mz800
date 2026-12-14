/**
 * @file test_ei_delay.c
 * @brief Regresni testy pro EI-delay v per-step variante jadra.
 *
 * Po instrukci EI se maskovatelne preruseni smi prijmout az po NASLEDUJICI
 * instrukci (EI-delay = 1 instrukce). Per-step jadro (z80_step) drzelo
 * ei_delay spravne pres jeden krok jen kdyz epilog check_interrupts ei_delay
 * NEvycisti - jinak po EI step zustane ei_delay false a vstupni check
 * dalsiho stepu prijme preruseni JESTE PRED instrukci nasledujici po EI.
 *
 * Realny dopad: u sekvence "EI; LD SP,nn" by se INT prijal pred prepnutim
 * zasobniku a push navratove adresy by sel na STARY (neplatny) zasobnik ->
 * poskozeni pameti.
 *
 * Pokriva:
 *   - ei_delay drzi po EI, smaze se po nasledujici instrukci (lifetime)
 *   - retezeni EI;EI - delay drzi pres obe, smaze az po instrukci po nich
 *   - pending INT po EI je deferovan o jednu instrukci (per-step interni)
 *   - EI;LD SP regrese: INT se prijme az po LD SP, push na NOVY zasobnik
 *   - dávka (z80_execute) končící hned po EI odklad nemaže (INT až po
 *     instrukci za EI, stejně jako v z80_step)
 *   - odklad po RETN / RETI, které změní IFF1 z 0 na 1, a negativní případy
 *     (IFF2 = 0, EI; RETI)
 *
 * ZEXALL nacasovani prijeti preruseni netestuje, proto je tento test nutny.
 *
 * Stejný odklad platí po RETN a RETI, které změní IFF1 z 0 na 1 (návrat z NMI
 * s povolenými přerušeními): IFF1 se na čipu zapíše až v M1 následující
 * instrukce (floooh, Z80 instruction timing, simulace netlistu), takže
 * maskované přerušení se přijme až po ní.
 */

#include "test_framework.h"

/**
 * @brief Po EI drzi ei_delay; po nasledujici instrukci je smazan.
 */
static void test_ei_delay_lifetime(void) {
    TEST_BEGIN("EI-delay lifetime: set after EI, cleared after next insn");
    setup();
    cpu->pc = 0x0000;
    test_ram[0x0000] = 0xFB;  /* EI */
    test_ram[0x0001] = 0x00;  /* NOP */
    (void)step();             /* EI */
    ASSERT_TRUE(cpu->ei_delay);
    (void)step();             /* NOP */
    ASSERT_FALSE(cpu->ei_delay);
    TEST_END();
}

/**
 * @brief EI;EI - delay drzi pres obe EI, smaze se az po instrukci po nich.
 */
static void test_ei_ei_chain(void) {
    TEST_BEGIN("EI-delay survives EI;EI, cleared after the following insn");
    setup();
    cpu->pc = 0x0000;
    test_ram[0x0000] = 0xFB;  /* EI */
    test_ram[0x0001] = 0xFB;  /* EI */
    test_ram[0x0002] = 0x00;  /* NOP */
    (void)step();             /* EI */
    ASSERT_TRUE(cpu->ei_delay);
    (void)step();             /* EI */
    ASSERT_TRUE(cpu->ei_delay);
    (void)step();             /* NOP */
    ASSERT_FALSE(cpu->ei_delay);
    TEST_END();
}

/**
 * @brief Pending INT po EI je deferovan o jednu instrukci (per-step interni).
 *
 * Po ES step se INT NEsmi prijmout (pc zustane na nasledujici instrukci, zadny
 * push); az po nasledujici instrukci (NOP) se prijme (IM1 -> 0x0038).
 */
static void test_ei_int_deferred_one_insn(void) {
    TEST_BEGIN("pending INT after EI is deferred by exactly one instruction");
    setup();
    cpu->pc = 0x0000;
    cpu->sp = 0xFF00;
    cpu->im = 1;
    test_ram[0x0000] = 0xFB;  /* EI */
    test_ram[0x0001] = 0x00;  /* NOP */
    test_ram[0x0038] = 0x00;  /* IM1 handler */
    z80_int(cpu);             /* maskovatelne preruseni pending */

    (void)step();             /* EI - INT NESMI byt prijat */
    ASSERT_TRUE(cpu->ei_delay);
    ASSERT_EQ(cpu->pc, 0x0001);   /* na NOP, ne 0x0038 */
    ASSERT_EQ(cpu->sp, 0xFF00);   /* zadny push */

    (void)step();             /* NOP - teprve ted se INT prijme */
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ(cpu->sp, 0xFEFE);   /* push probehl */
    ASSERT_EQ(test_ram[0xFEFE], 0x02);  /* navratova adresa = za NOP */
    ASSERT_EQ(test_ram[0xFEFF], 0x00);
    TEST_END();
}

/**
 * @brief Regrese (gun-runner): "EI; LD SP,nn" s pending IM1.
 *
 * INT se SMI prijmout az po LD SP, takze push jde na NOVY zasobnik (0x9000),
 * ne na stary (0xC000). Pred fixem: po EI je ei_delay v per-step uz false,
 * INT se prijme pred LD SP a push jde na stary zasobnik 0xC000.
 */
static void test_ei_ldsp_int_to_new_stack(void) {
    TEST_BEGIN("EI; LD SP,nn - deferred INT pushes to the NEW stack");
    setup();
    cpu->pc = 0x0000;
    cpu->sp = 0xC000;             /* stary zasobnik */
    cpu->im = 1;
    test_ram[0x0000] = 0xFB;                       /* EI */
    test_ram[0x0001] = 0x31; test_ram[0x0002] = 0x00; test_ram[0x0003] = 0x90; /* LD SP,0x9000 */
    test_ram[0x0038] = 0x00;                       /* IM1 handler */
    z80_int(cpu);

    (void)step();                 /* EI */
    ASSERT_TRUE(cpu->ei_delay);
    ASSERT_EQ(cpu->sp, 0xC000);   /* zadny push pred LD SP */

    (void)step();                 /* LD SP,0x9000 -> INT az v epilogu */
    ASSERT_EQ(cpu->pc, 0x0038);   /* skok do ISR */
    ASSERT_EQ(cpu->sp, 0x8FFE);   /* push na NOVY zasobnik (0x9000-2), NE 0xBFFE */
    ASSERT_EQ(test_ram[0x8FFE], 0x04);  /* navratova adresa = za LD SP,nn */
    ASSERT_EQ(test_ram[0x8FFF], 0x00);
    TEST_END();
}

/**
 * @brief Dávka (z80_execute) končící hned po EI odklad nemaže.
 *
 * Odklad vidí hostitel i vstup příští dávky, takže čekající INT se přijme
 * až po instrukci za EI stejně jako v z80_step. (Dřív epilog dávky ei_delay
 * mazal a INT se přijal hned po EI.)
 */
static void test_batch_keeps_ei_delay_at_end(void) {
    TEST_BEGIN("batch ending right after EI keeps ei_delay");
    setup();
    cpu->pc = 0x0000;
    cpu->sp = 0xFF00;
    cpu->im = 1;
    test_ram[0x0000] = 0xFB;  /* EI */
    test_ram[0x0001] = 0x00;  /* NOP */
    z80_int(cpu);             /* INT čeká od začátku */
    ASSERT_EQ(z80_execute(cpu, 4), 4);  /* dávka: vykoná jen EI */
    ASSERT_TRUE(cpu->ei_delay);
    ASSERT_EQ(cpu->pc, 0x0001);
    ASSERT_EQ(cpu->sp, 0xFF00);   /* INT odložen, žádný zápis na zásobník */
    ASSERT_TRUE(cpu->int_pending);
    /* Další dávka: NOP a přijetí INT na jeho konci (4 + 13 T). */
    ASSERT_EQ(z80_execute(cpu, 1), 4 + 13);
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ(cpu->sp, 0xFEFE);
    ASSERT_EQ(test_ram[0xFEFE], 0x02);  /* návratová adresa = za NOP */
    ASSERT_EQ(test_ram[0xFEFF], 0x00);
    TEST_END();
}

/* ===== Odklad po RETN / RETI (IFF1 0 -> 1) ===== */

/**
 * @brief Připraví stav jako uvnitř obsluhy NMI s povolenými přerušeními.
 *
 * IFF1 = 0, IFF2 = @p iff2, na 0100h instrukce ED @p op, na zásobníku F000h
 * návrat 2000h, na 2000h NOP, NOP; IM 1, na 0038h HALT; INT čeká.
 *
 * @param op   Druhý bajt instrukce ED (45h RETN, 4Dh RETI, 5Dh alias RETN).
 * @param iff2 Hodnota IFF2 (stav povolení přerušení před NMI).
 * @post Nová CPU instance ze setup(), PC = 0100h, SP = F000h.
 */
static void setup_ret_from_nmi(u8 op, u8 iff2) {
    setup();
    test_ram[0x0100] = 0xED;
    test_ram[0x0101] = op;
    test_ram[0xF000] = 0x00;
    test_ram[0xF001] = 0x20;  /* návrat 2000h */
    test_ram[0x2000] = 0x00;  /* NOP */
    test_ram[0x2001] = 0x00;  /* NOP */
    test_ram[0x0038] = 0x76;  /* IM 1: HALT */
    cpu->pc = 0x0100;
    cpu->sp = 0xF000;
    cpu->im = 1;
    cpu->iff1 = 0;
    cpu->iff2 = iff2;
    z80_int(cpu);
}

/**
 * @brief Společné tělo: RETN / RETI / alias s IFF 0/1 a čekajícím INT.
 *
 * INT se nesmí přijmout v kroku s návratem, ale až na konci kroku
 * s instrukcí na 2000h; návratová adresa přerušení je 2001h.
 *
 * @param op Druhý bajt instrukce ED.
 */
static void check_ret_defers_int(u8 op) {
    setup_ret_from_nmi(op, 1);

    ASSERT_EQ(step(), 14);        /* RETN / RETI, bez přijetí */
    ASSERT_EQ(cpu->pc, 0x2000);
    ASSERT_EQ(cpu->iff1, 1);
    ASSERT_TRUE(cpu->ei_delay);
    ASSERT_TRUE(cpu->int_pending);
    ASSERT_EQ(cpu->sp, 0xF002);

    ASSERT_EQ(step(), 4 + 13);    /* NOP na 2000h + přijetí INT na jeho konci */
    ASSERT_FALSE(cpu->ei_delay);
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ(cpu->iff1, 0);
    ASSERT_EQ(cpu->sp, 0xF000);   /* návrat vzal F000h, přijetí zapsalo zpět */
    ASSERT_EQ(test_ram[0xF000], 0x01);  /* návrat 2001h */
    ASSERT_EQ(test_ram[0xF001], 0x20);
}

/** @brief RETN (ED 45) z NMI s IFF2 = 1 odloží INT o jednu instrukci. */
static void test_retn_from_nmi_defers_int(void) {
    TEST_BEGIN("RETN from NMI defers pending INT by one instruction");
    check_ret_defers_int(0x45);
    TEST_END();
}

/** @brief RETI (ED 4D) s IFF 0/1 odloží INT o jednu instrukci. */
static void test_reti_from_nmi_defers_int(void) {
    TEST_BEGIN("RETI with IFF1 0 -> 1 defers pending INT by one instruction");
    check_ret_defers_int(0x4D);
    TEST_END();
}

/** @brief Nedokumentovaný alias ED 5D (RETN) odloží INT stejně. */
static void test_retn_alias_5d_defers_int(void) {
    TEST_BEGIN("RETN alias ED 5D defers pending INT by one instruction");
    check_ret_defers_int(0x5D);
    TEST_END();
}

/** @brief RETN s IFF2 = 0: IFF1 zůstane 0, odklad se nenastaví a INT čeká dál. */
static void test_retn_iff2_zero_no_delay(void) {
    TEST_BEGIN("RETN with IFF2 = 0 sets no delay and accepts nothing");
    setup_ret_from_nmi(0x45, 0);
    ASSERT_EQ(step(), 14);
    ASSERT_EQ(cpu->pc, 0x2000);
    ASSERT_EQ(cpu->iff1, 0);
    ASSERT_FALSE(cpu->ei_delay);
    ASSERT_TRUE(cpu->int_pending);
    ASSERT_EQ(cpu->sp, 0xF002);
    TEST_END();
}

/**
 * @brief EI; RETI v obsluze (IFF1 už 1 před RETI): RETI odklad nepřidá.
 *
 * INT se přijme hned na konci kroku s RETI (14 + 13 T), návratová adresa
 * je cíl RETI (2000h). Typická obsluha maskovaného přerušení se nesmí
 * zpozdit.
 */
static void test_ei_reti_no_extra_delay(void) {
    TEST_BEGIN("EI; RETI accepts pending INT right after RETI");
    setup();
    test_ram[0x0100] = 0xFB;                            /* EI */
    test_ram[0x0101] = 0xED; test_ram[0x0102] = 0x4D;   /* RETI */
    test_ram[0xF000] = 0x00; test_ram[0xF001] = 0x20;   /* návrat 2000h */
    test_ram[0x0038] = 0x76;                            /* IM 1: HALT */
    cpu->pc = 0x0100;
    cpu->sp = 0xF000;
    cpu->im = 1;
    z80_int(cpu);

    ASSERT_EQ(step(), 4);         /* EI, INT odložen */
    ASSERT_EQ(cpu->pc, 0x0101);
    ASSERT_EQ(step(), 14 + 13);   /* RETI + přijetí INT na jeho konci */
    ASSERT_FALSE(cpu->ei_delay);
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ(cpu->sp, 0xF000);   /* RETI vzal F000h, přijetí zapsalo zpět */
    ASSERT_EQ(test_ram[0xF000], 0x00);  /* návrat 2000h = cíl RETI */
    ASSERT_EQ(test_ram[0xF001], 0x20);
    TEST_END();
}

/**
 * @brief Spusti vsechny EI-delay testy.
 */
void test_ei_delay_all(void) {
    test_ei_delay_lifetime();
    test_ei_ei_chain();
    test_ei_int_deferred_one_insn();
    test_ei_ldsp_int_to_new_stack();
    test_batch_keeps_ei_delay_at_end();
    test_retn_from_nmi_defers_int();
    test_reti_from_nmi_defers_int();
    test_retn_alias_5d_defers_int();
    test_retn_iff2_zero_no_delay();
    test_ei_reti_no_extra_delay();
}
