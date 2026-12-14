# cpu-z80 v0.3.13 - API Reference

Accurate and fast multi-instance Zilog Z-80A processor emulator.

## Overview

Multi-instance Z80A emulator in ANSI C. Each CPU instance carries its own callbacks and `user_data` - multiple independent instances can run simultaneously.

- Complete instruction set including undocumented instructions
- Precise T-state (cycle) counting
- Correct behavior of all flags including undocumented F3/F5
- Internal MEMPTR/WZ register
- Interrupt modes IM0, IM1, IM2 and NMI
- Callback system with user_data for memory, I/O and interrupts
- Event callbacks: ei/di/im/halt/nmi, iff_change, cpu_ctrl_event, call/ret (NULL by default)
- Two execution cores from one shared source: batch (`z80_execute`, register cache) and per-step (`z80_step`, registers in `cpu->`) - bit-identical
- Optional inline RAM fast-path (`-DCPU_Z80_RAM_FASTPATH`)

**Files:**

| File | Description |
|---|---|
| `cpu/z80.h` | Public API (types, structures, functions) |
| `cpu/z80.c` | Implementation |
| `utils/types.h` | Type aliases (u8, u16, u32, s8, ...) |

## Basic Usage

```c
#include "cpu/z80.h"

static u8 ram[65536];

static u8 mem_read(z80_t *cpu, u16 addr, int m1_state, void *data) {
    (void)cpu; (void)m1_state; (void)data;
    return ram[addr];
}

static void mem_write(z80_t *cpu, u16 addr, u8 value, void *data) {
    (void)cpu; (void)data;
    ram[addr] = value;
}

static u8 io_read(z80_t *cpu, u16 port, void *data) {
    (void)cpu; (void)data;
    return 0xFF;
}

static void io_write(z80_t *cpu, u16 port, u8 value, void *data) {
    (void)cpu; (void)port; (void)value; (void)data;
}

int main(void) {
    z80_t *cpu = z80_create(
        mem_read, NULL,
        mem_write, NULL,
        io_read, NULL,
        io_write, NULL,
        NULL, NULL       /* intread - not needed */
    );

    /* Load program into RAM... */

    /* Emulate 1 frame (69888 T-states for ZX Spectrum) */
    z80_execute(cpu, 69888);

    z80_destroy(cpu);
    return 0;
}
```

## Types

### Basic types (utils/types.h)

| Type | Description |
|---|---|
| `u8, u16, u32, u64` | Unsigned types (uint8_t ... uint64_t) |
| `s8, s16, s32` | Signed types (int8_t ... int32_t) |

### Callback types

```c
typedef u8   (*z80_mread_cb)(z80_t *cpu, u16 addr, int m1_state, void *user_data);
typedef void (*z80_mwrite_cb)(z80_t *cpu, u16 addr, u8 value, void *user_data);
typedef u8   (*z80_pread_cb)(z80_t *cpu, u16 port, void *user_data);
typedef void (*z80_pwrite_cb)(z80_t *cpu, u16 port, u8 value, void *user_data);
typedef u8   (*z80_intread_cb)(z80_t *cpu, void *user_data);
typedef void (*z80_intack_cb)(z80_t *cpu, void *user_data);
typedef void (*z80_reti_cb)(z80_t *cpu, void *user_data);
typedef void (*z80_ei_cb)(z80_t *cpu, void *user_data);
/* Further event callbacks (NULL by default) - full signatures in API_en.txt: */
typedef void (*z80_di_cb)(z80_t *cpu, void *user_data);
typedef void (*z80_im_cb)(z80_t *cpu, u8 new_im, void *user_data);
typedef void (*z80_halt_cb)(z80_t *cpu, void *user_data);
typedef void (*z80_nmi_cb)(z80_t *cpu, void *user_data);
typedef void (*z80_iff_change_cb)(z80_t *cpu, u8 iff1, u8 iff2, u8 reason, void *user_data);
typedef void (*z80_cpu_ctrl_event_cb)(z80_t *cpu, u8 event, u16 pc, void *user_data);
typedef void (*z80_call_cb)(z80_t *cpu, u16 from, u16 target, u16 ret, void *user_data);
typedef void (*z80_ret_cb)(z80_t *cpu, u16 target, u16 sp, void *user_data);
```

### z80_reg_t

Enum for `z80_get_reg()` / `z80_set_reg()`:

`Z80_REG_AF`, `Z80_REG_BC`, `Z80_REG_DE`, `Z80_REG_HL`, `Z80_REG_AF2`, `Z80_REG_BC2`, `Z80_REG_DE2`, `Z80_REG_HL2`, `Z80_REG_IX`, `Z80_REG_IY`, `Z80_REG_SP`, `Z80_REG_PC`, `Z80_REG_WZ`, `Z80_REG_IR`

### z80_t

CPU state structure. Directly accessible registers:

| Member | Description |
|---|---|
| `z80_pair_t af, bc, de, hl` | Main set |
| `z80_pair_t af2, bc2, de2, hl2` | Alternate set |
| `z80_pair_t ix, iy, wz` | Index + MEMPTR |
| `u16 sp, pc` | Stack Pointer, Program Counter |
| `u8 i, r` | Interrupt Vector, Refresh |
| `u8 iff1, iff2, im` | Interrupt system |
| `bool halted, int_pending, nmi_pending` | State flags |
| `u32 cycles, total_cycles` | T-state counters |
| `int wait_cycles` | Extra wait states |

## Functions

### Lifecycle

- **`z80_t *z80_create(mread, mread_data, mwrite, mwrite_data, pread, pread_data, pwrite, pwrite_data, intread, intread_data)`** - Create CPU instance. `intread` may be NULL. Returns NULL on failure.
- **`void z80_destroy(z80_t *cpu)`** - Destroy instance. `cpu` may be NULL.
- **`void z80_reset(z80_t *cpu)`** - Reset CPU. Preserves callbacks.

### Emulation

- **`int z80_step(z80_t *cpu)`** - Execute one instruction using the per-step core (registers in `cpu->`, no cache prologue/epilogue per call). Returns T-states. Use for cycle-accurate hosts. With `im0_seq` set (unfinished IM 0 acknowledge) it processes the next prefix from the interrupt source instead. A chain of more than 64 DD/FD prefixes from memory is split across steps (`im0_seq` = `Z80_IM0_SEQ_MEM`, last prefix in `im0_prefix`) but stays one instruction: no post_step and no interrupt inside, M1 of every byte once (since v0.3.13).
- **`int z80_execute(z80_t *cpu, int target_cycles)`** - Batch execute (register cache) until target T-states. Instruction boundaries behave as with repeated `z80_step()` (post_step per instruction, interrupt at the first possible boundary, EI delay survives the end of a batch). Returns actual count (usually >= target; less after HALT and with `im0_seq` set, when one IM 0 prefix is processed). Both cores share one source (`cpu/z80_execute.inc`) and are bit-identical.

### Interrupts

- **`void z80_int(z80_t *cpu)`** - Trigger maskable interrupt. Vector read via `intread` callback at acceptance.
- **`void z80_irq(z80_t *cpu, u8 vector)`** - Trigger maskable interrupt with explicit vector (used as is, 00h included). IM0: the vector is the opcode of an instruction the CPU executes (operands read from PC without incrementing it, the byte after a prefix comes from the source again; a DD/FD chain from the source leaves `im0_seq` set and is never finished on the MZ-800; with different prefixes the last one applies; the opcodes of an accepted instruction come from `im0_vector`, a new request waits for the next acceptance), IM1: ignored, IM2: `(I << 8) | vector` (bit 0 is not masked).
- **Acceptance result** (since v0.3.13) - after an INT acceptance `int_ack_vector` (vector used), `int_ack_im` (IM on entry), `int_ack_explicit` (vector carried by `z80_irq`) and `int_ack_im0_call` (IM 0 instruction stored a return address) describe that acceptance; a new request raised from `intack_cb` changes only `int_vector` / `int_vector_valid`. Acceptance callbacks see `op_tstate` = 0.
- **`void z80_nmi(z80_t *cpu)`** - Trigger NMI. Jump to 0x0066, IFF1 = 0, IFF2 unchanged. 11T.

### Register access

- **`u16 z80_get_reg(z80_t *cpu, z80_reg_t reg)`**
- **`void z80_set_reg(z80_t *cpu, z80_reg_t reg, u16 value)`**
- **`bool z80_is_halted(z80_t *cpu)`**

Registers are also directly accessible via `cpu->af.w`, `cpu->bc.h` etc.

### Dynamic callback changes

```c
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
void z80_set_iff_change(z80_t *cpu, z80_iff_change_cb fn, void *data);
void z80_set_cpu_ctrl_event(z80_t *cpu, z80_cpu_ctrl_event_cb fn, void *data);
void z80_set_call(z80_t *cpu, z80_call_cb fn, void *data);
void z80_set_ret(z80_t *cpu, z80_ret_cb fn, void *data);
void z80_set_post_step(z80_t *cpu, void (*fn)(z80_t *, void *), void *data);
```

### RAM fast-path (optional, `-DCPU_Z80_RAM_FASTPATH`)

```c
void z80_set_ram_fastpath(z80_t *cpu, u8 *const read_table[16],
                          u8 *const write_table[16],
                          u8 *dbus_latch, bool enabled);
```

16-entry page table (one 4 KiB page per entry, index `addr >> 12`). Non-NULL entries are clean-RAM bank bases accessed inline; NULL entries fall back to the memory callbacks. Call on every memory-map change. See `API_en.txt` §4.7.

### Utility

- **`void z80_add_wait_states(z80_t *cpu, int wait)`** - Add extra T-states from callbacks. Waits added in `intack_cb` (acknowledge cycle) lengthen the acknowledge and shift the following accesses of the acceptance (since v0.3.12).

## Flags

| Constant | Value | Description |
|---|---|---|
| `Z80_FLAG_C` | 0x01 | Carry |
| `Z80_FLAG_N` | 0x02 | Subtract |
| `Z80_FLAG_PV` | 0x04 | Parity/Overflow |
| `Z80_FLAG_3` | 0x08 | Undocumented bit 3 |
| `Z80_FLAG_H` | 0x10 | Half Carry |
| `Z80_FLAG_5` | 0x20 | Undocumented bit 5 |
| `Z80_FLAG_Z` | 0x40 | Zero |
| `Z80_FLAG_S` | 0x80 | Sign |

Access: `cpu->af.l`

## Constants

`CPU_Z80_VERSION` = `"v0.3.13"`

## Integration

```bash
gcc -O2 -I /path/to/cpu-z80 -c cpu/z80.c -o z80.o
gcc -o emulator emulator.c z80.o

# optional inline RAM fast-path:
gcc -O2 -DCPU_Z80_RAM_FASTPATH -I /path/to/cpu-z80 -c cpu/z80.c -o z80.o
```

Requirements: C99+, GCC/Clang (computed goto), little-endian platform.

## License

MIT - See [LICENSE](../LICENSE)
