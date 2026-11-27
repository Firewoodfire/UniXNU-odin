/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350 / Adreno 660) PM4 command-stream builder.
 *
 * Everything here is the encoding contract of the vendor graphics driver for this generation,
 * transcribed from Inkypen79/kernel_xiaomi_odin @ a8182d2e0fe29a8fbd78fae66a6b1818a5df205f,
 * drivers/gpu/msm/adreno_pm4types.h and drivers/gpu/msm/adreno_a6xx.c. Marks: [V] read in a
 * complete file, [R] reported from that tree but not reproduced here.
 *
 * Why this file exists before any submission code: the first plan for the GPU area assumed a
 * PM4 **type-3** path had to be added, because the component catalog's AdrenoPM4 covers type 4
 * and 7 only. Reading the driver settles it - `ADRENO_LEGACY_PM4` is `GPUREV < 500`
 * ([V] adreno_pm4types.h:325) and A660 is above that, so every CP command this device receives
 * is a type-7 packet ([V] adreno_a6xx.c:1008 CP_ME_INIT, :1120 CP_SET_PSEUDO_REGISTER, :1133
 * CP_CONTEXT_SWITCH_YIELD, :1255 CP_SET_MARKER). A type-3 writer would have been dead code.
 *
 * Four properties are easy to lose and are therefore asserted, not assumed:
 *
 * 1. `count` in a type-7 header is the payload size **excluding** the header, and it is 14 bits
 *    wide with odd parity over those 14 bits stored at bit 15; the opcode is 7 bits at [22:16]
 *    with its own odd parity at bit 23; bits [27:24] must read as zero ([V] :176-203, :231-238).
 *    Parity is computed by a nibble-fold against the constant 0x9669, not counted in a loop.
 * 2. A memory-accessing packet's header counts the address dwords it will emit:
 *    `cp_mem_packet(opcode, size, num_mem)` = type7(opcode, size + num_mem) ([V] :281-289),
 *    which is why the indirect-buffer packet is declared with size 2 and one address.
 * 3. A 64-bit GPU address is always two words, low then high ([V] :302-320). Nothing may write
 *    it as a single dword "because the field looked 32 bits wide".
 * 4. Address-carrying packets are bracketed by CP_SET_PROTECTED_MODE 0/1 in the driver's own
 *    preemption path ([V] adreno_a6xx.c:1118-1131), so the builder models it as a state the
 *    caller must close, and reports it if the stream ends inside protected mode.
 *
 * Type-4 is intentionally minimal. The vendor encoder masks the register-index field to 18 bits
 * while the vendor reader extracts 19 ([V] :192-197 versus :230), so the "base index one,
 * direct access" bit cannot be represented by the same encoder that omits it. Rather than
 * guess which of the two is right, `op_type4_enc()` refuses an index with bit 18 set. On this
 * generation register writes do not go through PM4 at all - the GMU owns them - so nothing is
 * blocked by that refusal.
 */
#ifndef ODIN_GPU_PM4_H
#define ODIN_GPU_PM4_H

#include <stddef.h>
#include <stdint.h>

/* ---- packet type fields ----------------------------------------------------------- */
#define OP_TYPE0  (0u << 30)   /* [V] adreno_pm4types.h:11 */
#define OP_TYPE3  (3u << 30)   /* [V] :12 */
#define OP_TYPE4  (4u << 28)   /* [V] :13 */
#define OP_TYPE7  (7u << 28)   /* [V] :14 */

/* ---- CP opcodes this port needs first ([V] adreno_pm4types.h, one line each) ------ */
#define OP_CP_WAIT_MEM_WRITES        0x12u  /* [V] :28 */
#define OP_CP_WAIT_FOR_ME            0x13u  /* [V] :127 */
#define OP_CP_NOP                    0x10u  /* [V] :34 */
#define OP_CP_WAIT_FOR_IDLE          0x26u  /* [V] :40 */
#define OP_CP_INDIRECT_BUFFER_PFD    0x37u  /* [V] :37 */
#define OP_CP_WAIT_REG_MEM           0x3cu  /* [V] :43 */
#define OP_CP_INDIRECT_BUFFER_PFE    0x3fu  /* [V] :150 */
#define OP_CP_SET_DRAW_STATE         0x43u  /* [V] :330 */
#define OP_CP_EVENT_WRITE            0x46u  /* [V] :79 */
#define OP_CP_ME_INIT                0x48u  /* [V] :31 */
#define OP_CP_WAIT_REG_EQ            0x52u  /* [V] :46 */
#define OP_CP_SET_PSEUDO_REGISTER    0x56u  /* [V] :55 */
#define OP_CP_SET_PROTECTED_MODE     0x5fu  /* [V] :132 */
#define OP_CP_SET_MARKER             0x65u  /* [V] :58 */
#define OP_CP_CONTEXT_SWITCH_YIELD   0x6bu  /* [V] :111 */

/* LOAD_STATE field shifts ([V] :158-162) and the amble type used for preemption (:165). */
#define OP_LOADSTATE_DSTOFFSET_SHIFT  0u
#define OP_LOADSTATE_STATESRC_SHIFT   16u
#define OP_LOADSTATE_BLOCKID_SHIFT    19u
#define OP_LOADSTATE_NUMOFUNITS_SHIFT 22u
#define OP_LOADSTATE_STATETYPE_SHIFT  0u
#define OP_LOADSTATE_EXTSRCADDR_SHIFT 2u
#define OP_CP_KMD_AMBLE_TYPE          3u

/* GFX decode space: a register offset is expressed relative to 0x2000 in block 0x4
 * ([V] :245-247 CP_REG). */
#define OP_GFX_DECODE_BASE 0x2000u
#define OP_GFX_DECODE_BLOCK (0x4u << 16)

/* CP_ME_INIT. The declared payload is 12 dwords including the header's count of 11
 * ([V] adreno_a6xx.h:190 A6XX_CP_INIT_DWORDS 12) and the field list below is the driver's own,
 * in its own order ([V] adreno_a6xx.c:1008-1040). */
#define OP_INIT_DWORDS 12u
#define OP_INIT_MAX_CONTEXT                  (1u << 0)
#define OP_INIT_ERROR_DETECTION_CONTROL      (1u << 1)
#define OP_INIT_HEADER_DUMP                  (1u << 2)
#define OP_INIT_DEFAULT_RESET_STATE          (1u << 3)
#define OP_INIT_DRAWCALL_FILTER_RANGE        (1u << 4)
#define OP_INIT_UCODE_WORKAROUND_MASK        (1u << 5)
#define OP_INIT_OPERATION_MODE_MASK          (1u << 6)
#define OP_INIT_REGISTER_INIT_LIST           (1u << 7)
#define OP_INIT_REGISTER_INIT_LIST_SPINLOCK  (1u << 8)
/* The mask this driver compiles in, verbatim ([V] adreno_a6xx.c:985-991). */
#define OP_INIT_VENDOR_MASK (OP_INIT_MAX_CONTEXT | OP_INIT_ERROR_DETECTION_CONTROL | \
    OP_INIT_HEADER_DUMP | OP_INIT_DEFAULT_RESET_STATE | OP_INIT_UCODE_WORKAROUND_MASK | \
    OP_INIT_OPERATION_MODE_MASK | OP_INIT_REGISTER_INIT_LIST_SPINLOCK)

#define OP_OK             0
#define OP_ERR_PARAM   (-22)   /* an argument the encodings cannot represent */
#define OP_ERR_NOSPACE (-28)   /* the stream is full */
#define OP_ERR_UNBALANCED (-22) /* protected mode opened and never closed */

/* ---- pure encoders ---------------------------------------------------------------- */
uint32_t op_parity(uint32_t value);              /* odd parity, the vendor's own fold */
int op_type7_enc(uint32_t opcode, uint32_t count, uint32_t *out);
int op_type7_dec(uint32_t packet, uint32_t *opcode, uint32_t *count);
int op_type3_enc(uint32_t opcode, uint32_t count, uint32_t *out);
int op_type3_dec(uint32_t packet, uint32_t *opcode, uint32_t *count);
int op_type4_enc(uint32_t regindx, uint32_t count, uint32_t *out);
int op_type4_dec(uint32_t packet, uint32_t *regindx, uint32_t *count);
/* size + num_mem, because the address dwords are part of the counted payload ([V] :281-289). */
int op_type7_mem_enc(uint32_t opcode, uint32_t size, uint32_t num_mem, uint32_t *out);
/* CP_REG: refuses a register outside the decode space's 16-bit offset field rather than
 * wrapping it into the block bits, which is what the vendor's macro would do. */
int op_register_offset(uint32_t reg, uint32_t *out);

/* ---- the stream builder ----------------------------------------------------------- */
struct op_stream {
    uint32_t *words;
    unsigned capacity;    /* in dwords */
    unsigned used;
    int protected_mode;   /* the CP's protection state as the caller last declared it */
    int window_open;      /* 1 while a 0...1 address window has been opened and not closed */
    int error;            /* first failure, kept so a long build cannot lose it */
};

void os_init(struct op_stream *os, uint32_t *buffer, unsigned capacity_dwords);

/* One header plus its payload words. `count` must equal n_payload. */
int os_packet(struct op_stream *os, uint32_t opcode, uint32_t count, const uint32_t *payload,
              unsigned n_payload);
/* A memory packet: header sized for the address, then the address as two words. */
int os_mem_packet(struct op_stream *os, uint32_t opcode, uint32_t size, uint64_t gpuaddr,
                  uint32_t trailing);
int os_gpuaddr(struct op_stream *os, uint64_t gpuaddr);
int os_protected_mode(struct op_stream *os, int on);
int os_wait_for_me(struct op_stream *os);
int os_wait_for_idle(struct op_stream *os);
int os_nop_identifier(struct op_stream *os, uint32_t id);
int os_set_marker(struct op_stream *os, uint32_t marker);
int os_indirect_buffer(struct op_stream *os, uint64_t gpuaddr, uint32_t ctrl);
/* CP_CONTEXT_SWITCH_YIELD: address pair then two zero words ([V] adreno_a6xx.c:1133-1137). */
int os_context_switch_yield(struct op_stream *os, uint64_t ack_gpuaddr);
/* CP_SET_PSEUDO_REGISTER with the KMD amble pair, exactly the driver's six words
 * ([V] adreno_a6xx.c:1120-1131): 1, amble lo, amble hi, 2, secure lo, secure hi. */
int os_set_pseudo_register(struct op_stream *os, uint64_t amble, uint64_t secure_amble);
/* CP_ME_INIT. `reglist` is the power-up register list address, used only when the mask asks.
 * The stream must have OP_INIT_DWORDS dwords free; the count is declared, not counted. */
int os_me_init(struct op_stream *os, uint32_t mask, uint64_t reglist_gpuaddr);

/* Call when the stream is finished. Ending *inside* an address window - protection opened
 * off and never put back - is reported instead of accepted; ending with the CP protected is
 * normal, because that is the state the driver restores after every window. */
int os_finish(struct op_stream *os, unsigned *dwords_out);

/* How many dwords CP_ME_INIT would emit for a mask, for the declared-count check. */
unsigned op_me_init_dwords_for(uint32_t mask);

#endif /* ODIN_GPU_PM4_H */
