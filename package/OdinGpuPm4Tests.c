/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for OdinGpuPm4.c. Every expected word is either derived from the encoding quoted in
 * the header, or written out as a literal taken from the vendor driver's own sequence.
 *   cc -std=c11 -Wall -Wextra -Werror -I . -o /tmp/pm4-tests OdinGpuPm4.c OdinGpuPm4Tests.c
 */
#include <stdio.h>
#include <string.h>

#include "OdinGpuPm4.h"

static int failures;

static void check(int condition, const char *what)
{
    if (!condition) { printf("FAIL: %s\n", what); failures++; }
}

static unsigned popcount(uint32_t v)
{
    unsigned n = 0;
    while (v) { n += v & 1u; v >>= 1; }
    return n;
}

static uint32_t hand_type4(uint32_t regindx19, uint32_t count)
{
    /* built the way the vendor's reader looks at it, wider than its own writer */
    return OP_TYPE4 | (count & 0x7fu) | (op_parity(count) << 7) |
           ((regindx19 & 0x7ffffu) << 8) | (op_parity(regindx19) << 27);
}

int main(void)
{
    uint32_t buf[64];
    struct op_stream os;
    uint32_t enc, opcode, count, regindx, op_register_result = 0;

    if (op_register_offset(0x2100u, &op_register_result) != OP_OK) op_register_result = 0;

    /* ---- 1. parity is the vendor's table, not a bit count --------------------------------- */
    for (unsigned nibble = 0; nibble < 16u; nibble++)
        check(op_parity(nibble << 12) == (1u - (popcount(nibble) & 1u)),
              "odd parity over a nibble");
    check(op_parity(0u) == 1u, "parity of zero is odd-parity one");
    check(op_parity(0xffffffffu) == 1u, "parity of all ones");
    for (unsigned v = 0; v < 0x400u; v += 7u)
        check(op_parity(v) == (1u - (popcount(v) & 1u)), "parity against a popcount oracle");

    /* ---- 2. type-7 roundtrip and refusals ------------------------------------------------ */
    check(op_type7_enc(0x48u, 11u, &enc) == OP_OK, "me_init header encodes");
    check(enc == (OP_TYPE7 | 11u | (op_parity(11u) << 15) | (0x48u << 16) |
                  (op_parity(0x48u) << 23)), "header field placement");
    check(op_type7_dec(enc, &opcode, &count) == OP_OK && opcode == 0x48u && count == 11u,
          "type-7 roundtrip");
    check(op_type7_dec(enc ^ (1u << 15), &opcode, &count) == OP_ERR_PARAM,
          "a flipped count parity bit is rejected");
    check(op_type7_dec(enc ^ (1u << 23), &opcode, &count) == OP_ERR_PARAM,
          "a flipped opcode parity bit is rejected");
    check(op_type7_dec(enc | (1u << 25), &opcode, &count) == OP_ERR_PARAM,
          "bits 27:24 must read zero");
    check(op_type7_enc(0x80u, 0u, &enc) == OP_ERR_PARAM, "an opcode above 7 bits refuses");
    check(op_type7_enc(0x48u, 0x4000u, &enc) == OP_ERR_PARAM, "a count above 14 bits refuses");
    for (unsigned op = 0; op < 0x80u; op += 5u) {
        for (unsigned cnt = 0; cnt < 0x4000u; cnt += 0x2ffu) {
            if (op_type7_enc(op, cnt, &enc) != OP_OK ||
                op_type7_dec(enc, &opcode, &count) != OP_OK ||
                opcode != op || count != cnt) {
                check(0, "every opcode and count roundtrips");
                op = 0x80u;
                break;
            }
        }
    }

    /* ---- 3. type-3 (legacy) is representable but not what this generation emits ---------- */
    check(op_type3_enc(0x13u, 2u, &enc) == OP_OK, "type-3 encodes");
    check((enc & 0x80feu) == 0u, "type-3 leaves the vendor's reserved mask clear");
    check(op_type3_dec(enc, &opcode, &count) == OP_OK && opcode == 0x13u && count == 2u,
          "type-3 roundtrip");
    check(op_type3_enc(0x13u, 0u, &enc) == OP_ERR_PARAM, "type-3 count is one-based");
    check(op_type3_enc(0x180u, 2u, &enc) == OP_ERR_PARAM, "bit 7 of a type-3 opcode is reserved");

    /* ---- 4. the type-4 asymmetry, refused rather than guessed ---------------------------- */
    check(op_register_offset(0x2000u, &regindx) == OP_OK && regindx == OP_GFX_DECODE_BLOCK,
          "the decode base maps to offset zero");
    check(op_register_offset(0x2100u, &regindx) == OP_OK &&
          regindx == (OP_GFX_DECODE_BLOCK | 0x100u), "an offset inside the block works");
    check(op_register_offset(0x1fffu, &regindx) == OP_ERR_PARAM, "below the base refuses");
    check(op_register_offset(0x2000u + 0x10000u, &regindx) == OP_ERR_PARAM,
          "an offset wider than 16 bits refuses instead of reaching the block field");
    check(op_type4_enc(0x10u, 1u, &enc) == OP_OK, "type-4 encodes an index without bit 18");
    check(op_type4_dec(enc, &regindx, &count) == OP_OK && count == 1u && regindx == 0x10u,
          "type-4 roundtrip");
    check(op_type4_enc(op_register_result, 1u, &enc) == OP_ERR_PARAM,
          "and refuses the driver's own CP_REG value, whose block number is bit 18");
    check(op_type4_enc(OP_GFX_DECODE_BLOCK | 0x10u, 0x80u, &enc) == OP_ERR_PARAM,
          "a type-4 count above 7 bits refuses");
    {
        uint32_t direct = (1u << 18) | 0x10u;
        check(op_type4_enc(direct, 1u, &enc) == OP_ERR_PARAM,
              "the encoder refuses bit 18 instead of dropping it");
        check(op_type4_dec(hand_type4(direct, 1u), &regindx, &count) == OP_OK &&
              (regindx & (1u << 18)) != 0u,
              "while the reader accepts a 19-bit index with bit 18 set: the two vendor macros "
              "disagree, so type-4 direct writes stay out of this port");
    }

    /* ---- 5. memory packets count the address they will emit ------------------------------ */
    check(op_type7_mem_enc(OP_CP_INDIRECT_BUFFER_PFE, 2u, 1u, &enc) == OP_OK, "ib header");
    check(op_type7_dec(enc, &opcode, &count) == OP_OK && count == 3u,
          "size + num_mem is the declared count");
    check(op_type7_mem_enc(OP_CP_INDIRECT_BUFFER_PFE, 0x3fffu, 1u, &enc) == OP_ERR_PARAM,
          "a memory packet that would overflow the count refuses");

    /* ---- 6. the builder's basics --------------------------------------------------------- */
    os_init(&os, buf, 8u);
    check(os_wait_for_me(&os) == OP_OK, "wait for me fits");
    check(os.used == 1u, "it is a bare header on this generation");
    if (op_type7_enc(OP_CP_WAIT_FOR_ME, 0u, &enc) != OP_OK) check(0, "re-encode");
    check(buf[0] == enc, "the emitted word is exactly the type-7 header for opcode 0x13");

    os_init(&os, buf, 3u);
    check(os_indirect_buffer(&os, 0x80000000ULL, 0x20000000u) == OP_ERR_NOSPACE,
          "a three-dword buffer cannot hold an indirect buffer's four words");
    check(os.used == 0u, "and the refusal consumed nothing");
    check(os.error == OP_ERR_NOSPACE, "the failure is kept");

    {
        static const uint32_t payload[2] = { 1u, 2u };
        os_init(&os, buf, 16u);
        check(os_packet(&os, OP_CP_EVENT_WRITE, 1u, payload, 2u) == OP_ERR_PARAM,
              "a header that lies about its payload size refuses");
        check(os.used == 0u, "without emitting anything");
        check(os_packet(&os, OP_CP_EVENT_WRITE, 2u, payload, 2u) == OP_OK, "and accepts the truth");
        check(os.used == 3u, "header plus two words");
    }

    /* ---- 7. protected mode is a state the builder tracks -------------------------------- */
    os_init(&os, buf, 32u);
    check(os_gpuaddr(&os, 0x1234abcdULL) == OP_OK, "an address is writable by default");
    check(buf[0] == 0x1234abcd && buf[1] == 0u, "low word first, then high");
    check(os_protected_mode(&os, 1) == OP_OK && os.protected_mode, "protection on");
    check(buf[2] == (OP_TYPE7 | 1u | (op_parity(1u) << 15) | (OP_CP_SET_PROTECTED_MODE << 16) |
                     (op_parity(OP_CP_SET_PROTECTED_MODE) << 23)),
          "protected-mode header, count 1");
    check(buf[3] == 1u, "and its payload is the flag");
    check(os_indirect_buffer(&os, 0x80000000ULL, 1u) == OP_ERR_PARAM,
          "address packets are refused while the CP is protected");
    check(os_finish(&os, &count) == OP_OK && count == 4u,
          "ending with the CP protected is a valid resting state");
    check(os.error == OP_ERR_PARAM, "while the refused address write stays on record");

    check(os_protected_mode(&os, 0) == OP_OK && os.window_open, "opening a window");
    check(os_set_marker(&os, 1u) == OP_OK, "a non-address packet is still allowed inside it");
    check(os_finish(&os, NULL) == OP_ERR_UNBALANCED, "but the window must be closed again");
    check(os_protected_mode(&os, 1) == OP_OK && os_finish(&os, &count) == OP_OK &&
          count == 10u, "and once it is, the stream is sound");

    /* ---- 8. CP_ME_INIT: declared twelve, written ten, padded to the declaration --------- */
    check(op_me_init_dwords_for(OP_INIT_VENDOR_MASK) == 10u,
          "the vendor mask selects ten payload words including the mask itself");
    os_init(&os, buf, OP_INIT_DWORDS - 1u);
    check(os_me_init(&os, OP_INIT_VENDOR_MASK, 0x8f000000ULL) == OP_ERR_NOSPACE,
          "and it needs all twelve dwords");
    os_init(&os, buf, 32u);
    check(os_me_init(&os, OP_INIT_VENDOR_MASK, 0x8f000000ULL) == OP_OK, "me_init emits");
    check(os.used == OP_INIT_DWORDS, "exactly twelve dwords");
    if (op_type7_enc(OP_CP_ME_INIT, OP_INIT_DWORDS - 1u, &enc) != OP_OK) check(0, "header");
    check(buf[0] == enc, "declaring eleven payload words");
    check(buf[1] == OP_INIT_VENDOR_MASK, "the ordinal mask comes first");
    check(buf[2] == 0x00000003u, "max context");
    check(buf[3] == 0x20000000u, "error detection control");
    check(buf[4] == 0u && buf[5] == 0u, "header dump address and size");
    check(buf[6] == 0u, "the ucode workaround mask");
    check(buf[7] == 0x00000002u, "the operation mode");
    check(buf[8] == 0x8f000000u && buf[9] == 0u && buf[10] == 0u,
          "the register list address as a low/high pair plus its control word");
    check(buf[11] == 0u, "the declared word the mask does not fill stays zero");
    check(os_me_init(&os, OP_INIT_MAX_CONTEXT | OP_INIT_DRAWCALL_FILTER_RANGE |
                          OP_INIT_REGISTER_INIT_LIST, 0u) == OP_OK,
          "a mask with fields the driver never emits still builds");
    check(buf[13] == (OP_INIT_MAX_CONTEXT | OP_INIT_DRAWCALL_FILTER_RANGE |
                      OP_INIT_REGISTER_INIT_LIST) && buf[14] == 0x00000003u && buf[15] == 0u,
          "and the untouched declared words read as zero rather than as stale data");

    /* ---- 9. the preemption packets, word for word -------------------------------------- */
    os_init(&os, buf, 32u);
    check(os_set_pseudo_register(&os, 0x1000ULL, 0x2000ULL) == OP_OK, "pseudo register");
    check(os.used == 7u, "header plus the six words the driver writes");
    if (op_type7_enc(OP_CP_SET_PSEUDO_REGISTER, 6u, &enc) != OP_OK) check(0, "re-encode");
    check(buf[0] == enc, "counted as six payload words");
    check(buf[1] == OP_CP_KMD_AMBLE_TYPE && buf[2] == 0x1000u && buf[3] == 0u &&
          buf[4] == 2u && buf[5] == 0x2000u && buf[6] == 0u,
          "KMD amble type, its address pair, then the secure amble");
    os_init(&os, buf, 32u);
    check(os_context_switch_yield(&os, 0x300000001ULL) == OP_OK, "yield");
    check(buf[0] == (OP_TYPE7 | 4u | (op_parity(4u) << 15) |
                     (OP_CP_CONTEXT_SWITCH_YIELD << 16) |
                     (op_parity(OP_CP_CONTEXT_SWITCH_YIELD) << 23)) &&
          buf[1] == 0x00000001u && buf[2] == 3u   /* the address is a low/high pair */ && buf[3] == 0u && buf[4] == 0u,
          "ack address pair (low then high) then the two reserved words");
    os_init(&os, buf, 32u);
    check(os_set_marker(&os, 1u) == OP_OK && os.used == 2u, "set marker is two dwords");
    check(os_wait_for_idle(&os) == OP_OK && os.used == 3u, "wait for idle is one");
    check(os_nop_identifier(&os, 0xabcdefu) == OP_OK && buf[4] == 0xabcdefu,
          "nop identifier: header then the id");

    /* ---- 10. a composed stream keeps its invariants ------------------------------------- */
    os_init(&os, buf, 64u);
    check(os_protected_mode(&os, 0) == OP_OK &&
          os_set_pseudo_register(&os, 0x1000ULL, 0x2000ULL) == OP_OK &&
          os_indirect_buffer(&os, 0x9c000000ULL, 0x2000001fu) == OP_OK &&
          os_protected_mode(&os, 1) == OP_OK &&
          os_wait_for_me(&os) == OP_OK &&
          os_protected_mode(&os, 1) == OP_OK &&
          os_finish(&os, &count) == OP_OK, "a short preemption tail builds");
    check(count == 2u + 7u + 4u + 2u + 1u + 2u, "and the dword count is what the packets declare");
    check(buf[10] == 0x9c000000u && buf[11] == 0u, "the indirect buffer address is still a pair");
    check(buf[12] == 0x2000001fu, "with its control word last");
    check(buf[15] == (OP_TYPE7 | (op_parity(0u) << 15) | (OP_CP_WAIT_FOR_ME << 16) |
                      (op_parity(OP_CP_WAIT_FOR_ME) << 23)),
          "and the tail sits after the window is closed");

    if (failures) { printf("gpu-pm4: %d checks failed\n", failures); return 1; }
    printf("gpu-pm4: all checks passed\n");
    return 0;
}
