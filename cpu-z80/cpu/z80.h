/*
 * Copyright (c) 2026 Michal Hucik
 * SPDX-License-Identifier: MIT
 * https://github.com/michalhucik/z80-mz800
 */
/**
 * @file z80.h
 * @brief cpu-z80 - Přesný a rychlý multi-instance Z80A emulator.
 *
 * Multi-instance API: každá CPU instance nese vlastní callbacky a user_data.
 * Umožňuje provozovat více nezávislých CPU instancí současně.
 *
 * Kompletní instrukční sada včetně nedokumentovaných instrukcí.
 * Přesné počítání T-stavů, správné chování všech flagů (včetně F3/F5),
 * MEMPTR/WZ registr, přerušovací režimy IM0/1/2, NMI.
 *
 * Optimalizace:
 * - Computed goto dispatch (GCC/Clang)
 * - Dvě varianty jádra: batch (z80_execute, registrová cache) a per-step
 *   (z80_step, registry přímo v cpu->) ze sdíleného zdroje z80_execute.inc
 * - Volitelný RAM-access fast-path (CPU_Z80_RAM_FASTPATH, opt-in)
 * - Lokální cache callback pointerů (nulový overhead)
 * - Eliminace null-checků callbacků (default handlery)
 * - DAA lookup tabulka (2048 záznamů)
 * - Inline prefix handlery
 *
 * @version v0.3.12
 */

#ifndef CPU_Z80_H
#define CPU_Z80_H

#include "utils/types.h"

/** @name Flagy Z80
 * @{ */
#define Z80_FLAG_C  0x01  /**< Carry */
#define Z80_FLAG_N  0x02  /**< Subtract */
#define Z80_FLAG_PV 0x04  /**< Parity/Overflow */
#define Z80_FLAG_3  0x08  /**< Nedokumentovaný bit 3 */
#define Z80_FLAG_H  0x10  /**< Half Carry */
#define Z80_FLAG_5  0x20  /**< Nedokumentovaný bit 5 */
#define Z80_FLAG_Z  0x40  /**< Zero */
#define Z80_FLAG_S  0x80  /**< Sign */
/** @} */

/* Forward deklarace pro callback typy */
struct z80_s;

/** @name Typy callbacků
 *
 * Všechny callbacky dostávají ukazatel na CPU instanci a user_data.
 * @{ */

/**
 * @brief Callback pro čtení bajtu z paměti.
 * @param cpu Ukazatel na CPU instanci.
 * @param addr 16bitová adresa.
 * @param m1_state 1 = M1 fetch (čtení instrukce), 0 = normální čtení.
 * @param user_data Uživatelská data předána při registraci callbacku.
 * @return Přečtený bajt.
 */
typedef u8 (*z80_mread_cb)(struct z80_s *cpu, u16 addr, int m1_state, void *user_data);

/**
 * @brief Callback pro zápis bajtu do paměti.
 * @param cpu Ukazatel na CPU instanci.
 * @param addr 16bitová adresa.
 * @param value Zapisovaný bajt.
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_mwrite_cb)(struct z80_s *cpu, u16 addr, u8 value, void *user_data);

/**
 * @brief Callback pro čtení z I/O portu.
 * @param cpu Ukazatel na CPU instanci.
 * @param port 16bitová adresa portu.
 * @param user_data Uživatelská data předána při registraci callbacku.
 * @return Přečtený bajt.
 */
typedef u8 (*z80_pread_cb)(struct z80_s *cpu, u16 port, void *user_data);

/**
 * @brief Callback pro zápis na I/O port.
 * @param cpu Ukazatel na CPU instanci.
 * @param port 16bitová adresa portu.
 * @param value Zapisovaný bajt.
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_pwrite_cb)(struct z80_s *cpu, u16 port, u8 value, void *user_data);

/**
 * @brief Callback pro čtení vektoru přerušení.
 * @param cpu Ukazatel na CPU instanci.
 * @param user_data Uživatelská data předána při registraci callbacku.
 * @return Vektor přerušení.
 */
typedef u8 (*z80_intread_cb)(struct z80_s *cpu, void *user_data);

/**
 * @brief Callback pro potvrzení přerušení (INTACK signál).
 * @param cpu Ukazatel na CPU instanci.
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_intack_cb)(struct z80_s *cpu, void *user_data);

/**
 * @brief Callback pro RETI instrukci - notifikace periferií (daisy chain).
 *
 * Volá se jen pro RETI = ED 4D (Z80 PIO sleduje na sběrnici právě tuto
 * sekvenci). Nedokumentované aliasy ED 5D, 6D, 7D jsou pro CPU RETN:
 * callback nevolají a iff_change_cb hlásí důvod RETN. Volá se po
 * IFF1 <- IFF2 a POP, před iff_change_cb.
 * @param cpu Ukazatel na CPU instanci.
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_reti_cb)(struct z80_s *cpu, void *user_data);

/**
 * @brief Callback volaný při provedení instrukce EI.
 * @param cpu Ukazatel na CPU instanci.
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_ei_cb)(struct z80_s *cpu, void *user_data);

/**
 * @brief Callback volaný při provedení instrukce DI.
 * @param cpu Ukazatel na CPU instanci.
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_di_cb)(struct z80_s *cpu, void *user_data);

/**
 * @brief Callback volaný při změně IM (Interrupt Mode).
 * @param cpu Ukazatel na CPU instanci.
 * @param new_im Nová hodnota IM (0, 1 nebo 2).
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_im_cb)(struct z80_s *cpu, u8 new_im, void *user_data);

/**
 * @brief Callback volaný při přechodu CPU do HALT stavu.
 * @param cpu Ukazatel na CPU instanci.
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_halt_cb)(struct z80_s *cpu, void *user_data);

/**
 * @brief Callback volaný při NMI assertion (z80_nmi).
 * @param cpu Ukazatel na CPU instanci.
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_nmi_cb)(struct z80_s *cpu, void *user_data);

/**
 * @brief Důvod změny IFF1 / IFF2.
 *
 * Předáváno jako parametr do z80_iff_change_cb. Konzument může podle
 * důvodu rozlišit dispatch-driven clear (INT_ACK / NMI_ACK) od
 * explicit instrukční změny (EI / DI / RETI / RETN).
 *
 * @note INT_ACK pokrývá všechny IM 0/1/2 - Z80 při ack maskovaného
 *       přerušení vždy clearuje IFF1+IFF2 nezávisle na IM mode (Zilog
 *       Z80 manual; Sean Young). IM mode jen určuje co se vykoná po
 *       clearu, ne zda se IFF clearuji.
 */
typedef enum {
    Z80_IFF_REASON_RESET    = 0,  /**< CPU reset - IFF1=0, IFF2=0 */
    Z80_IFF_REASON_EI       = 1,  /**< EI instrukce - IFF1=1, IFF2=1 */
    Z80_IFF_REASON_DI       = 2,  /**< DI instrukce - IFF1=0, IFF2=0 */
    Z80_IFF_REASON_INT_ACK  = 3,  /**< Maskované INT přijato (IM 0/1/2) - IFF1=0, IFF2=0 */
    Z80_IFF_REASON_NMI_ACK  = 4,  /**< NMI přijato - IFF1=0, IFF2 zachováno */
    Z80_IFF_REASON_RETI     = 5,  /**< RETI (jen ED 4D) - IFF1 <- IFF2 */
    Z80_IFF_REASON_RETN     = 6   /**< RETN (ED 45 a aliasy ED 55, 5D, 65, 6D, 75, 7D) - IFF1 <- IFF2 */
} z80_iff_change_reason_t;

/**
 * @brief Callback volaný při změně IFF1 nebo IFF2.
 *
 * Fire vždy když CPU modifikuje IFF1 nebo IFF2 - tj. při EI, DI, RETI,
 * RETN, INT ack (IM 0/1/2), NMI ack a reset. Doplňuje existující
 * ei_cb / di_cb / nmi_cb / reti_cb (= ty zůstávají bez změny), poskytuje
 * sjednocený event source pro debuggery a observery přerušovacího systému.
 *
 * Hot path: NULL ptr check v callsite (= nulový overhead pokud nenastaven).
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param new_iff1 Nová hodnota IFF1 (0 nebo 1) - již zapsána v cpu->iff1.
 * @param new_iff2 Nová hodnota IFF2 (0 nebo 1) - již zapsána v cpu->iff2.
 * @param reason Důvod změny (z80_iff_change_reason_t cast na u8).
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_iff_change_cb)(struct z80_s *cpu,
                                  u8 new_iff1,
                                  u8 new_iff2,
                                  u8 reason,
                                  void *user_data);

/**
 * @brief Typ CPU control eventu pro z80_cpu_ctrl_event_cb.
 *
 * HALT_ENTER a HALT_EXIT pokrývají přechody cpu->halted 0->1 / 1->0
 * (vstup do HALT instrukcí, výstup při přijetí IRQ/NMI). RST_00..RST_38
 * jsou jednotlivé RST opcody (C7/CF/D7/DF/E7/EF/F7/FF).
 */
typedef enum {
    Z80_CPU_CTRL_HALT_ENTER = 0,  /**< Instrukce HALT vykonaná, cpu->halted 0->1 */
    Z80_CPU_CTRL_HALT_EXIT  = 1,  /**< IRQ/NMI probudilo z HALT, cpu->halted 1->0 */
    Z80_CPU_CTRL_RST_00     = 2,  /**< Opcode 0xC7 (RST 00h) dispatch */
    Z80_CPU_CTRL_RST_08     = 3,  /**< Opcode 0xCF (RST 08h) dispatch */
    Z80_CPU_CTRL_RST_10     = 4,  /**< Opcode 0xD7 (RST 10h) dispatch */
    Z80_CPU_CTRL_RST_18     = 5,  /**< Opcode 0xDF (RST 18h) dispatch */
    Z80_CPU_CTRL_RST_20     = 6,  /**< Opcode 0xE7 (RST 20h) dispatch */
    Z80_CPU_CTRL_RST_28     = 7,  /**< Opcode 0xEF (RST 28h) dispatch */
    Z80_CPU_CTRL_RST_30     = 8,  /**< Opcode 0xF7 (RST 30h) dispatch */
    Z80_CPU_CTRL_RST_38     = 9   /**< Opcode 0xFF (RST 38h) dispatch */
} z80_cpu_ctrl_event_t;

/**
 * @brief Callback pro CPU control events (HALT entry/exit, RST nn).
 *
 * Fire při:
 *   - HALT opcode (0x76) - entry, cpu->halted 0->1; voláno paralelně
 *     s existujícím halt_cb (= ten zůstává beze změny, BC).
 *   - HALT exit při NMI ack i při maskovaném INT ack v
 *     handle_interrupts_internal, cpu->halted 1->0. Fire jen pokud
 *     CPU bylo skutečně v HALT před ack (= ne při přerušení mezi
 *     běžnými instrukcemi).
 *   - RST opcode 0xC7..0xFF dispatch, fire před push PC do stacku.
 *
 * PC předávaný do callbacku:
 *   - HALT_ENTER:   adresa za HALT instrukcí (= rPC + 1 po fetch).
 *   - HALT_EXIT:    cpu->pc v okamžiku exit (= adresa za HALT,
 *                   kam se vrátí po obsluze IRQ/NMI).
 *   - RST_xx:       adresa za RST opcode (= rPC po fetch, před push
 *                   do stacku; konzument si může načíst adresu RST
 *                   instrukce jako pc - 1 pokud potřebuje).
 *
 * Hot path: NULL ptr check v callsite (= nulový overhead pokud
 * nenastaven). Nezávislý na existujícím halt_cb.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param event Typ control eventu (z80_cpu_ctrl_event_t cast na u8).
 * @param pc PC v okamžiku eventu (viz výše mapping per event type).
 * @param user_data Uživatelská data předána při registraci.
 */
typedef void (*z80_cpu_ctrl_event_cb)(struct z80_s *cpu,
                                      u8 event,
                                      u16 pc,
                                      void *user_data);

/**
 * @brief Callback volaný při přijetí CALL instrukce (taken větve).
 *
 * Fire bezprostředně před `PUSH(rPC); rPC = target;` v opcode handleru
 * - tedy v okamžiku, kdy už proběhl FETCH16 cíle, ale stack ještě
 * nemá uloženou návratovou adresu a PC ukazuje za CALL instrukci
 * (= shodně s tím, co se vzápětí pushne).
 *
 * Pokrývá všechny CALL opkódy:
 *   - unconditional CALL nn (0xCD)
 *   - CALL cc, nn (0xC4 / 0xCC / 0xD4 / 0xDC / 0xE4 / 0xEC / 0xF4 / 0xFC)
 *
 * U podmíněných variant fire jen pokud je podmínka splněna (= CALL
 * skutečně přijat, PC bude přepsán cílem). Při condition=false se
 * callback nevolá.
 *
 * Vyhrazeno pro callstack subsystémy (shadow stack push). Zero overhead
 * v hot path při NULL ptr (NULL check v callsite). Nezávisle na
 * cpu_ctrl_event_cb - RST/CALL jsou rozdílné události.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param call_site Adresa CALL opkódu v paměti
 *                  (= return_addr - 3 pro 3-bytové CALL).
 * @param target Cílová adresa (= operand za CALL opkódem).
 * @param return_addr Adresa za CALL instrukcí (= co bude pushnuto na
 *                    stack a kam se RET vrátí; v okamžiku fire shodně
 *                    s cpu->pc).
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_call_cb)(struct z80_s *cpu,
                            u16 call_site,
                            u16 target,
                            u16 return_addr,
                            void *user_data);

/**
 * @brief Callback volaný při přijetí RET instrukce (taken větve).
 *
 * Fire bezprostředně před `rPC = POP();` v opcode handleru - tedy
 * v okamžiku, kdy stack ještě obsahuje návratovou adresu na vrcholu
 * a SP ukazuje na ni. Konzument může načíst pop_target přes PEEK16
 * (provedeno v callsite) a porovnat sp_before_pop se shadow stack
 * záznamem (= match podle SP, ne podle adresy).
 *
 * Pokrývá:
 *   - unconditional RET (0xC9)
 *   - RET cc (0xC0 / 0xC8 / 0xD0 / 0xD8 / 0xE0 / 0xE8 / 0xF0 / 0xF8)
 *
 * U podmíněných variant fire jen pokud je podmínka splněna. Při
 * condition=false se POP nedělá a callback se nevolá.
 *
 * NEPOKRÝVÁ RETI (ED 4D) ani RETN (ED 45). Ty mají vlastní reti_cb
 * resp. iff_change_cb s reason=RETI/RETN. Callstack si interrupt
 * návraty řadí přes iff_change_cb.
 *
 * Vyhrazeno pro callstack subsystémy (shadow stack pop / unwind).
 * Zero overhead v hot path při NULL ptr (NULL check v callsite).
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param pop_target Adresa, na kterou se CPU vrátí (= PEEK16(sp) v
 *                   okamžiku fire, vzápětí nahraje do PC).
 * @param sp_before_pop Hodnota SP před POP (= ukazatel na pop_target
 *                      na stacku).
 * @param user_data Uživatelská data předána při registraci callbacku.
 */
typedef void (*z80_ret_cb)(struct z80_s *cpu,
                           u16 pop_target,
                           u16 sp_before_pop,
                           void *user_data);

/** @} */

/**
 * @brief Pár registrů s 16bit/8bit přístupem (little-endian).
 *
 * Umožňuje přístup k registrovému páru jako k 16bitové hodnotě (w)
 * nebo ke dvěma 8bitovým polovinám (h, l).
 *
 * @invariant Na little-endian platformě: l je na nižší adrese, h na vyšší.
 */
typedef union {
    u16 w;         /**< 16bitový přístup */
    struct {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        u8 l, h;   /**< 8bitový přístup: nízký a vysoký bajt */
#else
        u8 h, l;
#endif
    };
} z80_pair_t;

/**
 * @brief Pointery na lokální registrovou cache uvnitř z80_execute().
 *
 * Během běhu z80_execute() jsou hlavní registry drženy v lokálních
 * proměnných pro rychlost (kompilátor je drží v CPU registrech).
 * Aby callbacky volané z průběhu instrukce mohly transparentně měnit
 * registry přes z80_set_reg(), z80_execute() vyplní tuto strukturu
 * adresami svých lokálních proměnných a zaregistruje ji v z80_t._active_cache.
 *
 * z80_set_reg() pak při zápisu nejen aktualizuje pole z80_t (cpu->af.w,
 * cpu->bc.w, ...), ale současně přes tyto pointery i lokální cache,
 * aby se změna projevila ihned v probíhající instrukci.
 *
 * @invariant Pokud je _active_cache != NULL, ukazuje na strukturu
 *            žijící po dobu jediného běhu z80_execute(). Mimo z80_execute()
 *            musí být _active_cache == NULL.
 */
typedef struct z80_local_cache_s {
    u8  *A, *F;       /**< AF pár */
    u8  *B, *C;       /**< BC pár */
    u8  *D, *E;       /**< DE pár */
    u8  *H, *L;       /**< HL pár */
    u16 *PC, *SP, *WZ;/**< PC, SP, WZ */
    u8  *R, *Q;       /**< R refresh, Q interní */
} z80_local_cache_t;

/**
 * @brief Stav procesoru Z80 s multi-instance callbacky.
 *
 * Obsahuje všechny registry, přerušovací systém, čítače cyklů
 * a callbacky s user_data pro každý typ operace.
 * IX, IY a alternativní sada zůstávají ve struktuře (méně časté přístupy).
 * Hlavní registry (AF, BC, DE, HL, PC, SP, WZ, R) jsou v z80_execute()
 * cachovány do lokálních proměnných pro rychlejší přístup.
 *
 * @invariant im je vždy 0, 1 nebo 2.
 * @invariant mread_cb a mwrite_cb nesmějí být NULL (nastaví se default).
 * @invariant _active_cache je NULL mimo z80_execute().
 */
/**
 * @brief Stav nedokončeného přijetí INT v IM 0 (pole z80_t::im0_seq).
 *
 * V IM 0 dodá opkód instrukce zdroj přerušení, i bajt za prefixem CB, DD,
 * ED a FD (změřeno na MZ-800). Řetěz prefixů DD/FD ze zdroje se dělí po
 * prefixech: přijetí skončí za prefixem a další krok (z80_step,
 * z80_execute) načte další opkód opět ze zdroje. Hodnota zároveň říká,
 * odkud se opkód bere. Hodnota Z80_IM0_SEQ_MEM v témže poli drží rozdělený
 * dlouhý řetěz prefixů z paměti (mimo přijetí přerušení), aby vstup kroku
 * nepotřeboval další test.
 */
typedef enum {
    Z80_IM0_SEQ_NONE   = 0, /**< Žádná instrukce nepokračuje, krok bere instrukci z paměti */
    Z80_IM0_SEQ_BUS    = 1, /**< Další opkód přečte intread_cb (žádost z80_int; na MZ-800 duch sběrnice) */
    Z80_IM0_SEQ_VECTOR = 2, /**< Další opkód je znovu vektor přijaté žádosti im0_vector (žádost z80_irq, nebo bez intread_cb) */
    Z80_IM0_SEQ_MEM    = 3, /**< Nejde o IM 0: řetěz prefixů DD/FD z paměti přesáhl strop jednoho kroku. Poslední prefix (im0_prefix) je přečtený i započtený, příští krok pokračuje bajtem za ním z paměti; mezi tím se nepřijme INT ani NMI a nevolá se post_step */
} z80_im0_seq_t;

typedef struct z80_s {
    /* Hlavní registrová sada */
    z80_pair_t af, bc, de, hl;
    /* Alternativní registrová sada */
    z80_pair_t af2, bc2, de2, hl2;
    /* Indexové registry */
    z80_pair_t ix, iy;
    /* Interní registr MEMPTR/WZ - ovlivňuje F3/F5 u BIT n,(HL) aj. */
    z80_pair_t wz;
    /* Speciální registry */
    u16 sp;          /**< Stack Pointer */
    u16 pc;          /**< Program Counter */
    u8  i;           /**< Interrupt Vector */
    u8  r;           /**< Memory Refresh - +1 za každý M1 cyklus (i opakovaný fetch HALT a potvrzení INT/NMI), mění se jen bity 0-6 */
    /* Přerušovací systém */
    u8  iff1, iff2;  /**< Interrupt Flip-Flops */
    u8  im;          /**< Interrupt Mode (0, 1, 2) */
    /* Stavy */
    bool halted;      /**< CPU je v HALT stavu */
    bool int_pending;  /**< Čekající přerušení */
    bool nmi_pending;  /**< Čekající NMI */
    bool ei_delay;     /**< Odklad maskovaného přerušení o 1 instrukci: po EI a po RETN / RETI, které změní IFF1 z 0 na 1 */
    bool ld_a_ir;      /**< Poslední instrukce byla LD A,I / LD A,R: přijetí INT hned za ní vynuluje P/V (UM0080, změřeno na MZ-800); maže ho přijetí a začátek další instrukce */
    u8   int_vector;   /**< Vektor přerušení: před přijetím vektor čekající explicitní žádosti (z80_irq; po z80_int 00h), po přijetí vektor skutečně použitý (IM 0 / IM 2), pokud během přijetí nepřišla nová žádost (ta si svůj vektor ponechá). Přijatý vektor spolehlivě nese int_ack_vector */
    bool      int_vector_valid; /**< Čekající žádost nese explicitní vektor (z80_irq, i 00h); false = při přijetí číst vektor callbackem intread_cb. Přijetí ho maže. */
    u8   q;            /**< Interní registr Q: F po instrukci, která zapsala příznaky, jinak 0 (YF/XF u SCF/CCF) */
    u8   im0_seq;      /**< z80_im0_seq_t: instrukce pokračuje dalším krokem (řetěz DD/FD ze zdroje v IM 0, nebo dlouhý řetěz prefixů z paměti); mezi tím se nepřijme INT ani NMI */
    u8   im0_vector;   /**< Vektor přijaté žádosti v IM 0 (první opkód instrukce). Při im0_seq == Z80_IM0_SEQ_VECTOR zdroj dalších opkódů řetězu; nová žádost (z80_irq z callbacku nebo mezi kroky) ho nemění, čeká v int_vector na příští přijetí */
    u8   im0_prefix;   /**< 0, nebo 0DDh / 0FDh: prefix, který řetěz v IM 0 už přečetl ze zdroje a předchozí krok skončil před ním; příští krok ho provede bez nového čtení ze zdroje. Při Z80_IM0_SEQ_MEM poslední prefix řetězu z paměti, který předchozí krok přečetl i započetl. Nenulový jen při im0_seq != Z80_IM0_SEQ_NONE */
    /* Počítadlo cyklů */
    u32 cycles;        /**< Aktuální T-stavy ve frame */
    u32 total_cycles;  /**< Celkový počet T-stavů */
    int wait_cycles;   /**< Extra wait states vložené I/O zařízením */
    int op_tstate;     /**< T-stavy od začátku aktuální instrukce: v callbacku paměti a portu konec probíhajícího přístupu na sběrnici; zahrnuje vnitřní takty před přístupem podle délek M-cyklů Zilog UM0080 (inkrementují ho FETCH/RD/WR/IO a TINT) a čekací takty z80_add_wait_states() */

    /* Callbacky s user_data - pro multi-instance */
    z80_mread_cb  mread_cb;     /**< Callback pro čtení z paměti */
    void         *mread_data;   /**< User data pro mread_cb */
    z80_mwrite_cb mwrite_cb;    /**< Callback pro zápis do paměti */
    void         *mwrite_data;  /**< User data pro mwrite_cb */
    z80_pread_cb  pread_cb;     /**< Callback pro čtení z I/O portu */
    void         *pread_data;   /**< User data pro pread_cb */
    z80_pwrite_cb pwrite_cb;    /**< Callback pro zápis na I/O port */
    void         *pwrite_data;  /**< User data pro pwrite_cb */
    z80_intread_cb intread_cb;  /**< Callback pro čtení vektoru přerušení */
    void          *intread_data;/**< User data pro intread_cb */
    z80_intack_cb  intack_cb;   /**< Callback pro INTACK signál */
    void          *intack_data; /**< User data pro intack_cb */
    z80_reti_cb    reti_cb;     /**< Callback pro RETI notifikaci */
    void          *reti_data;   /**< User data pro reti_cb */
    z80_ei_cb      ei_cb;       /**< Callback volaný při EI instrukci */
    void          *ei_data;     /**< User data pro ei_cb */
    z80_di_cb      di_cb;       /**< Callback volaný při DI instrukci */
    void          *di_data;     /**< User data pro di_cb */
    z80_im_cb      im_cb;       /**< Callback volaný při IM 0/1/2 změně */
    void          *im_data;     /**< User data pro im_cb */
    z80_halt_cb    halt_cb;     /**< Callback volaný při HALT instrukci */
    void          *halt_data;   /**< User data pro halt_cb */
    z80_nmi_cb     nmi_cb;      /**< Callback volaný při NMI assertion */
    void          *nmi_data;    /**< User data pro nmi_cb */
    z80_iff_change_cb iff_change_cb; /**< Callback volaný při změně IFF1/IFF2 */
    void          *iff_change_data;  /**< User data pro iff_change_cb */
    z80_cpu_ctrl_event_cb cpu_ctrl_event_cb; /**< Callback pro CPU control eventy (HALT, RST) */
    void          *cpu_ctrl_event_data;      /**< User data pro cpu_ctrl_event_cb */
    z80_call_cb    call_cb;     /**< Callback pro CALL dispatch (callstack push) */
    void          *call_data;   /**< User data pro call_cb */
    z80_ret_cb     ret_cb;      /**< Callback pro RET dispatch (callstack pop) */
    void          *ret_data;    /**< User data pro ret_cb */
    /** Post-step callback - voláno po každé dokončené instrukci (z80_step
     *  i z80_execute), ne po samotném přijetí přerušení (MZ-700 per-line WAIT). */
    void (*post_step_cb)(struct z80_s *cpu, void *data);
    void *post_step_data;       /**< User data pro post_step_cb */

    /**
     * Pointery na lokální registrovou cache aktivní instance z80_execute().
     * Nenulové pouze během běhu z80_execute(); umožňuje z80_set_reg()
     * propsat změny i do lokálních proměnných probíhající instrukce.
     * Mimo z80_execute() musí být NULL.
     */
    z80_local_cache_t *_active_cache;

    /* Výsledek posledního přijetí INT: výstup pro hostitele, platný od
     * návratu přijetí do dalšího přijetí INT (NMI ho nemění). Snapshot ani
     * otisk stavu ho neukládají, nejde o stav procesoru. Leží za horkými
     * poli, aby neposouval jejich offsety (měřeno: uprostřed struktury
     * zpomalil z80_step asi o 4 %). */
    u8   int_ack_vector;   /**< Vektor skutečně použitý posledním přijetím INT (opkód v IM 0, záznam tabulky v IM 2; v IM 1 přečtený, ale nepoužitý). Na rozdíl od int_vector ho nová žádost nemění */
    u8   int_ack_im;       /**< Režim IM při vstupu do posledního přijetí INT (instrukce z IM 0 ho smí změnit, např. ED 5E) */
    bool      int_ack_explicit; /**< Vektor posledního přijetí INT nesla žádost (z80_irq), intread_cb se nevolal */
    bool      int_ack_im0_call; /**< Instrukce dodaná posledním přijetím INT v IM 0 uložila návratovou adresu (RST, CALL, provedené CALL cc). U řetězu prefixů přes víc kroků ho nastaví až krok, který instrukci dokončí */

#ifdef CPU_Z80_RAM_FASTPATH
    /**
     * @name RAM-access fast-path (opt-in)
     *
     * Page-table 16 záznamů (1 / 4 KiB stránka, index addr>>12). Každá stránka
     * je BUĎ přímý ukazatel na bázi 4 KiB čisté RAM (přístup ptr[addr&0xFFF]),
     * NEBO NULL = "NEEDS_CALLBACK" (mapped IO/ROM/contended) - tehdy RD/WR makro
     * spadne na původní mread_cb/mwrite_cb (přesný side-effect/timing zachován).
     *
     * Tabulky plní a invaliduje integrující vrstva (voláním z80_set_ram_fastpath)
     * při každé změně mapování (banking). Jádro je arch-independent - jen
     * konzumuje pointery, nezná mapovací pravidla.
     *
     * @invariant Stránka je v ram_fp_read/write non-NULL pouze pokud čistý RAM
     *            přístup na ni je BIT-IDENTICKÝ s průchodem přes memory_*_cb
     *            (včetně všech vedlejších efektů - viz ram_fp_dbus_latch).
     * @{
     */
    u8 *ram_fp_read[16];   /**< Read page-table: NULL = callback, jinak báze 4 KiB banku. */
    u8 *ram_fp_write[16];  /**< Write page-table: NULL = callback, jinak báze 4 KiB banku. */
    /**
     * Ukazatel na volitelný "data bus latch" integrující vrstvy: poslední bajt,
     * který šel po datové sběrnici. Čistá RAM cesta v read callbacku ho
     * nastavuje na přečtenou hodnotu a ve write callbacku na zapsanou -
     * fast-path read i write ho proto replikují (od v0.3.8 i write), jinak
     * nejsou bit-identické s cestou přes callback. Využití např. "duch"
     * sběrnice: bajt, který CPU přečte jako vektor IM 2, když ho žádné
     * zařízení nedodá.
     * NULL = vrstva latch nepoužívá (fast-path ho pak neaktualizuje).
     */
    u8 *ram_fp_dbus_latch;
    /**
     * Gating: fast-path je aktivní jen když true. Integrující vrstva ho nastaví
     * false kdykoliv je nainstalován logging callback (debugger/trace) - tam
     * mají read callbacky vedlejší efekty, které fast-path neumí replikovat,
     * takže tam zůstává plný callback.
     */
    bool ram_fp_enabled;
    /** @} */
#endif
} z80_t;

/**
 * @brief Enum pro přístup k registrům přes z80_get_reg/z80_set_reg.
 */
typedef enum {
    Z80_REG_AF,   /**< Pár AF */
    Z80_REG_BC,   /**< Pár BC */
    Z80_REG_DE,   /**< Pár DE */
    Z80_REG_HL,   /**< Pár HL */
    Z80_REG_AF2,  /**< Alternativní AF' */
    Z80_REG_BC2,  /**< Alternativní BC' */
    Z80_REG_DE2,  /**< Alternativní DE' */
    Z80_REG_HL2,  /**< Alternativní HL' */
    Z80_REG_IX,   /**< Indexový registr IX */
    Z80_REG_IY,   /**< Indexový registr IY */
    Z80_REG_SP,   /**< Stack Pointer */
    Z80_REG_PC,   /**< Program Counter */
    Z80_REG_WZ,   /**< Interní registr MEMPTR/WZ */
    Z80_REG_IR    /**< I (vysoký bajt), R (nízký bajt) */
} z80_reg_t;

/* ========== Životní cyklus ========== */

/**
 * @brief Vytvoří novou CPU instanci s callbacky.
 *
 * Alokuje paměť pro z80_t, inicializuje lookup tabulky (při prvním volání),
 * nastaví callbacky a provede reset.
 *
 * @param mread Callback pro čtení z paměti (nesmí být NULL).
 * @param mread_data User data pro mread.
 * @param mwrite Callback pro zápis do paměti (nesmí být NULL).
 * @param mwrite_data User data pro mwrite.
 * @param pread Callback pro čtení z I/O portu (nesmí být NULL).
 * @param pread_data User data pro pread.
 * @param pwrite Callback pro zápis na I/O port (nesmí být NULL).
 * @param pwrite_data User data pro pwrite.
 * @param intread Callback pro čtení vektoru přerušení (může být NULL).
 * @param intread_data User data pro intread.
 * @return Ukazatel na novou CPU instanci, nebo NULL při chybě alokace.
 * @post Všechny registry jsou v defaultním stavu (z80_reset).
 */
z80_t *z80_create(
    z80_mread_cb mread, void *mread_data,
    z80_mwrite_cb mwrite, void *mwrite_data,
    z80_pread_cb pread, void *pread_data,
    z80_pwrite_cb pwrite, void *pwrite_data,
    z80_intread_cb intread, void *intread_data
);

/**
 * @brief Zničí CPU instanci a uvolní paměť.
 *
 * @param cpu Ukazatel na CPU instanci. Může být NULL (no-op).
 */
void z80_destroy(z80_t *cpu);

/**
 * @brief Reset CPU do výchozího stavu.
 *
 * Zachovává callbacky, resetuje registry, přerušovací systém a účty
 * T-stavů (cycles, total_cycles, wait_cycles, op_tstate).
 *
 * @param cpu Ukazatel na CPU instanci.
 * @pre cpu != NULL.
 * @post Všechny registry jsou v defaultním stavu, callbacky zachovány.
 * @post op_tstate == 0 a wait_cycles == 0: kód, který je čte mimo instrukci
 *       (např. synchronizace času periferií před první instrukcí), nevidí
 *       délku ani čekací stavy instrukce z doby před resetem.
 */
void z80_reset(z80_t *cpu);

/* ========== Emulace ========== */

/**
 * @brief Provedení jedné instrukce (per-step jádro).
 *
 * Používá per-step variantu jádra (registry přímo v cpu->, bez prologu/epilogu
 * registrové cache) - určeno pro cycle-accurate hostitelské smyčky volající
 * po jedné instrukci. Sémantika je bit-identická s z80_execute(cpu, 1).
 *
 * Na vstupu může přijmout čekající přerušení; pak provede ještě první
 * instrukci obsluhy a vrátí součet. Po instrukci zavolá post_step a přijme
 * přerušení, je-li možné. Odklad po EI (ei_delay) při návratu nemaže, smaže
 * ho vstup příštího kroku před další instrukcí.
 *
 * Při cpu->im0_seq (nedokončené přijetí v IM 0, řetěz prefixů DD/FD ze
 * zdroje přerušení) krok místo instrukce z paměti zpracuje další prefix
 * ze zdroje; post_step se nevolá a nic se nepřijme. Při Z80_IM0_SEQ_MEM
 * (řetěz víc než 64 prefixů DD/FD z paměti, který předchozí krok rozdělil)
 * krok pokračuje bajtem za posledním prefixem; post_step a přijetí
 * přerušení přijdou až po dokončení instrukce.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @return Počet T-stavů spotřebovaných instrukcí (včetně WAIT z callbacků
 *         a post_step a případného přijetí přerušení).
 * @pre cpu != NULL.
 * @post cpu->wait_cycles == 0.
 */
int z80_step(z80_t *cpu);

/**
 * @brief Provedení instrukcí po dobu daného počtu T-stavů (dávka).
 *
 * Hranice instrukcí mají stejný průběh jako u opakovaného z80_step():
 * post_step po každé instrukci, přijetí přerušení na první hranici, kde je
 * možné (i žádost zadaná z callbacku paměti, I/O nebo post_step během
 * dávky), odklad po EI a po RETN/RETI právě jedna instrukce i přes konec
 * dávky. Výsledek tak nezávisí na tom, jak se běh rozdělí do dávek.
 * Bez čekajících žádostí a bez post_step jde dávka rychlou cestou.
 *
 * Po HALT dávka končí (opakovaný fetch HALT je pak jedno volání po 4 T).
 * Při cpu->im0_seq zpracuje volání jen další úsek rozdělené instrukce
 * (prefix ze zdroje IM 0, nebo pokračování dlouhého řetězu prefixů
 * z paměti, jako z80_step) a vrátí se; dávka skončí i po přijetí v IM 0,
 * které řetěz prefixů nedokončilo, a po 64 prefixech DD/FD z paměti za
 * sebou (krok uprostřed instrukce, cpu->im0_seq = Z80_IM0_SEQ_MEM).
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param target_cycles Cílový počet T-stavů k provedení.
 * @return Skutečný počet provedených T-stavů. Bývá >= target_cycles; méně
 *         po HALT a při nedokončeném přijetí v IM 0 (cpu->im0_seq).
 * @pre cpu != NULL.
 * @post cpu->wait_cycles == 0.
 */
int z80_execute(z80_t *cpu, int target_cycles);

/* ========== Přerušení ========== */

/**
 * @brief Vyvolání maskovaného přerušení s callbackem pro vektor.
 *
 * Vektor se čte přes intread_cb callback až při přijetí (bez callbacku
 * 00h). Přepíše dosud nepřijatou žádost včetně explicitního vektoru.
 * V IM 0 je vektor opkód instrukce a intread_cb se volá i pro každý další
 * opkód ze zdroje (bajt za prefixem CB, DD, ED, FD).
 *
 * @post int_pending = true, int_vector = 0, int_vector_valid = false.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @pre cpu != NULL.
 */
void z80_int(z80_t *cpu);

/**
 * @brief Vyvolání maskovaného přerušení s explicitním vektorem.
 *
 * Vektor je uložen přímo a při přijetí se intread_cb nevolá, platí to
 * i pro vektor 00h. IM 0: vektor je opkód instrukce, kterou CPU provede
 * (RST n skočí na n, 00h je NOP, CDh je CALL s operandy z adresy PC); bajt
 * za prefixem je znovu vector. IM 1: ignorován. IM 2: záznam tabulky na
 * adrese (I << 8) | vector (bit 0 se nemaskuje). Přepíše dosud nepřijatou
 * žádost.
 *
 * Výsledek přijetí INT (z80_irq i z80_int): cpu->int_ack_vector (vektor
 * skutečně použitý), cpu->int_ack_im (IM při vstupu), cpu->int_ack_explicit
 * (vektor nesla žádost z80_irq) a cpu->int_ack_im0_call (instrukce z IM 0
 * uložila návratovou adresu). Platí do dalšího přijetí INT a nezávisí na
 * žádosti, kterou mezitím zadá callback (ta čeká v int_pending /
 * int_vector).
 * Callbacky přijetí INT (cpu_ctrl_event HALT_EXIT, intack_cb, iff_change_cb,
 * intread_cb) začínají s cpu->op_tstate = 0, začátek cyklu potvrzení. Čekací
 * takty, které callback přidá (z80_add_wait_states()), se do op_tstate
 * přičtou: další callbacky je vidí a přístupy přijetí na sběrnici (zásobník,
 * tabulka IM 2) se o ně posunou.
 * U řetězu prefixů ze zdroje v IM 0 proběhne čtení bajtu za prefixem ještě
 * v kroku, který prefix ukončil (vedlejší účinky intread_cb patří tomuto
 * kroku), jeho čas se ale počítá až dalšímu kroku.
 *
 * @post int_pending = true, int_vector = vector, int_vector_valid = true.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param vector Vektor přerušení (použito v IM0 a IM2).
 * @pre cpu != NULL.
 */
void z80_irq(z80_t *cpu, u8 vector);

/**
 * @brief Vyvolání nemaskovaného přerušení (NMI).
 *
 * @param cpu Ukazatel na CPU instanci.
 * @pre cpu != NULL.
 */
void z80_nmi(z80_t *cpu);

/* ========== Přístup k registrům ========== */

/**
 * @brief Čtení 16bitové hodnoty registru.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param reg Registr k přečtení.
 * @return 16bitová hodnota registru.
 * @pre cpu != NULL.
 */
u16 z80_get_reg(z80_t *cpu, z80_reg_t reg);

/**
 * @brief Zápis 16bitové hodnoty do registru.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param reg Registr k nastavení.
 * @param value 16bitová hodnota.
 * @pre cpu != NULL.
 * @post Zápis Z80_REG_AF vynuluje interní registr Q (jako POP AF), takže
 *       následující SCF/CCF vezme YF/XF z A or F.
 */
void z80_set_reg(z80_t *cpu, z80_reg_t reg, u16 value);

/**
 * @brief Zjištění zda je CPU v HALT stavu.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @return true pokud je CPU zastavena instrukcí HALT.
 * @pre cpu != NULL.
 */
bool z80_is_halted(z80_t *cpu);

/* ========== Dynamická změna callbacků ========== */

/** @name Settery pro callbacky
 * Umožňují dynamickou změnu callbacků za běhu.
 * @{ */
void z80_set_mread(z80_t *cpu, z80_mread_cb fn, void *data);
void z80_set_mwrite(z80_t *cpu, z80_mwrite_cb fn, void *data);
void z80_set_pread(z80_t *cpu, z80_pread_cb fn, void *data);
void z80_set_pwrite(z80_t *cpu, z80_pwrite_cb fn, void *data);
void z80_set_intread(z80_t *cpu, z80_intread_cb fn, void *data);
void z80_set_intack(z80_t *cpu, z80_intack_cb fn, void *data);
void z80_set_reti(z80_t *cpu, z80_reti_cb fn, void *data);
void z80_set_ei(z80_t *cpu, z80_ei_cb fn, void *data);
void z80_set_di(z80_t *cpu, z80_di_cb fn, void *data);
void z80_set_im_change(z80_t *cpu, z80_im_cb fn, void *data);
void z80_set_halt(z80_t *cpu, z80_halt_cb fn, void *data);
void z80_set_nmi_cb(z80_t *cpu, z80_nmi_cb fn, void *data);

#ifdef CPU_Z80_RAM_FASTPATH
/**
 * @brief Nastaví RAM-access fast-path page-table a gating (opt-in).
 *
 * Naplní ram_fp_read[]/ram_fp_write[] (16 záznamů / 4 KiB stránka), ukazatel
 * na data-bus latch a gating flag. Volat z integrující vrstvy při KAŽDÉ změně
 * mapování (banking) a při změně read/write callbacků (logging on/off). Jádro
 * pak v RD/WR makrech přeskakuje mread_cb/mwrite_cb pro stránky s non-NULL
 * ukazatelem. Dostupné jen při překladu s -DCPU_Z80_RAM_FASTPATH.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param read_table Pole 16 ukazatelů (NULL = callback, jinak báze 4 KiB banku). Kopíruje se.
 * @param write_table Pole 16 ukazatelů (NULL = callback, jinak báze 4 KiB banku). Kopíruje se.
 * @param dbus_latch Ukazatel na data-bus latch, nebo NULL. Drží se (ne kopie).
 *                   Fast-path do něj zapíše bajt přečtený i zapsaný v čisté
 *                   RAM; read i write callback hostitele ho mají pro RAM
 *                   nastavovat stejně, jinak cesta s fast-path a bez ní
 *                   nejsou bit-identické.
 * @param enabled true = fast-path aktivní; false = vždy callback (baseline).
 * @pre cpu != NULL, read_table != NULL, write_table != NULL.
 * @post Tabulky zkopírovány do cpu->; při enabled=false se obsah ignoruje v hot path.
 */
void z80_set_ram_fastpath(z80_t *cpu, u8 *const read_table[16],
                          u8 *const write_table[16],
                          u8 *dbus_latch, bool enabled);
#endif

void z80_set_iff_change(z80_t *cpu, z80_iff_change_cb fn, void *data);
void z80_set_cpu_ctrl_event(z80_t *cpu, z80_cpu_ctrl_event_cb fn, void *data);
void z80_set_call(z80_t *cpu, z80_call_cb fn, void *data);
void z80_set_ret(z80_t *cpu, z80_ret_cb fn, void *data);

/**
 * @brief Nastaví callback volaný po každé dokončené instrukci.
 *
 * Volá se po instrukci v z80_step() i v z80_execute() (v dávce po každé
 * instrukci, ne jednou za dávku), před rozhodnutím o přijetí přerušení.
 * Samotné přijetí přerušení callback nevolá. Callback smí přidat čekací
 * takty z80_add_wait_states() (započtou se k instrukci právě jednou) a
 * zadat žádost z80_int() / z80_irq() / z80_nmi() (posoudí se na téže
 * hranici). Registry čte a mění přes z80_get_reg() / z80_set_reg().
 * Registrovaný callback vypne rychlou cestu dávky.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param fn Callback, nebo NULL pro vypnutí.
 * @param data User data předaná zpět při volání.
 * @pre cpu != NULL.
 */
void z80_set_post_step(z80_t *cpu, void (*fn)(z80_t *cpu, void *data), void *data);
/** @} */

/**
 * @brief Přidání wait states z callbacku.
 *
 * Voláno z memory/IO callbacku pro přidání extra čekacích stavů
 * (např. PSG READY signál). Přičítá i do op_tstate.
 *
 * @param cpu Ukazatel na CPU instanci.
 * @param wait Počet extra T-stavů.
 * @pre cpu != NULL.
 */
void z80_add_wait_states(z80_t *cpu, int wait);

/** Řetězec verze knihovny. */
#define CPU_Z80_VERSION "v0.3.13"

#endif /* CPU_Z80_H */
