/*
 * Copyright (c) 2026 Michal Hucik
 * SPDX-License-Identifier: MIT
 * https://github.com/michalhucik/z80-mz800
 */
/**
 * @file test_im0.c
 * @brief Přijetí maskovaného přerušení v IM 0: vektor je opkód libovolné
 *        instrukce, ne jen RST.
 *
 * Model podle měření na MZ-800 (Sharp LH0080A) 2026-12-13:
 *   - opkód (první bajt i bajt za prefixem CB, DD, ED, FD) dodá zdroj
 *     přerušení: intread_cb u žádosti z80_int, znovu vektor u z80_irq;
 *   - operandy se čtou z paměti na adrese PC a PC se nezvyšuje, CALL uloží
 *     PC přerušeného programu;
 *   - každý opkód ze zdroje +2 T (u bajtu za prefixem [neověřeno]);
 *   - řetěz DD/FD ze zdroje se dělí po prefixech (cpu->im0_seq), mezi nimi
 *     se nepřijme INT ani NMI.
 * Změřené jsou NOP, JP, CALL, CB a nekonečný řetěz DD; ostatní případy
 * (ED, LD (IX+d),n, HALT, LDIR, EI) testují důsledky modelu (hypotéza).
 *
 * Výchozí stav: PC = 2000h, SP = F000h, IM 0, IFF1 = IFF2 = 1. Paměť
 * 2000h = 34h, 2001h = 12h. Čtení paměti se zapisují do logu (adresa, M1),
 * intread_cb vrací bajty z fronty im0_seq_bytes (poslední opakuje).
 *
 * Přijetí na konkrétní hranici: im0_accept_*() provede z80_step s NOP na
 * 1FFFh; žádost zadá callback čtení při výběru tohoto NOP (není v logu),
 * jádro ji přijme na konci kroku za NOP, tedy s PC = 2000h. T-stavy přijetí
 * jsou délka kroku bez 4 T NOP. R začíná na 0Fh, NOP ho zvýší na 10h, takže
 * hodnoty R po přijetí odpovídají přijetí z R = 10h.
 */

#include "test_framework.h"

/** Fronta bajtů pro intread_cb; za koncem opakuje poslední. */
static u8  im0_seq_bytes[16];
static int im0_seq_len;
static int im0_intread_calls;

/** Log čtení paměti (adresa, M1). */
static u16 im0_rd_addr[64];
static int im0_rd_m1[64];
static int im0_rd_n;

/** Čtení této adresy zavolá z80_set_reg(BC, 1234h) (-1 = vypnuto). */
static int im0_setreg_addr;

/** Druh žádosti zadané při výběru NOP na 1FFFh (spouštěč přijetí). */
typedef enum {
    IM0_TRIG_NONE = 0,  /**< nic */
    IM0_TRIG_IRQ,       /**< z80_irq(cpu, im0_trig_vec) */
    IM0_TRIG_INT,       /**< z80_int(cpu) (opkódy z intread_cb) */
} im0_trig_t;

static im0_trig_t im0_trig;
static u8 im0_trig_vec;

static int im0_call_cb_n;
static int im0_ctrl_ev_n;
static int im0_post_step_n;

/**
 * @brief Čtení paměti s logem; výběr NOP na 1FFFh provede spouštěč.
 * @param c  Ukazatel na CPU instanci.
 * @param addr Adresa.
 * @param m1 1 = výběr opkódu (M1).
 * @param u  Uživatelská data (nepoužita).
 * @return Bajt z test_ram.
 */
static u8 im0_mread(z80_t *c, u16 addr, int m1, void *u) {
    (void)u;
    if (im0_trig != IM0_TRIG_NONE && addr == 0x1FFF && m1) {
        if (im0_trig == IM0_TRIG_IRQ) z80_irq(c, im0_trig_vec);
        else z80_int(c);
        im0_trig = IM0_TRIG_NONE;
        return test_ram[addr];
    }
    if (im0_rd_n < 64) {
        im0_rd_addr[im0_rd_n] = addr;
        im0_rd_m1[im0_rd_n] = m1;
        im0_rd_n++;
    }
    if ((int)addr == im0_setreg_addr) z80_set_reg(c, Z80_REG_BC, 0x1234);
    return test_ram[addr];
}

/** @brief intread_cb: bajty z fronty, za koncem opakuje poslední. */
static u8 im0_intread(z80_t *c, void *u) {
    (void)c; (void)u;
    int i = im0_intread_calls < im0_seq_len ? im0_intread_calls : im0_seq_len - 1;
    im0_intread_calls++;
    return im0_seq_bytes[i];
}

/** @brief call_cb: počítá volání. */
static void im0_call_cb(z80_t *c, u16 site, u16 target, u16 ret, void *u) {
    (void)c; (void)site; (void)target; (void)ret; (void)u;
    im0_call_cb_n++;
}

/** @brief cpu_ctrl_event_cb: počítá volání. */
static void im0_ctrl_ev(z80_t *c, u8 ev, u16 pc, void *u) {
    (void)c; (void)ev; (void)pc; (void)u;
    im0_ctrl_ev_n++;
}

/** @brief post_step: počítá volání. */
static void im0_post_step(z80_t *c, void *u) {
    (void)c; (void)u;
    im0_post_step_n++;
}

/**
 * @brief Výchozí registry instance (PC 2000h, SP F000h, IM 0, IFF 1/1, R 0Fh).
 * @param c Ukazatel na CPU instanci.
 */
static void im0_init_regs(z80_t *c) {
    c->pc = 0x2000;
    c->sp = 0xF000;
    c->im = 0;
    c->iff1 = 1;
    c->iff2 = 1;
    c->r = 0x0F;
}

/** @brief Nová instance ze setup() s callbacky tohoto souboru a výchozím stavem. */
static void im0_setup(void) {
    setup();
    z80_set_mread(cpu, im0_mread, NULL);
    z80_set_intread(cpu, im0_intread, NULL);
    test_ram[0x2000] = 0x34;
    test_ram[0x2001] = 0x12;
    im0_seq_len = 1;
    im0_seq_bytes[0] = 0xFF;
    im0_intread_calls = 0;
    im0_rd_n = 0;
    im0_setreg_addr = -1;
    im0_trig = IM0_TRIG_NONE;
    im0_call_cb_n = 0;
    im0_ctrl_ev_n = 0;
    im0_post_step_n = 0;
    im0_init_regs(cpu);
}

/** @brief Nastaví frontu intread_cb. */
static void im0_set_seq(const u8 *b, int n) {
    memcpy(im0_seq_bytes, b, (size_t)n);
    im0_seq_len = n;
}

/**
 * @brief Krok s NOP na 1FFFh, při jehož výběru se zadá žádost; jádro ji
 *        přijme na hranici za NOP (PC = 2000h).
 * @return T-stavy přijetí (krok bez 4 T NOP).
 */
static int im0_accept(im0_trig_t kind, u8 vec) {
    cpu->pc = 0x1FFF;
    test_ram[0x1FFF] = 0x00;      /* NOP */
    im0_trig = kind;
    im0_trig_vec = vec;
    im0_rd_n = 0;
    int t = step();
    ASSERT_EQ(im0_trig, IM0_TRIG_NONE);   /* spouštěč proběhl */
    return t - 4;
}

/** @brief Žádost z80_int (opkódy z intread_cb), přijetí, vrací T-stavy přijetí. */
static int im0_accept_bus(void) { return im0_accept(IM0_TRIG_INT, 0); }

/** @brief Žádost z80_irq(vec), přijetí, vrací T-stavy přijetí. */
static int im0_accept_vec(u8 vec) { return im0_accept(IM0_TRIG_IRQ, vec); }

/** @brief Žádné čtení paměti v logu nebylo M1 (opkódy jdou ze zdroje). */
static void im0_assert_no_m1_reads(void) {
    for (int i = 0; i < im0_rd_n; i++) ASSERT_EQ(im0_rd_m1[i], 0);
}

/** @brief Společný stav po přijetí: IFF zrušené, přijetí dokončené. */
static void im0_assert_done_common(void) {
    ASSERT_FALSE(cpu->int_pending);
    ASSERT_EQ(cpu->iff1, 0);
    ASSERT_EQ(cpu->iff2, 0);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
}

/** @brief RST z vektoru: 13 T, uloží 2000h, R + 1, bez čtení paměti. */
static void test_im0_rst_explicit(void) {
    TEST_BEGIN("IM 0: RST from explicit vector");
    im0_setup();
    ASSERT_EQ(im0_accept_vec(0xFF), 13);
    im0_assert_done_common();
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ(cpu->sp, 0xEFFE);
    ASSERT_EQ(test_ram[0xEFFE], 0x00);
    ASSERT_EQ(test_ram[0xEFFF], 0x20);
    ASSERT_EQ(cpu->r, 0x11);
    ASSERT_EQ(im0_rd_n, 0);
    ASSERT_EQ(im0_intread_calls, 0);
    TEST_END();
}

/** @brief RST ze sběrnice (z80_int, F7h): jedno volání intread_cb, cíl 30h. */
static void test_im0_rst_bus(void) {
    static const u8 s[] = { 0xF7 };
    TEST_BEGIN("IM 0: RST from the bus");
    im0_setup();
    im0_set_seq(s, 1);
    ASSERT_EQ(im0_accept_bus(), 13);
    ASSERT_EQ(cpu->pc, 0x0030);
    ASSERT_EQ(im0_intread_calls, 1);
    ASSERT_EQ(cpu->int_vector, 0xF7);
    TEST_END();
}

/** @brief NOP (00h, změřeno): 6 T, PC i SP beze změny, nic se neuloží. */
static void test_im0_nop(void) {
    TEST_BEGIN("IM 0: NOP takes 6 T and keeps PC and SP");
    im0_setup();
    ASSERT_EQ(im0_accept_vec(0x00), 6);
    im0_assert_done_common();
    ASSERT_EQ(cpu->pc, 0x2000);
    ASSERT_EQ(cpu->sp, 0xF000);
    ASSERT_EQ(cpu->r, 0x11);
    ASSERT_EQ(im0_rd_n, 0);
    TEST_END();
}

/** @brief INC A (3Ch): A + 1, příznaky zapsané, Q = F (ne 0 jako u RST). */
static void test_im0_inc_a_sets_q(void) {
    TEST_BEGIN("IM 0: INC A writes flags and Q");
    im0_setup();
    cpu->af.h = 0x7F;
    ASSERT_EQ(im0_accept_vec(0x3C), 6);
    ASSERT_EQ(cpu->af.h, 0x80);
    ASSERT_EQ(cpu->q, cpu->af.l);
    ASSERT_TRUE(cpu->af.l & Z80_FLAG_PV);      /* P/V přetečení */
    ASSERT_EQ(cpu->pc, 0x2000);
    TEST_END();
}

/** @brief JP nn (změřeno): oba operandy z 2000h, cíl 3434h, 12 T. */
static void test_im0_jp_operands_from_pc(void) {
    TEST_BEGIN("IM 0: JP nn reads both operands from PC");
    im0_setup();
    ASSERT_EQ(im0_accept_vec(0xC3), 12);
    im0_assert_done_common();
    ASSERT_EQ(cpu->pc, 0x3434);
    ASSERT_EQ(cpu->wz.w, 0x3434);
    ASSERT_EQ(cpu->sp, 0xF000);
    ASSERT_EQ(im0_rd_n, 2);
    ASSERT_EQ(im0_rd_addr[0], 0x2000);
    ASSERT_EQ(im0_rd_addr[1], 0x2000);
    im0_assert_no_m1_reads();
    TEST_END();
}

/** @brief CALL nn (změřeno): cíl 3434h, uloží 2000h (PC se nezvýšil), 19 T; call_cb se nevolá. */
static void test_im0_call_pushes_pc(void) {
    TEST_BEGIN("IM 0: CALL nn pushes the interrupted PC");
    im0_setup();
    z80_set_call(cpu, im0_call_cb, NULL);
    ASSERT_EQ(im0_accept_vec(0xCD), 19);
    im0_assert_done_common();
    ASSERT_EQ(cpu->pc, 0x3434);
    ASSERT_EQ(cpu->sp, 0xEFFE);
    ASSERT_EQ(test_ram[0xEFFE], 0x00);
    ASSERT_EQ(test_ram[0xEFFF], 0x20);
    ASSERT_EQ(im0_call_cb_n, 0);
    im0_assert_no_m1_reads();
    TEST_END();
}

/** @brief RST z IM 0 nehlásí cpu_ctrl_event (není to RST z programu). */
static void test_im0_rst_no_ctrl_event(void) {
    TEST_BEGIN("IM 0: RST does not report cpu_ctrl_event");
    im0_setup();
    z80_set_cpu_ctrl_event(cpu, im0_ctrl_ev, NULL);
    (void)im0_accept_vec(0xEF);
    ASSERT_EQ(cpu->pc, 0x0028);
    ASSERT_EQ(im0_ctrl_ev_n, 0);
    TEST_END();
}

/** @brief CB (změřeno): bajt za CB jde znovu ze zdroje, CB CB = SET 1,E; 2 volání, 12 T, R + 2. */
static void test_im0_cb_second_byte_from_source(void) {
    static const u8 s[] = { 0xCB };
    TEST_BEGIN("IM 0: byte after CB comes from the source");
    im0_setup();
    im0_set_seq(s, 1);
    cpu->de.l = 0x00;
    ASSERT_EQ(im0_accept_bus(), 12);
    im0_assert_done_common();
    ASSERT_EQ(cpu->de.l, 0x02);
    ASSERT_EQ(im0_intread_calls, 2);
    ASSERT_EQ(cpu->r, 0x12);
    ASSERT_EQ(im0_rd_n, 0);
    TEST_END();
}

/** @brief CB z explicitního vektoru: druhý bajt je znovu vektor (CB CB), intread_cb se nevolá. */
static void test_im0_cb_explicit_repeats_vector(void) {
    TEST_BEGIN("IM 0: explicit CB vector repeats the vector");
    im0_setup();
    cpu->de.l = 0x00;
    ASSERT_EQ(im0_accept_vec(0xCB), 12);
    ASSERT_EQ(cpu->de.l, 0x02);
    ASSERT_EQ(im0_intread_calls, 0);
    TEST_END();
}

/** @brief ED (hypotéza podle CB): ED 47 = LD I,A, 9 + 4 = 13 T. */
static void test_im0_ed_second_byte_from_source(void) {
    static const u8 s[] = { 0xED, 0x47 };
    TEST_BEGIN("IM 0: byte after ED comes from the source");
    im0_setup();
    im0_set_seq(s, 2);
    cpu->af.h = 0x5A;
    ASSERT_EQ(im0_accept_bus(), 13);
    im0_assert_done_common();
    ASSERT_EQ(cpu->i, 0x5A);
    ASSERT_EQ(cpu->pc, 0x2000);
    TEST_END();
}

/** @brief DD 36 d n (hypotéza): opkódy ze zdroje, d i n z 2000h: LD (IX+34h),34h, 19 + 4 = 23 T. */
static void test_im0_dd_displacement_from_pc(void) {
    static const u8 s[] = { 0xDD, 0x36 };
    TEST_BEGIN("IM 0: DD 36 takes d and n from PC");
    im0_setup();
    im0_set_seq(s, 2);
    cpu->ix.w = 0x8000;
    ASSERT_EQ(im0_accept_bus(), 23);
    im0_assert_done_common();
    ASSERT_EQ(test_ram[0x8034], 0x34);
    ASSERT_EQ(cpu->pc, 0x2000);
    im0_assert_no_m1_reads();
    TEST_END();
}

/**
 * @brief Nekonečný řetěz DD (změřeno: stroj se zastaví).
 *
 * Přijetí skončí za prefixem, im0_seq zůstane, každý krok další prefix 6 T,
 * R + 1, PC a SP beze změny; INT ani NMI se mezi tím nepřijmou.
 */
static void test_im0_dd_chain_hangs(void) {
    TEST_BEGIN("IM 0: endless DD chain hangs the CPU");
    im0_setup();
    ASSERT_EQ(im0_accept_vec(0xDD), 6);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_VECTOR);
    ASSERT_EQ(cpu->r, 0x11);
    for (int i = 0; i < 100; i++) {
        ASSERT_EQ(step(), 6);
        ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_VECTOR);
    }
    ASSERT_EQ(cpu->r, (0x11 + 100) & 0x7F);
    ASSERT_EQ(cpu->pc, 0x2000);
    ASSERT_EQ(cpu->sp, 0xF000);

    z80_nmi(cpu);
    ASSERT_EQ(step(), 6);         /* další prefix, NMI se nepřijme */
    ASSERT_TRUE(cpu->nmi_pending);
    ASSERT_EQ(step(), 6);
    ASSERT_TRUE(cpu->nmi_pending);
    ASSERT_EQ(cpu->pc, 0x2000);
    ASSERT_EQ(cpu->sp, 0xF000);
    TEST_END();
}

/**
 * @brief Řetěz DD ze zdroje skončí instrukcí: DD DD 21 nn = LD IX,nn s nn
 *        z 2000h (3434h). Druhý DD, na kterém přijetí skončilo, se znovu
 *        nečte: každý spotřebovaný opkód je jedno čtení ze zdroje.
 */
static void test_im0_dd_chain_then_instruction(void) {
    /* Volání: vektor DD, DD (prefix pro další krok), 21. */
    static const u8 s[] = { 0xDD, 0xDD, 0x21 };
    TEST_BEGIN("IM 0: DD chain ends with an instruction");
    im0_setup();
    im0_set_seq(s, 3);
    ASSERT_EQ(im0_accept_bus(), 6);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_BUS);
    ASSERT_EQ(cpu->im0_prefix, 0xDD);
    ASSERT_EQ(im0_intread_calls, 2);
    im0_rd_n = 0;
    ASSERT_EQ(step(), 18);        /* 14 + 4 T */
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    ASSERT_EQ(cpu->im0_prefix, 0);
    ASSERT_EQ(cpu->ix.w, 0x3434);
    ASSERT_EQ(cpu->pc, 0x2000);
    ASSERT_EQ(cpu->r, 0x13);
    ASSERT_EQ(im0_intread_calls, 3);
    im0_assert_no_m1_reads();
    /* Další krok je zase instrukce z paměti (34h = INC (HL)). */
    im0_rd_n = 0;
    (void)step();
    ASSERT_EQ(cpu->pc, 0x2001);
    ASSERT_EQ(im0_rd_m1[0], 1);
    TEST_END();
}

/**
 * @brief Smíšený řetěz DD FD 21 ze zdroje: platí poslední prefix,
 *        LD IY,nn (3434h), HL i IX beze změny; 6 + 18 = 24 T, tři čtení
 *        ze zdroje, R + 3 (model, neměřeno).
 */
static void test_im0_dd_fd_chain_last_prefix(void) {
    static const u8 s[] = { 0xDD, 0xFD, 0x21 };
    TEST_BEGIN("IM 0: DD FD 21 from the source is LD IY,nn");
    im0_setup();
    im0_set_seq(s, 3);
    cpu->hl.w = 0x1111;
    cpu->ix.w = 0x0000;
    cpu->iy.w = 0x2222;
    ASSERT_EQ(im0_accept_bus(), 6);
    ASSERT_EQ(cpu->im0_prefix, 0xFD);
    ASSERT_EQ(step(), 18);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    ASSERT_EQ(cpu->iy.w, 0x3434);
    ASSERT_EQ(cpu->hl.w, 0x1111);
    ASSERT_EQ(cpu->ix.w, 0x0000);
    ASSERT_EQ(cpu->r, 0x13);
    ASSERT_EQ(im0_intread_calls, 3);
    TEST_END();
}

/** Vektor, který zadá im0_intack_irq při potvrzení (-1 = nic). */
static int im0_irq_in_intack;

/** @brief intack_cb: zadá novou explicitní žádost im0_irq_in_intack. */
static void im0_intack_irq(z80_t *c, void *u) {
    (void)u;
    if (im0_irq_in_intack >= 0) z80_irq(c, (u8)im0_irq_in_intack);
    im0_irq_in_intack = -1;
}

/**
 * @brief Nová žádost z intack_cb nezmění zdroj přijímané instrukce:
 *        vektor CB provede CB CB = SET 1,E; žádost FFh čeká na příští přijetí.
 */
static void test_im0_irq_in_intack_waits(void) {
    TEST_BEGIN("IM 0: new IRQ from intack_cb does not change the instruction");
    im0_setup();
    z80_set_intack(cpu, im0_intack_irq, NULL);
    im0_irq_in_intack = 0xFF;
    cpu->de.l = 0x00;
    cpu->af.h = 0x00;
    ASSERT_EQ(im0_accept_vec(0xCB), 12);
    ASSERT_EQ(cpu->de.l, 0x02);
    ASSERT_EQ(cpu->af.h, 0x00);
    ASSERT_TRUE(cpu->int_pending);
    ASSERT_TRUE(cpu->int_vector_valid);
    ASSERT_EQ(cpu->int_vector, 0xFF);
    TEST_END();
}

/**
 * @brief Nová žádost mezi kroky řetězu DD (explicitní vektor) řetěz
 *        nezmění: další krok je zase DD (6 T), PC a SP beze změny.
 */
static void test_im0_irq_between_chain_steps(void) {
    TEST_BEGIN("IM 0: new IRQ between chain steps keeps the DD chain");
    im0_setup();
    ASSERT_EQ(im0_accept_vec(0xDD), 6);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_VECTOR);
    z80_irq(cpu, 0xFF);
    ASSERT_EQ(step(), 6);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_VECTOR);
    ASSERT_EQ(cpu->im0_vector, 0xDD);
    ASSERT_EQ(cpu->pc, 0x2000);
    ASSERT_EQ(cpu->sp, 0xF000);
    ASSERT_TRUE(cpu->int_pending);
    ASSERT_EQ(cpu->int_vector, 0xFF);
    TEST_END();
}

/** @brief Řetěz DD v dávce: z80_execute vrátí po přijetí a každé další volání provede jeden prefix. */
static void test_im0_dd_chain_batch(void) {
    TEST_BEGIN("IM 0: DD chain in a batch returns after each prefix");
    im0_setup();
    z80_irq(cpu, 0xDD);
    ASSERT_EQ(z80_execute(cpu, 100), 6);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_VECTOR);
    ASSERT_EQ(z80_execute(cpu, 100), 6);
    ASSERT_EQ(cpu->pc, 0x2000);
    TEST_END();
}

/**
 * @brief Přijetí v IM 0 uvnitř dávky nechá dávce její registrovou cache.
 *
 * z80_set_reg z callbacku pozdější instrukce téže dávky se neztratí. NOP
 * z vektoru, pak LD A,(3000h) (čtení zavolá z80_set_reg(BC)) a HALT.
 */
static void test_batch_keeps_register_cache(void) {
    TEST_BEGIN("IM 0 acceptance inside a batch keeps the register cache");
    im0_setup();
    test_ram[0x2000] = 0x3A; test_ram[0x2001] = 0x00; test_ram[0x2002] = 0x30;
    test_ram[0x2003] = 0x76;
    im0_setreg_addr = 0x3000;
    z80_irq(cpu, 0x00);
    z80_execute(cpu, 100);
    ASSERT_TRUE(cpu->halted);
    ASSERT_EQ(cpu->bc.w, 0x1234);
    TEST_END();
}

/** @brief Pokračování řetězu nevolá post_step (je součást přijetí). */
static void test_im0_dd_chain_no_post_step(void) {
    TEST_BEGIN("IM 0: DD/FD chain continuation does not call post_step");
    im0_setup();
    (void)im0_accept_vec(0xFD);
    /* Až po přijetí: krok s NOP spouštěče post_step volá (je to instrukce). */
    z80_set_post_step(cpu, im0_post_step, NULL);
    (void)step();
    (void)step();
    ASSERT_EQ(im0_post_step_n, 0);
    TEST_END();
}

/** @brief z80_reset přijetí v IM 0 ukončí. */
static void test_im0_reset_clears_seq(void) {
    TEST_BEGIN("IM 0: z80_reset ends the acceptance");
    im0_setup();
    (void)im0_accept_vec(0xDD);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_VECTOR);
    z80_reset(cpu);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    TEST_END();
}

/**
 * @brief Přijetí z HALT: operand z adresy za HALT (návratová adresa).
 *
 * HALT na 2000h, JP nn, na 2001h 12h -> cíl 1212h. Žádost zadaná za HALT
 * přijme vstup dalšího kroku, který pak provede NOP na 1212h (12 + 4 T).
 */
static void test_im0_from_halt_operand_after_halt(void) {
    TEST_BEGIN("IM 0: acceptance from HALT reads operands behind HALT");
    im0_setup();
    test_ram[0x2000] = 0x76;
    (void)step();
    ASSERT_TRUE(cpu->halted);
    z80_irq(cpu, 0xC3);
    ASSERT_EQ(step(), 12 + 4);
    ASSERT_FALSE(cpu->halted);
    ASSERT_EQ(cpu->pc, 0x1213);   /* cíl 1212h + NOP */
    TEST_END();
}

/**
 * @brief HALT dodaný v IM 0 (hypotéza): CPU zastaví, další přijetí uloží
 *        2000h (PC přerušeného programu).
 *
 * Druhé přijetí (RST 38h) z HALT přijme vstup kroku, který pak provede NOP
 * na 0038h (13 + 4 T).
 */
static void test_im0_halt(void) {
    TEST_BEGIN("IM 0: HALT stops the CPU, next acceptance saves 2000h");
    im0_setup();
    ASSERT_EQ(im0_accept_vec(0x76), 6);
    ASSERT_TRUE(cpu->halted);
    ASSERT_EQ(step(), 4);
    cpu->iff1 = 1;
    z80_irq(cpu, 0xFF);
    ASSERT_EQ(step(), 13 + 4);
    ASSERT_EQ(cpu->pc, 0x0039);   /* 0038h + NOP */
    ASSERT_EQ(test_ram[0xEFFE], 0x00);
    ASSERT_EQ(test_ram[0xEFFF], 0x20);
    TEST_END();
}

/** @brief EI dodaný v IM 0: IFF1 = IFF2 = 1 s odkladem jedné instrukce. */
static void test_im0_ei(void) {
    TEST_BEGIN("IM 0: EI sets IFF with a one-instruction delay");
    im0_setup();
    ASSERT_EQ(im0_accept_vec(0xFB), 6);
    ASSERT_EQ(cpu->iff1, 1);
    ASSERT_EQ(cpu->iff2, 1);
    ASSERT_TRUE(cpu->ei_delay);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    TEST_END();
}

/** @brief RET Z dodaný v IM 0: splněný vybere adresu ze zásobníku (11 + 2 T), nesplněný nechá PC (5 + 2 T). */
static void test_im0_ret_cc(void) {
    TEST_BEGIN("IM 0: RET Z taken and not taken");
    im0_setup();
    test_ram[0xF000] = 0x78; test_ram[0xF001] = 0x56;
    cpu->af.l = Z80_FLAG_Z;
    ASSERT_EQ(im0_accept_vec(0xC8), 13);
    ASSERT_EQ(cpu->pc, 0x5678);
    ASSERT_EQ(cpu->sp, 0xF002);

    cpu->sp = 0xF000;
    cpu->iff1 = 1;
    cpu->af.l = 0x00;
    ASSERT_EQ(im0_accept_vec(0xC8), 7);
    ASSERT_EQ(cpu->pc, 0x2000);
    TEST_END();
}

/** @brief LDIR dodaný v IM 0 (hypotéza): opakování vrátí PC o 2 (1FFEh), protože se nezvýšilo. */
static void test_im0_ldir_repeat_moves_pc_back(void) {
    static const u8 s[] = { 0xED, 0xB0 };
    TEST_BEGIN("IM 0: LDIR repeat moves PC back by 2");
    im0_setup();
    im0_set_seq(s, 2);
    cpu->hl.w = 0x3000; cpu->de.w = 0x4000; cpu->bc.w = 0x0002;
    test_ram[0x3000] = 0xAB;
    ASSERT_EQ(im0_accept_bus(), 25);
    ASSERT_EQ(test_ram[0x4000], 0xAB);
    ASSERT_EQ(cpu->pc, 0x1FFE);
    TEST_END();
}

/** @brief Dvě instance: přijetí v IM 0 jedné neovlivní druhou. */
static void test_im0_two_instances(void) {
    TEST_BEGIN("IM 0: acceptance in one instance does not affect another");
    im0_setup();
    z80_t *b = z80_create(im0_mread, NULL, test_mwrite, NULL,
                          test_pread, NULL, test_pwrite, NULL,
                          im0_intread, NULL);
    ASSERT_TRUE(b != NULL);
    if (b) {
        im0_init_regs(b);
        (void)im0_accept_vec(0xDD);
        ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_VECTOR);
        ASSERT_EQ(b->im0_seq, Z80_IM0_SEQ_NONE);
        test_ram[0x2000] = 0x00;
        ASSERT_EQ(z80_step(b), 4);
        ASSERT_EQ(b->pc, 0x2001);
        z80_destroy(b);
    }
    TEST_END();
}

/** @brief IM 1 beze změny: 13 T, bez instrukce z vektoru. */
static void test_im0_im1_unchanged(void) {
    TEST_BEGIN("IM 1 unchanged: 13 T, no instruction from the vector");
    im0_setup();
    cpu->im = 1;
    ASSERT_EQ(im0_accept_vec(0x00), 13);
    ASSERT_EQ(cpu->pc, 0x0038);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    TEST_END();
}

/* ========== Výsledek přijetí (int_ack_*) ========== */

/**
 * @brief Přijetí ze sběrnice s frontou b, vrátí int_ack_im0_call.
 *
 * Kontroluje i int_ack_vector (první bajt), int_ack_im (0) a
 * int_ack_explicit (false); přijetí musí skončit v prvním kroku.
 */
static int im0_ack_call_for(const u8 *b, int n) {
    im0_set_seq(b, n);
    ASSERT_TRUE(im0_accept_bus() > 0);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    ASSERT_EQ(cpu->int_ack_vector, b[0]);
    ASSERT_EQ(cpu->int_ack_im, 0);
    ASSERT_FALSE(cpu->int_ack_explicit);
    return cpu->int_ack_im0_call;
}

/** @brief int_ack_im0_call: RST a CALL i za ignorovaným prefixem. */
static void test_im0_ack_call_rst_call_after_prefix(void) {
    static const u8 rst[] = { 0xC7 }, call[] = { 0xCD };
    static const u8 dd_rst[] = { 0xDD, 0xC7 }, fd_call[] = { 0xFD, 0xCD };
    TEST_BEGIN("IM 0: int_ack_im0_call for RST and CALL, also after a prefix");
    im0_setup();
    ASSERT_TRUE(im0_ack_call_for(rst, 1));
    im0_setup();
    ASSERT_TRUE(im0_ack_call_for(call, 1));
    ASSERT_EQ(cpu->pc, 0x3434);
    im0_setup();
    ASSERT_TRUE(im0_ack_call_for(dd_rst, 2));
    ASSERT_EQ(cpu->pc, 0x0000);
    ASSERT_EQ(test_ram[0xEFFF], 0x20);
    im0_setup();
    ASSERT_TRUE(im0_ack_call_for(fd_call, 2));
    ASSERT_EQ(cpu->pc, 0x3434);
    TEST_END();
}

/** @brief int_ack_im0_call u CALL cc: jen provedené volání. */
static void test_im0_ack_call_conditional(void) {
    static const u8 dd_callnz[] = { 0xDD, 0xC4 }, callnz[] = { 0xC4 };
    TEST_BEGIN("IM 0: int_ack_im0_call only for an executed CALL cc");
    im0_setup();
    cpu->af.l = 0x00;               /* Z = 0: CALL NZ se provede */
    ASSERT_TRUE(im0_ack_call_for(dd_callnz, 2));
    ASSERT_EQ(cpu->sp, 0xEFFE);
    im0_setup();
    cpu->af.l = 0x40;               /* Z = 1: neprovede se, nic se neuloží */
    ASSERT_FALSE(im0_ack_call_for(callnz, 1));
    ASSERT_EQ(cpu->sp, 0xF000);
    TEST_END();
}

/** @brief int_ack_im0_call: PUSH s hodnotou PC a NOP nejsou volání. */
static void test_im0_ack_call_push_nop(void) {
    static const u8 push[] = { 0xDD, 0xC5 }, nop[] = { 0x00 };
    TEST_BEGIN("IM 0: PUSH of the PC value and NOP are not calls");
    im0_setup();
    cpu->bc.w = 0x2000;
    ASSERT_FALSE(im0_ack_call_for(push, 2));
    ASSERT_EQ(cpu->sp, 0xEFFE);
    im0_setup();
    ASSERT_FALSE(im0_ack_call_for(nop, 1));
    TEST_END();
}

/** @brief ED 56 / ED 5E z IM 0: int_ack_im zůstane 0, IM se změní. */
static void test_im0_ack_im_at_entry(void) {
    static const u8 im1[] = { 0xED, 0x56 }, im2[] = { 0xED, 0x5E };
    TEST_BEGIN("IM 0: int_ack_im is the IM on entry (ED 56, ED 5E)");
    im0_setup();
    ASSERT_FALSE(im0_ack_call_for(im1, 2));
    ASSERT_EQ(cpu->im, 1);
    im0_setup();
    ASSERT_FALSE(im0_ack_call_for(im2, 2));
    ASSERT_EQ(cpu->im, 2);
    ASSERT_EQ(cpu->sp, 0xF000);
    TEST_END();
}

/** @brief Řetěz DD FD CD přes dva kroky: příznak nastaví až krok s CALL. */
static void test_im0_ack_call_chain_on_completion(void) {
    static const u8 b[] = { 0xDD, 0xFD, 0xCD };
    TEST_BEGIN("IM 0: chain DD FD CD sets int_ack_im0_call on completion");
    im0_setup();
    im0_set_seq(b, 3);
    ASSERT_EQ(im0_accept_bus(), 6);
    ASSERT_FALSE(cpu->int_ack_im0_call);
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_BUS);
    step();
    ASSERT_EQ(cpu->im0_seq, Z80_IM0_SEQ_NONE);
    ASSERT_TRUE(cpu->int_ack_im0_call);
    ASSERT_EQ(cpu->pc, 0x3434);
    TEST_END();
}

/** @brief Explicitní vektor: int_ack_vector a int_ack_explicit. */
static void test_im0_ack_explicit_vector(void) {
    TEST_BEGIN("IM 0: explicit vector sets int_ack_explicit");
    im0_setup();
    ASSERT_EQ(im0_accept_vec(0xEF), 13);
    ASSERT_EQ(cpu->int_ack_vector, 0xEF);
    ASSERT_TRUE(cpu->int_ack_explicit);
    ASSERT_TRUE(cpu->int_ack_im0_call);
    ASSERT_EQ(im0_intread_calls, 0);
    TEST_END();
}

/* ========== Hlavní runner ========== */

/**
 * @brief Spustí testy přijetí přerušení v IM 0 s libovolnou instrukcí.
 */
void test_im0_all(void) {
    test_im0_rst_explicit();
    test_im0_rst_bus();
    test_im0_nop();
    test_im0_inc_a_sets_q();
    test_im0_jp_operands_from_pc();
    test_im0_call_pushes_pc();
    test_im0_rst_no_ctrl_event();
    test_im0_cb_second_byte_from_source();
    test_im0_cb_explicit_repeats_vector();
    test_im0_ed_second_byte_from_source();
    test_im0_dd_displacement_from_pc();
    test_im0_dd_chain_hangs();
    test_im0_dd_chain_then_instruction();
    test_im0_dd_fd_chain_last_prefix();
    test_im0_irq_in_intack_waits();
    test_im0_irq_between_chain_steps();
    test_im0_dd_chain_batch();
    test_batch_keeps_register_cache();
    test_im0_dd_chain_no_post_step();
    test_im0_reset_clears_seq();
    test_im0_from_halt_operand_after_halt();
    test_im0_halt();
    test_im0_ei();
    test_im0_ret_cc();
    test_im0_ldir_repeat_moves_pc_back();
    test_im0_two_instances();
    test_im0_im1_unchanged();
    test_im0_ack_call_rst_call_after_prefix();
    test_im0_ack_call_conditional();
    test_im0_ack_call_push_nop();
    test_im0_ack_im_at_entry();
    test_im0_ack_call_chain_on_completion();
    test_im0_ack_explicit_vector();
}
