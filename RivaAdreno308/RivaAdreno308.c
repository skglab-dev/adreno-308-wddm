/*
 * Qualcomm Adreno 308 (MSM8917 / Xiaomi Redmi 5A) Stage 1B Bring-up Driver
 * - Powers on OXILI_GX GDSC + GCC OXILI clocks
 * - Uploads official Adreno A300/A308 PFP & PM4 microcode
 * - Allocates 32 KB non-cached GPU Ringbuffer + 4 KB Fence page
 * - Unhalts CP ME/PFP, submits CP_ME_INIT + CP_MEM_WRITE (0x308FECE1)
 * - Verifies GPU CP_RB_RPTR advance & GPU-written RAM fence!
 */

#include <ntddk.h>
#include <wdf.h>
#include "a300_ucode.h"

/* GCC OXILI offsets relative to 0x01859000 */
#define OXILI_GFX3D_CMD_RCGR        0x000
#define OXILI_GFX3D_CFG_RCGR        0x004
#define OXILI_GDSC_GX               0x01C
#define OXILI_GFX3D_CBCR            0x020
#define OXILI_GMEM_CBCR             0x024
#define OXILI_AHB_CBCR              0x028
#define OXILI_BIMC_GPU_CBCR         0x030
#define OXILI_BIMC_GFX_CBCR         0x034
#define OXILI_TIMER_CBCR            0x040
#define OXILI_AON_CBCR              0x04C

/* GCC APCS SMMU Vote Register (0x0184500C): BIT2=GFX_TCU, BIT3=GFX_TBU, BIT12=SMMU_CFG, BIT13=GTCU_AHB */
#define GCC_SMMU_VOTE_PAGE_PHYS     0x01845000ULL
#define GCC_SMMU_VOTE_OFFSET        0x00C
#define GCC_SMMU_GPU_VOTE_MASK      ((1U << 2) | (1U << 3) | (1U << 12) | (1U << 13))

/* Adreno A308 byte offsets relative to 0x01C00000 (DWORD index * 4) */
#define A3XX_RBBM_CLOCK_CTL         (0x010 * 4)
#define A3XX_RBBM_SW_RESET_CMD      (0x018 * 4)
#define A3XX_RBBM_AHB_CTL0          (0x020 * 4)
#define A3XX_RBBM_AHB_CTL1          (0x021 * 4)
#define A3XX_RBBM_RBBM_CTL          (0x022 * 4)
#define A3XX_RBBM_STATUS            (0x030 * 4)
#define A3XX_RBBM_SP_HYST_CNT       (0x012 * 4)
#define A3XX_RBBM_WAIT_IDLE_CLKS    (0x013 * 4)
#define A3XX_RBBM_GPU_BUSY_MASKED   (0x045 * 4)

#define A3XX_CP_RB_BASE             (0x1C0 * 4)
#define A3XX_CP_RB_CNTL             (0x1C1 * 4)
#define A3XX_CP_RB_RPTR             (0x1C4 * 4)
#define A3XX_CP_RB_WPTR             (0x1C5 * 4)
#define A3XX_CP_PFP_UCODE_ADDR      (0x1C9 * 4)
#define A3XX_CP_PFP_UCODE_DATA      (0x1CA * 4)
#define A3XX_CP_ME_CNTL             (0x1F6 * 4)
#define A3XX_CP_ME_RAM_WADDR        (0x1F8 * 4)
#define A3XX_CP_ME_RAM_DATA         (0x1FA * 4)
#define A3XX_CP_SCRATCH_REG0        (0x578 * 4)
#define A3XX_CP_SCRATCH_REG1_IDX    0x579U
#define A3XX_CP_SCRATCH_REG1        (0x579 * 4)

/* Adreno A308 VBIF registers (a306a_vbif from adreno_a3xx.c) */
#define A3XX_VBIF_OUT_RD_LIM_CONF0     (0x3034 * 4)
#define A3XX_VBIF_OUT_WR_LIM_CONF0     (0x3035 * 4)
#define A3XX_VBIF_ROUND_ROBIN_QOS_ARB  (0x3049 * 4)

/* PM4 Packet Helpers & Opcodes */
#define CP_TYPE0_PKT(reg, count)    ((0U << 30) | ((((count) - 1U) & 0x3FFFU) << 16) | ((reg) & 0x7FFFU))
#define CP_TYPE3_PKT(opcode, count) ((3U << 30) | ((((count) - 1U) & 0x3FFFU) << 16) | (((opcode) & 0xFFU) << 8))
#define CP_NOP                      0x10U
#define CP_WAIT_MEM_WRITES          0x12U
#define CP_WAIT_FOR_IDLE            0x26U
#define CP_MEM_WRITE                0x3DU
#define CP_EVENT_WRITE              0x46U
#define CP_ME_INIT                  0x48U
#define EV_CACHE_FLUSH_TS           0x04U

#define ADRENO_TEST_PATTERN         0xA3085A01U
#define ADRENO_GPU_SCRATCH_MAGIC    0x3085C0DEU
#define ADRENO_FENCE_MAGIC          0x308FECE1U
#define ADRENO_FLUSH_MAGIC          0x308CA5E1U
#define ADRENO_RB_SIZE_BYTES        32768U  /* 8192 DWORDs = 4096 QWORDs -> log2 = 12 */
#define ADRENO_RB_SIZE_LOG2_QW      12U

typedef struct _GPU_CONTEXT {
    PVOID            KgslBase;
    ULONG            KgslLen;
    PVOID            OxiliBase;
    ULONG            OxiliLen;
    PULONG           RbVa;
    PHYSICAL_ADDRESS RbPa;
    PULONG           FenceVa;
    PHYSICAL_ADDRESS FencePa;
    BOOLEAN          PoweredOn;
} GPU_CONTEXT, *PGPU_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(GPU_CONTEXT, GetGpuContext)

static VOID
WriteRegDword(
    _In_ WDFKEY Key,
    _In_ PCWSTR Name,
    _In_ ULONG  Value
    )
{
    UNICODE_STRING uName;
    RtlInitUnicodeString(&uName, Name);
    (VOID)WdfRegistryAssignULong(Key, &uName, Value);
}

static BOOLEAN
EnableCbcr(
    _In_ PUCHAR  OxiliBase,
    _In_ ULONG   Offset,
    _Out_ PULONG FinalVal
    )
{
    volatile ULONG *reg = (volatile ULONG *)(OxiliBase + Offset);
    ULONG val = READ_REGISTER_ULONG(reg);
    WRITE_REGISTER_ULONG(reg, val | 0x00000001U);

    for (ULONG i = 0; i < 5000; i++) {
        val = READ_REGISTER_ULONG(reg);
        if ((val & 0x80000000U) == 0U) {
            *FinalVal = val;
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    *FinalVal = READ_REGISTER_ULONG(reg);
    return FALSE;
}

static EVT_WDF_DEVICE_PREPARE_HARDWARE GpuEvtPrepareHardware;
static NTSTATUS
GpuEvtPrepareHardware(
    _In_ WDFDEVICE    Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    UNREFERENCED_PARAMETER(ResourcesRaw);
    PGPU_CONTEXT ctx = GetGpuContext(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);

    ctx->KgslBase  = NULL;
    ctx->OxiliBase = NULL;

    for (ULONG i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc != NULL && desc->Type == CmResourceTypeMemory) {
            ULONGLONG pa = (ULONGLONG)desc->u.Memory.Start.QuadPart;
            ULONG len = desc->u.Memory.Length;
            PVOID va = MmMapIoSpace(desc->u.Memory.Start, len, MmNonCached);
            if (va == NULL) {
                continue;
            }
            if (pa == 0x01C00000ULL) {
                ctx->KgslBase = va;
                ctx->KgslLen  = len;
            } else if (pa == 0x01859000ULL) {
                ctx->OxiliBase = va;
                ctx->OxiliLen  = len;
            } else {
                MmUnmapIoSpace(va, len);
            }
        }
    }

    WDFKEY regKey = NULL;
    (VOID)WdfDeviceOpenRegistryKey(
        Device,
        PLUGPLAY_REGKEY_DEVICE,
        KEY_WRITE,
        WDF_NO_OBJECT_ATTRIBUTES,
        &regKey);

    if (ctx->KgslBase == NULL || ctx->OxiliBase == NULL) {
        if (regKey != NULL) {
            WriteRegDword(regKey, L"Stage1Pass", 0);
            WriteRegDword(regKey, L"Stage1BPass", 0);
            WriteRegDword(regKey, L"FailReason", 1);
            WdfRegistryClose(regKey);
        }
        return STATUS_SUCCESS;
    }

    PUCHAR ox = (PUCHAR)ctx->OxiliBase;
    PUCHAR kg = (PUCHAR)ctx->KgslBase;

    /* 1. Configure GFX3D RCG to safe 19.2 MHz XO */
    WRITE_REGISTER_ULONG((volatile ULONG *)(ox + OXILI_GFX3D_CFG_RCGR), 0x00000000U);
    ULONG cmd = READ_REGISTER_ULONG((volatile ULONG *)(ox + OXILI_GFX3D_CMD_RCGR));
    WRITE_REGISTER_ULONG((volatile ULONG *)(ox + OXILI_GFX3D_CMD_RCGR), cmd | 0x00000001U);
    for (ULONG i = 0; i < 5000; i++) {
        if ((READ_REGISTER_ULONG((volatile ULONG *)(ox + OXILI_GFX3D_CMD_RCGR)) & 0x1U) == 0U) {
            break;
        }
        KeStallExecutionProcessor(1);
    }

    /* 2. Power on OXILI_GX GDSC */
    volatile ULONG *gdscReg = (volatile ULONG *)(ox + OXILI_GDSC_GX);
    ULONG gdscVal = READ_REGISTER_ULONG(gdscReg);
    WRITE_REGISTER_ULONG(gdscReg, gdscVal & ~0x00000001U);

    BOOLEAN gdscOn = FALSE;
    for (ULONG i = 0; i < 10000; i++) {
        gdscVal = READ_REGISTER_ULONG(gdscReg);
        if ((gdscVal & 0x80000000U) != 0U) {
            gdscOn = TRUE;
            break;
        }
        KeStallExecutionProcessor(2);
    }

    /* 3. Enable OXILI + BIMC_GFX + GPU SMMU (GTCU/GTBU) clocks */
    ULONG aonVal = 0, ahbVal = 0, bimcVal = 0, bimcGfxVal = 0, gfx3dVal = 0, gmemVal = 0, timerVal = 0;
    ULONG smmuVoteVal = 0;
    (VOID)EnableCbcr(ox, OXILI_AON_CBCR,      &aonVal);
    BOOLEAN ahbOk   = EnableCbcr(ox, OXILI_AHB_CBCR,      &ahbVal);
    (VOID)EnableCbcr(ox, OXILI_BIMC_GPU_CBCR, &bimcVal);
    (VOID)EnableCbcr(ox, OXILI_BIMC_GFX_CBCR, &bimcGfxVal);
    BOOLEAN gfx3dOk = EnableCbcr(ox, OXILI_GFX3D_CBCR,    &gfx3dVal);
    (VOID)EnableCbcr(ox, OXILI_GMEM_CBCR,     &gmemVal);
    (VOID)EnableCbcr(ox, OXILI_TIMER_CBCR,    &timerVal);

    /* Vote ON GPU SMMU clocks (GFX_TCU, GFX_TBU, SMMU_CFG, GTCU_AHB) so GPU DMA can read/write RAM */
    {
        PHYSICAL_ADDRESS paVote;
        paVote.QuadPart = GCC_SMMU_VOTE_PAGE_PHYS;
        PVOID vaVote = MmMapIoSpace(paVote, PAGE_SIZE, MmNonCached);
        if (vaVote != NULL) {
            volatile ULONG *voteReg = (volatile ULONG *)((PUCHAR)vaVote + GCC_SMMU_VOTE_OFFSET);
            ULONG v = READ_REGISTER_ULONG(voteReg);
            WRITE_REGISTER_ULONG(voteReg, v | GCC_SMMU_GPU_VOTE_MASK);
            KeStallExecutionProcessor(50);
            smmuVoteVal = READ_REGISTER_ULONG(voteReg);
            MmUnmapIoSpace(vaVote, PAGE_SIZE);
        }
    }

    ULONG rbbmStatus      = 0;
    ULONG scratchReadback = 0;
    ULONG cpMeCntlBefore  = 0;
    ULONG cpMeCntlAfter   = 0;
    ULONG rbWptr          = 0;
    ULONG rbRptr          = 0;
    ULONG gpuScratch1     = 0;
    ULONG fenceVal        = 0;
    ULONG cacheFlushVal   = 0;
    ULONG stage1Pass      = 0;
    ULONG stage1BPass     = 0;

    if (gdscOn && ahbOk && gfx3dOk) {
        KeStallExecutionProcessor(100);

        /* A308 RBBM init (skip VBIF 0xC000+ which requires gtcu/gtbu clocks) */
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_CLOCK_CTL),           0x00000000U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_GPU_BUSY_MASKED),     0xFFFFFFFFU);
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_SP_HYST_CNT),         0x00000010U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_WAIT_IDLE_CLKS),      0x00000010U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_AHB_CTL0),            0x00000001U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_AHB_CTL1),            0xA6FFFFFFU);
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_RBBM_CTL),            0x00030000U);

        cpMeCntlBefore = READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_CNTL));

        /* Stage 1A: Scratch register test + clear SCRATCH_REG1 */
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_SCRATCH_REG0), ADRENO_TEST_PATTERN);
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_SCRATCH_REG1), 0x00000000U);
        scratchReadback = READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_SCRATCH_REG0));
        if (scratchReadback == ADRENO_TEST_PATTERN) {
            stage1Pass = 1;
        }

        /* Stage 1B: Allocate 32 KB Ringbuffer + 4 KB Fence (non-cached, < 4 GB physical) */
        PHYSICAL_ADDRESS lowAddr, highAddr, boundary;
        lowAddr.QuadPart  = 0;
        highAddr.QuadPart = 0xFFFFFFFFULL;
        boundary.QuadPart = 0;

        ctx->RbVa = (PULONG)MmAllocateContiguousMemorySpecifyCache(
            ADRENO_RB_SIZE_BYTES, lowAddr, highAddr, boundary, MmNonCached);
        ctx->FenceVa = (PULONG)MmAllocateContiguousMemorySpecifyCache(
            PAGE_SIZE, lowAddr, highAddr, boundary, MmNonCached);

        if (ctx->RbVa != NULL && ctx->FenceVa != NULL) {
            RtlZeroMemory(ctx->RbVa, ADRENO_RB_SIZE_BYTES);
            RtlZeroMemory(ctx->FenceVa, PAGE_SIZE);
            ctx->RbPa    = MmGetPhysicalAddress(ctx->RbVa);
            ctx->FencePa = MmGetPhysicalAddress(ctx->FenceVa);

            /* Halt CP ME/PFP while configuring ringbuffer & uploading microcode */
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_CNTL), 0x50000000U);

            /* Configure ringbuffer base & size (disable RPTR shadow BIT27) */
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_CNTL),
                (ADRENO_RB_SIZE_LOG2_QW & 0x3FU) | (1U << 27));
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_BASE),
                ctx->RbPa.LowPart);
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_RPTR), 0U);
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_WPTR), 0U);

            /* Upload PFP microcode (skip index 0 version header) */
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_PFP_UCODE_ADDR), 0U);
            for (ULONG i = 1; i < gA300PfpUcode_COUNT; i++) {
                WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_PFP_UCODE_DATA), gA300PfpUcode[i]);
            }

            /* Upload PM4 ME microcode (skip index 0 version header) */
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_RAM_WADDR), 0U);
            for (ULONG i = 1; i < gA300Pm4Ucode_COUNT; i++) {
                WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_RAM_DATA), gA300Pm4Ucode[i]);
            }

            /* Build PM4 command stream in ringbuffer:
             * 1) CP_ME_INIT (17 dwords)
             * 2) CP_TYPE0_PKT -> write ADRENO_GPU_SCRATCH_MAGIC to CP_SCRATCH_REG1
             * 3) CP_MEM_WRITE -> write ADRENO_FENCE_MAGIC to FencePa[0]
             * 4) CP_EVENT_WRITE (CACHE_FLUSH_TS) -> write ADRENO_FLUSH_MAGIC to FencePa[1]
             * 5) CP_WAIT_MEM_WRITES + CP_WAIT_FOR_IDLE
             */
            ULONG idx = 0;
            ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_ME_INIT, 17);
            ctx->RbVa[idx++] = 0x000003F7U;
            ctx->RbVa[idx++] = 0x00000000U;
            ctx->RbVa[idx++] = 0x00000000U;
            ctx->RbVa[idx++] = 0x00000000U;
            ctx->RbVa[idx++] = 0x00000080U;
            ctx->RbVa[idx++] = 0x00000100U;
            ctx->RbVa[idx++] = 0x00000180U;
            ctx->RbVa[idx++] = 0x00006600U;
            ctx->RbVa[idx++] = 0x00000150U;
            ctx->RbVa[idx++] = 0x0000014EU;
            ctx->RbVa[idx++] = 0x00000154U;
            ctx->RbVa[idx++] = 0x00000001U;
            ctx->RbVa[idx++] = 0x00000000U;
            ctx->RbVa[idx++] = 0x00000000U;
            ctx->RbVa[idx++] = 0x00000000U;
            ctx->RbVa[idx++] = 0x00000000U;
            ctx->RbVa[idx++] = 0x00000000U;

            ctx->RbVa[idx++] = CP_TYPE0_PKT(A3XX_CP_SCRATCH_REG1_IDX, 1);
            ctx->RbVa[idx++] = ADRENO_GPU_SCRATCH_MAGIC;

            ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_MEM_WRITE, 2);
            ctx->RbVa[idx++] = ctx->FencePa.LowPart;
            ctx->RbVa[idx++] = ADRENO_FENCE_MAGIC;

            ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_EVENT_WRITE, 3);
            ctx->RbVa[idx++] = EV_CACHE_FLUSH_TS;
            ctx->RbVa[idx++] = ctx->FencePa.LowPart + 4U;
            ctx->RbVa[idx++] = ADRENO_FLUSH_MAGIC;

            ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_WAIT_MEM_WRITES, 1);
            ctx->RbVa[idx++] = 0x00000000U;

            ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_WAIT_FOR_IDLE, 1);
            ctx->RbVa[idx++] = 0x00000000U;

            KeMemoryBarrier();

            /* Unhalt CP ME & PFP and submit ringbuffer! */
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_CNTL), 0x00000000U);
            KeStallExecutionProcessor(50);

            rbWptr = idx;
            WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_WPTR), rbWptr);

            /* Poll up to 200ms for GPU to execute all packets */
            for (ULONG i = 0; i < 2000; i++) {
                rbRptr        = READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_RPTR));
                gpuScratch1   = READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_SCRATCH_REG1));
                fenceVal      = READ_REGISTER_ULONG((volatile ULONG *)&ctx->FenceVa[0]);
                cacheFlushVal = READ_REGISTER_ULONG((volatile ULONG *)&ctx->FenceVa[1]);
                if (rbRptr == rbWptr &&
                    gpuScratch1 == ADRENO_GPU_SCRATCH_MAGIC &&
                    (fenceVal == ADRENO_FENCE_MAGIC || cacheFlushVal == ADRENO_FLUSH_MAGIC)) {
                    stage1BPass = 1;
                    break;
                }
                KeStallExecutionProcessor(100);
            }

            cpMeCntlAfter = READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_CNTL));
        }

        rbbmStatus = READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_STATUS));
        ctx->PoweredOn = TRUE;
    }

    if (regKey != NULL) {
        WriteRegDword(regKey, L"GdscOn",          gdscOn ? 1U : 0U);
        WriteRegDword(regKey, L"GdscVal",         gdscVal);
        WriteRegDword(regKey, L"AhbCbcr",         ahbVal);
        WriteRegDword(regKey, L"BimcCbcr",        bimcVal);
        WriteRegDword(regKey, L"BimcGfxCbcr",     bimcGfxVal);
        WriteRegDword(regKey, L"SmmuVoteVal",     smmuVoteVal);
        WriteRegDword(regKey, L"Gfx3dCbcr",       gfx3dVal);
        WriteRegDword(regKey, L"RbbmStatus",      rbbmStatus);
        WriteRegDword(regKey, L"CpMeCntlBefore",  cpMeCntlBefore);
        WriteRegDword(regKey, L"CpMeCntlAfter",   cpMeCntlAfter);
        WriteRegDword(regKey, L"ScratchReadback", scratchReadback);
        WriteRegDword(regKey, L"GpuScratch1",     gpuScratch1);
        WriteRegDword(regKey, L"RbPa",            ctx->RbPa.LowPart);
        WriteRegDword(regKey, L"FencePa",         ctx->FencePa.LowPart);
        WriteRegDword(regKey, L"RbWptr",          rbWptr);
        WriteRegDword(regKey, L"RbRptr",          rbRptr);
        WriteRegDword(regKey, L"FenceVal",        fenceVal);
        WriteRegDword(regKey, L"CacheFlushVal",   cacheFlushVal);
        WriteRegDword(regKey, L"Stage1Pass",      stage1Pass);
        WriteRegDword(regKey, L"Stage1BPass",     stage1BPass);
        WdfRegistryClose(regKey);
    }

    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE GpuEvtReleaseHardware;
static NTSTATUS
GpuEvtReleaseHardware(
    _In_ WDFDEVICE    Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    PGPU_CONTEXT ctx = GetGpuContext(Device);

    if (ctx->KgslBase != NULL) {
        /* Halt CP before freeing ringbuffer DMA memory */
        if (ctx->PoweredOn) {
            WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->KgslBase + A3XX_CP_ME_CNTL), 0x50000000U);
        }
        MmUnmapIoSpace(ctx->KgslBase, ctx->KgslLen);
        ctx->KgslBase = NULL;
    }
    if (ctx->OxiliBase != NULL) {
        MmUnmapIoSpace(ctx->OxiliBase, ctx->OxiliLen);
        ctx->OxiliBase = NULL;
    }
    if (ctx->RbVa != NULL) {
        MmFreeContiguousMemory(ctx->RbVa);
        ctx->RbVa = NULL;
    }
    if (ctx->FenceVa != NULL) {
        MmFreeContiguousMemory(ctx->FenceVa);
        ctx->FenceVa = NULL;
    }
    return STATUS_SUCCESS;
}

static EVT_WDF_DRIVER_DEVICE_ADD GpuEvtDeviceAdd;
static NTSTATUS
GpuEvtDeviceAdd(
    _In_    WDFDRIVER       Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE device;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = GpuEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = GpuEvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, GPU_CONTEXT);
    return WdfDeviceCreate(&DeviceInit, &attrs, &device);
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, GpuEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
