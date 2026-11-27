/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Transcribed encodings; the citations in OdinGpuPm4.h name the files and lines.
 * Nothing here reaches hardware: the builder fills a caller-owned dword array.
 */
#include "OdinGpuPm4.h"

#include <stddef.h>

uint32_t op_parity(uint32_t value)
{
    /* [V] adreno_pm4types.h:169-173: fold the 32-bit word into one nibble and index a
     * constant. The table is the odd-parity function, so 0x9669 is part of the contract;
     * a hand-written bit count would be wrong for exactly the inputs the field widths hit. */
    uint32_t folded = value ^ (value >> 4) ^ (value >> 8) ^ (value >> 12) ^
                      (value >> 16) ^ (value >> 20) ^ (value >> 24) ^ (value >> 28);
    return (0x9669u >> (folded & 0xfu)) & 1u;
}

int op_type7_enc(uint32_t opcode, uint32_t count, uint32_t *out)
{
    /* [V] :200-203 */
    if (out == NULL || opcode > 0x7fu || count > 0x3fffu) return OP_ERR_PARAM;
    *out = OP_TYPE7 | (count & 0x3fffu) | (op_parity(count) << 15) |
           ((opcode & 0x7fu) << 16) | (op_parity(opcode) << 23);
    return OP_OK;
}

int op_type7_dec(uint32_t packet, uint32_t *opcode, uint32_t *count)
{
    /* [V] :231-238 - four conditions, all of them load-bearing. */
    uint32_t op, cnt;
    if ((packet & 0xf0000000u) != OP_TYPE7) return OP_ERR_PARAM;
    if ((packet & 0x0f000000u) != 0u) return OP_ERR_PARAM;
    op = (packet >> 16) & 0x7fu;
    cnt = packet & 0x3fffu;
    if (((packet >> 23) & 1u) != op_parity(op)) return OP_ERR_PARAM;
    if (((packet >> 15) & 1u) != op_parity(cnt)) return OP_ERR_PARAM;
    if (opcode != NULL) *opcode = op;
    if (count != NULL) *count = cnt;
    return OP_OK;
}

int op_type3_enc(uint32_t opcode, uint32_t count, uint32_t *out)
{
    /* [V] :185-188. The vendor's own validator requires the opcode's bit 7 and the
     * low byte to be zero (mask 0x80FE, [V] :216-219), so 7 usable opcode bits and a
     * one-based dword count are all this format can carry. */
    if (out == NULL || opcode > 0x7fu || count < 1u || count > 0x8000u) return OP_ERR_PARAM;
    *out = OP_TYPE3 | ((count - 1u) << 16) | ((opcode & 0xffu) << 8);
    return OP_OK;
}

int op_type3_dec(uint32_t packet, uint32_t *opcode, uint32_t *count)
{
    /* [V] :216-221 */
    if ((packet & 0xc0000000u) != OP_TYPE3) return OP_ERR_PARAM;
    if ((packet & 0x80feu) != 0u) return OP_ERR_PARAM;
    if (opcode != NULL) *opcode = (packet >> 8) & 0xffu;
    if (count != NULL) *count = ((packet >> 16) & 0x3fffu) + 1u;
    return OP_OK;
}

int op_type4_enc(uint32_t regindx, uint32_t count, uint32_t *out)
{
    /* [V] :190-196. The field is masked to 18 bits on the way in and read back as 19 bits,
     * and bit 18 is exactly the bit the block number occupies in the driver's own CP_REG
     * constant (block 0x4 is 1<<18, [V] :245-247), so encoding it would drop the block and
     * still write a parity bit computed over it. Refusing is the only honest option, and on
     * this generation nothing needs it: PM4 register writes belong to the older path, the
     * GMU owns the graphics registers. */
    if (out == NULL || count > 0x7fu) return OP_ERR_PARAM;
    if ((regindx & (1u << 18)) != 0u) return OP_ERR_PARAM;
    *out = OP_TYPE4 | (count & 0x7fu) | (op_parity(count) << 7) |
           ((regindx & 0x3ffffu) << 8) | (op_parity(regindx) << 27);
    return OP_OK;
}

int op_type4_dec(uint32_t packet, uint32_t *regindx, uint32_t *count)
{
    /* [V] :223-230, including the reader's wider index field. */
    uint32_t cnt, idx;
    if ((packet & 0xf0000000u) != OP_TYPE4) return OP_ERR_PARAM;
    cnt = packet & 0x7fu;
    idx = (packet >> 8) & 0x7ffffu;
    if (((packet >> 27) & 1u) != op_parity(idx)) return OP_ERR_PARAM;
    if (((packet >> 7) & 1u) != op_parity(cnt)) return OP_ERR_PARAM;
    if (regindx != NULL) *regindx = idx;
    if (count != NULL) *count = cnt;
    return OP_OK;
}

int op_type7_mem_enc(uint32_t opcode, uint32_t size, uint32_t num_mem, uint32_t *out)
{
    /* [V] :281-289: the address dwords are part of the counted payload. */
    if (size > 0x3fffu || num_mem > 0x3fffu - size) return OP_ERR_PARAM;
    return op_type7_enc(opcode, size + num_mem, out);
}

int op_register_offset(uint32_t reg, uint32_t *out)
{
    /* [V] :245-247: CP_REG shifts the register down by the decode-space base and pins
     * block 0x4. The macro applies no mask, so an offset outside 16 bits would land in the
     * block field and aim the write at a different part of the GPU; both directions are
     * refused here instead of being quietly reinterpreted. */
    if (out == NULL || reg < OP_GFX_DECODE_BASE || reg - OP_GFX_DECODE_BASE > 0xffffu)
        return OP_ERR_PARAM;
    *out = OP_GFX_DECODE_BLOCK | (reg - OP_GFX_DECODE_BASE);
    return OP_OK;
}

/* ---- stream builder ----------------------------------------------------------- */

void os_init(struct op_stream *os, uint32_t *buffer, unsigned capacity_dwords)
{
    if (os == NULL) return;
    os->words = buffer;
    os->capacity = capacity_dwords;
    os->used = 0;
    os->protected_mode = 0;
    os->window_open = 0;
    os->error = OP_OK;
}

static int os_room(struct op_stream *os, unsigned dwords)
{
    if (os->words == NULL) { os->error = OP_ERR_PARAM; return OP_ERR_PARAM; }
    if (os->used + dwords > os->capacity) { os->error = OP_ERR_NOSPACE; return OP_ERR_NOSPACE; }
    return OP_OK;
}

int os_packet(struct op_stream *os, uint32_t opcode, uint32_t count, const uint32_t *payload,
              unsigned n_payload)
{
    uint32_t header;
    int rc;

    if (os == NULL) return OP_ERR_PARAM;
    if (count != n_payload) return OP_ERR_PARAM;   /* the header must describe the payload */
    rc = op_type7_enc(opcode, count, &header);
    if (rc != OP_OK) return rc;
    if (os_room(os, 1u + n_payload) != OP_OK) return os->error;
    os->words[os->used++] = header;
    for (unsigned i = 0; i < n_payload; i++) os->words[os->used++] = payload[i];
    return OP_OK;
}

int os_gpuaddr(struct op_stream *os, uint64_t gpuaddr)
{
    /* [V] :308-320 - low word then high word, always two dwords on this generation. */
    if (os == NULL) return OP_ERR_PARAM;
    if (os->protected_mode) {
        os->error = OP_ERR_PARAM;      /* the CP cannot be told an address while protected */
        return os->error;
    }
    if (os_room(os, 2u) != OP_OK) return os->error;
    os->words[os->used++] = (uint32_t)gpuaddr;
    os->words[os->used++] = (uint32_t)(gpuaddr >> 32);
    return OP_OK;
}

int os_mem_packet(struct op_stream *os, uint32_t opcode, uint32_t size, uint64_t gpuaddr,
                  uint32_t trailing)
{
    uint32_t header;
    int rc = op_type7_mem_enc(opcode, size, 1u, &header);

    if (os == NULL || rc != OP_OK) return rc;
    if (os->protected_mode) { os->error = OP_ERR_PARAM; return os->error; }
    if (os_room(os, 4u) != OP_OK) return os->error;   /* header, two address words, control */
    /* [V] adreno_ringbuffer.c emits the header, the address pair and then the control word
     * in that order; the count already includes the pair. */
    os->words[os->used++] = header;
    os->words[os->used++] = (uint32_t)gpuaddr;
    os->words[os->used++] = (uint32_t)(gpuaddr >> 32);
    os->words[os->used++] = trailing;
    return OP_OK;
}

int os_protected_mode(struct op_stream *os, int on)
{
    /* [V] adreno_pm4types.h:375-382: one packet whose payload is the flag itself, and the
     * builder must track the state it declares, because every address packet afterwards is
     * only legal while protection is off. */
    uint32_t value = on ? 1u : 0u;
    int rc = os_packet(os, OP_CP_SET_PROTECTED_MODE, 1u, &value, 1u);

    if (rc != OP_OK) return rc;
    os->protected_mode = on ? 1 : 0;
    os->window_open = on ? 0 : 1;
    return OP_OK;
}

int os_wait_for_me(struct op_stream *os)
{
    /* [V] :344-354: on this generation it is a bare header, no trailing zero word. */
    return os_packet(os, OP_CP_WAIT_FOR_ME, 0u, NULL, 0u);
}

int os_wait_for_idle(struct op_stream *os)
{
    /* [V] :361-371 */
    return os_packet(os, OP_CP_WAIT_FOR_IDLE, 0u, NULL, 0u);
}

int os_nop_identifier(struct op_stream *os, uint32_t id)
{
    /* [V] :384-390 */
    return os_packet(os, OP_CP_NOP, 1u, &id, 1u);
}

int os_set_marker(struct op_stream *os, uint32_t marker)
{
    /* [V] adreno_a6xx.c:1255 - CP_SET_MARKER with one payload dword. */
    return os_packet(os, OP_CP_SET_MARKER, 1u, &marker, 1u);
}

int os_indirect_buffer(struct op_stream *os, uint64_t gpuaddr, uint32_t ctrl)
{
    /* [V] adreno_pm4types.h:292-300: size 2 plus one address dword counted. */
    return os_mem_packet(os, OP_CP_INDIRECT_BUFFER_PFE, 2u, gpuaddr, ctrl);
}

int os_context_switch_yield(struct op_stream *os, uint64_t ack_gpuaddr)
{
    uint32_t words[4];
    int rc;

    if (os == NULL) return OP_ERR_PARAM;
    if (os->protected_mode) { os->error = OP_ERR_PARAM; return os->error; }
    words[0] = (uint32_t)ack_gpuaddr;
    words[1] = (uint32_t)(ack_gpuaddr >> 32);
    words[2] = 0u;
    words[3] = 0u;
    /* [V] adreno_a6xx.c:1133-1137: the pair, then the "generate interrupt" word, then zero. */
    rc = os_packet(os, OP_CP_CONTEXT_SWITCH_YIELD, 4u, words, 4u);
    return rc;
}

int os_set_pseudo_register(struct op_stream *os, uint64_t amble, uint64_t secure_amble)
{
    uint32_t words[6];
    int rc;

    if (os == NULL) return OP_ERR_PARAM;
    if (os->protected_mode) { os->error = OP_ERR_PARAM; return os->error; }
    /* [V] adreno_a6xx.c:1120-1131, six words in this order: type, amble address, type,
     * secure amble address. The two selector words are 1 then 2, and the amble type used
     * for the KMD amble is CP_KMD_AMBLE_TYPE. */
    words[0] = OP_CP_KMD_AMBLE_TYPE;
    words[1] = (uint32_t)amble;
    words[2] = (uint32_t)(amble >> 32);
    words[3] = 2u;
    words[4] = (uint32_t)secure_amble;
    words[5] = (uint32_t)(secure_amble >> 32);
    rc = os_packet(os, OP_CP_SET_PSEUDO_REGISTER, 6u, words, 6u);
    return rc;
}

unsigned op_me_init_dwords_for(uint32_t mask)
{
    unsigned dwords = 1u;    /* the ordinal mask itself */

    /* [V] adreno_a6xx.c:1010-1040. Only these bits have an emitting branch in this driver;
     * DEFAULT_RESET_STATE, DRAWCALL_FILTER_RANGE and the spinlock-less register list do not. */
    if (mask & OP_INIT_MAX_CONTEXT) dwords += 1u;
    if (mask & OP_INIT_ERROR_DETECTION_CONTROL) dwords += 1u;
    if (mask & OP_INIT_HEADER_DUMP) dwords += 2u;
    if (mask & OP_INIT_UCODE_WORKAROUND_MASK) dwords += 1u;
    if (mask & OP_INIT_OPERATION_MODE_MASK) dwords += 1u;
    if (mask & OP_INIT_REGISTER_INIT_LIST_SPINLOCK) dwords += 3u;
    return dwords;
}

int os_me_init(struct op_stream *os, uint32_t mask, uint64_t reglist_gpuaddr)
{
    uint32_t header, words[OP_INIT_DWORDS];
    unsigned n = 0, start;
    int rc;

    if (os == NULL) return OP_ERR_PARAM;
    /* The declared payload is a constant, not the number of fields written
     * ([V] adreno_a6xx.c:1008 with A6XX_CP_INIT_DWORDS 12 from adreno_a6xx.h:190), and the
     * driver's buffer is zero-allocated, so any declared word it does not write reads as
     * zero. This builder fills the remainder the same way instead of shrinking the count. */
    rc = op_type7_enc(OP_CP_ME_INIT, OP_INIT_DWORDS - 1u, &header);
    if (rc != OP_OK) return rc;
    if (os_room(os, OP_INIT_DWORDS) != OP_OK) return os->error;

    words[n++] = mask;
    if (mask & OP_INIT_MAX_CONTEXT) words[n++] = 0x00000003u;
    if (mask & OP_INIT_ERROR_DETECTION_CONTROL) words[n++] = 0x20000000u;
    if (mask & OP_INIT_HEADER_DUMP) { words[n++] = 0u; words[n++] = 0u; }
    if (mask & OP_INIT_UCODE_WORKAROUND_MASK) words[n++] = 0u;
    if (mask & OP_INIT_OPERATION_MODE_MASK) words[n++] = 0x00000002u;
    if (mask & OP_INIT_REGISTER_INIT_LIST_SPINLOCK) {
        words[n++] = (uint32_t)reglist_gpuaddr;
        words[n++] = (uint32_t)(reglist_gpuaddr >> 32);
        words[n++] = 0u;
    }
    if (n > OP_INIT_DWORDS - 1u) return OP_ERR_PARAM;   /* the mask asks for more than declared */

    start = os->used;
    os->words[os->used++] = header;
    for (unsigned i = 0; i < n; i++) os->words[os->used++] = words[i];
    while (os->used - start < OP_INIT_DWORDS) os->words[os->used++] = 0u;
    return OP_OK;
}

int os_finish(struct op_stream *os, unsigned *dwords_out)
{
    /* The stream is judged on its own. os->error stays as the record of the first
     * operation the caller was refused, which is evidence, not a reason to declare a
     * well-formed stream unusable. */
    if (os == NULL) return OP_ERR_PARAM;
    if (os->window_open) {
        os->error = OP_ERR_UNBALANCED;
        return OP_ERR_UNBALANCED;
    }
    if (dwords_out != NULL) *dwords_out = os->used;
    return OP_OK;
}
