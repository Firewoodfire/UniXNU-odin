/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350) storage board facts: the windows, interrupt, stream id and geometry the UFS
 * transport needs, and the gates that stop the transport from running on values this port has
 * not obtained from the device.
 *
 * The reference implementation is UniXNU/ShengUfs @ e2b32cc429e8cf1501161c1d8c517f8994ceb9b2,
 * whose GccUfs.h is an SM8550 transcription. Comparing the two is the whole porting question for
 * this subsystem, so the divergences are listed here explicitly rather than left to be discovered:
 *
 *   controller window    SM8550 0x01d84000/0x3000 = SM8350 0x01d84000/0x3000   identical IP window
 *   UFS PHY window       SM8550 0x01d80000/0x2000  vs SM8350 0x01d87000/0xe10   DIFFERENT
 *   apps SMMU stream     SM8550 0x60               vs SM8350 0xE0               DIFFERENT
 *   SMMU compatible      SM8550 arm,mmu-500        vs SM8350 qcom,qsmmu-v500    DIFFERENT
 *   GCC PHY branches     SM8550 0x77018 AXI / 0x77024 AHB / 0x77068 unipro ...
 *                        SM8350 0x77010 AXI / 0x77018 AHB / 0x7705c unipro ...  DIFFERENT, and
 *                        an offset that is valid on one generation is *not* transferable: 0x77018
 *                        means AXI on SM8550 and AHB on SM8350. Odin's values live in
 *                        OdinClocks.h (OG_UFS_PHY_*) with their own citations.
 *   power domain GDSC    SM8550 0x77004           = SM8350 0x77004              identical
 *
 * Marks: [V] verified against a complete file read of Inkypen79/kernel_xiaomi_odin @
 * a8182d2e0fe29a8fbd78fae66a6b1818a5df205f, or of the pinned ShengUfs revision quoted above.
 * [R] reported from that tree but not reproduced here. [!] REQUIRED: must be measured on the
 * device before this area can advance; the value below is a placeholder and the gate refuses.
 */
#ifndef ODIN_UFS_BOARD_H
#define ODIN_UFS_BOARD_H

#include <stdint.h>

/* ---- controller and its windows -------------------------------------------------- */
#define UB_HOST_BASE 0x01d84000ULL   /* [V] lahaina.dtsi:3038-3059 ufshc@1d84000, ufs_mem */
#define UB_HOST_SIZE 0x00003000ULL   /* [V] same */
#define UB_ICE_BASE 0x01d88000ULL    /* [V] ufs_ice, inline crypto engine */
#define UB_ICE_SIZE 0x00008000ULL    /* [V] same */
#define UB_HWKM_BASE 0x01d90000ULL   /* [V] ufs_ice_hwkm, key management */
#define UB_HWKM_SIZE 0x00009000ULL   /* [V] same */
#define UB_HOST_IRQ 265u             /* [V] lahaina.dtsi interrupts = <0 265 4> (GIC_SPI 265, level high) */
#define UB_LANES 2u                  /* [V] clocks = <... > two lanes per direction */

/* ---- PHY ------------------------------------------------------------------------- */
#define UB_PHY_BASE 0x01d87000ULL    /* [V] lahaina.dtsi:3024-3031 phy@1d87000 */
#define UB_PHY_SIZE 0x00000e10ULL    /* [V] same; compatible from xiaomi-sm8350-common.dtsi:108-118 */
#define UB_PHY_COMPAT "qcom,ufs-phy-qmp-v4-lahaina" /* [V] same */

/* ---- translation ----------------------------------------------------------------- */
#define UB_STREAM 0xE0u              /* [V] lahaina.dtsi:3145 iommus = <&apps_smmu 0xE0 0x0> */
#define UB_STREAM_MASK 0x00u         /* [V] same second cell: no mask bits, exact match */
#define UB_APPS_SMMU_BASE 0x15000000ULL /* [V] msm-arm-smmu-lahaina.dtsi:76-78 (also in OdinTouchBoard.h) */
#define UB_APPS_SMMU_SIZE 0x00100000ULL /* [V] same */
#define UB_SMMU_TBU_RANGE 0x400u     /* [V] :227-342, ten TBU children, qcom,stream-id-range blocks of 0x400 */

/* ---- what the transport reads from the host window (UFSHCI offsets) ---------------
 * Transcribed from ShengUfs NativeUfs.cpp at the pinned revision; the offsets are controller
 * architecture, not SoC, so they carry over unchanged. The driver names are quoted because the
 * port must not confuse the two similarly named doorbell registers. */
#define UB_R_CAP 0x00u               /* [V] host capabilities */
#define UB_R_VER 0x08u               /* [V] HCI version */
#define UB_R_IS  0x20u               /* [V] interrupt status; write 1 to clear, 0xffffffff clears all */
#define UB_R_IE  0x24u               /* [V] interrupt enable; the driver keeps completion polled */
#define UB_R_HCS 0x30u               /* [V] host status, bit1 = request list ready */
#define UB_R_HCS2 0x34u              /* [V] second host status word */
#define UB_R_UIC 0x38u               /* [V] five consecutive UIC adapter registers, 0x38..0x48 */
#define UB_R_UTRLBA 0x50u            /* [V] request list base, low 32 */
#define UB_R_UTRLBAU 0x54u           /* [V] request list base, high 32 */
#define UB_R_DB 0x58u                /* [V] doorbell bitmap; nonzero means the controller owns a slot */
#define UB_R_RSR 0x60u               /* [V] request list run/stop */
#define UB_R_HCS3 0x78u              /* [V] read alongside the doorbell to prove no request is outstanding */
#define UB_HCS_LIST_READY 0x2u       /* [V] waitSet(hc, 0x30, 0x2, ...) in the adoption path */
#define UB_FATAL_STATUS 0x71880u     /* [V] TransferPoll.h kUfsFatalStatus */

/* ---- DMA transport layout --------------------------------------------------------
 * [V] ShengUfs RootTransportLayout.h: the request list slot is 4 KiB, the command UPIU follows at
 * 4096 with its response at +512 and the PRDT at +1024, and data starts at 8192. The whole buffer
 * is 8192 + 131072 = 139264 bytes, which is why the adoption path takes 16 KiB and reads in
 * 32-block chunks: 131072 / 4096. */
#define UB_UCD_OFFSET 4096u          /* [V] kUcdOffset */
#define UB_RSP_OFFSET 512u           /* [V] kRspOffset */
#define UB_PRDT_OFFSET 1024u         /* [V] kPrdtOffset */
#define UB_DATA_OFFSET 8192u         /* [V] kDataOffset */
#define UB_DATA_MAX 131072u          /* [V] kDataMax */
#define UB_DMA_BYTES (UB_DATA_OFFSET + UB_DATA_MAX) /* [V] kDmaBytes */
#define UB_MAX_BLOCKS (UB_DATA_MAX / 4096u)          /* [V] 32 blocks per command */

/* ---- geometry ------------------------------------------------------------------- */
/* [!] REQUIRED, not guessed. The reference driver derives these from the GPT on the device, so
 * the ported code must do the same: OdinUfsTransport.c parses the primary GPT of LUN 0 and finds
 * the "userdata" partition instead of trusting a recorded pair of numbers. The constants below
 * are only what the caller seeds before it can read, and 0 means "not obtained". */
#define UB_LBA_BYTES 4096u           /* [V] logical block size used by every READ(10)/WRITE(10) path */
#define UB_USERDATA_FIRST 0ULL       /* [!] 0 = unknown; read from the device's GPT */
#define UB_USERDATA_LAST 0ULL        /* [!] 0 = unknown; read from the device's GPT */
/* [!] REQUIRED: the root volume's UUID, from the selected volume on this device. */
#define UB_ROOT_VOLUME_UUID ""       /* [!] empty = not obtained */

/* The three regions the transport is allowed to touch are decided by the manifest inside the
 * userdata partition, so the only honest question here is whether the windows have been opened. */
static inline int ub_windows_open(unsigned store_blocks, unsigned log_blocks)
{
    return store_blocks && log_blocks;
}

/* Everything the transport needs to even map the controller. */
static inline int ub_transport_ready(void)
{
    return UB_HOST_BASE && UB_HOST_SIZE >= 0x1000u && UB_UCD_OFFSET == 4096u &&
           UB_DATA_OFFSET == 8192u && UB_DMA_BYTES > UB_DATA_OFFSET;
}

/* Whether this board's geometry is known. Until the GPT has been parsed on the device, the root
 * publication step must refuse rather than assume sheng's first_lba = 3094592. */
static inline int ub_geometry_ready(uint64_t userdata_first, uint64_t userdata_last)
{
    return userdata_first != 0 || userdata_last != 0;
}

/* The stream falls inside one TBU's range; the driver must address the TCU that owns it. */
static inline unsigned ub_tbu_index(uint32_t stream) { return stream / UB_SMMU_TBU_RANGE; }

#endif /* ODIN_UFS_BOARD_H */
