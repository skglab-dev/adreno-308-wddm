/*
 * Qualcomm Adreno 308 (MSM8917 / Xiaomi Redmi 5A) Open-Source WDDM Display-Only Driver (KMDOD)
 * - Registers under Display adapters via dxgkrnl (DxgkInitializeDisplayOnlyDriver)
 * - Drives UEFI 720x1280 BGRA framebuffer (WriteCombined) via DxgkDdiPresentDisplayOnly
 * - Exposes native Windows 11 Brightness Slider (DXGK_BRIGHTNESS_INTERFACE_2) via PM8937 PWM
 */

#include <ntddk.h>
#include <initguid.h>
#include <dispmprt.h>
#include <d3dkmddi.h>
#include <d3dkmdt.h>
#include <ntddvdeo.h>
#include "a300_ucode.h"

#define WDDM_POOL_TAG           '803A'
#define DEFAULT_FB_PHYS         0x90000000ULL
#define DEFAULT_FB_WIDTH        720U
#define DEFAULT_FB_HEIGHT       1280U
#define DEFAULT_FB_PITCH        (DEFAULT_FB_WIDTH * 4U)
#define CHILD_UID_INTERNAL_LCD  0x00000000U

/* PM8937 SPMI PWM / WLED Backlight */
#define SPMI_CORE_PHYS          0x0200F000ULL
#define SPMI_CHNLS_PHYS         0x02400000ULL
#define SPMI_OBS_PHYS           0x02C00000ULL
#define SPMI_CHNL_TABLE_OFF     0x800U
#define SPMI_CHNL_STRIDE        0x8000U
#define SPMI_MAX_CHANNELS       256U
#define SPMI_REG_CMD            0x00U
#define SPMI_REG_STATUS         0x08U
#define SPMI_REG_WDATA0         0x10U
#define SPMI_REG_RDATA0         0x18U
#define SPMI_CMD_EXT_WRITEL     0x00U
#define SPMI_CMD_EXT_READL      0x01U
#define PM8937_PWM_PPID         0x1BCU
#define PM8937_PWM_SIZE_CLK     0x41U
#define PM8937_PWM_VAL_LSB      0x44U
#define PM8937_PWM_VAL_MSB      0x45U
#define PM8937_PWM_ENABLE_CTL   0x46U
#define PM8937_PWM_SYNC         0x47U
#define PMI_WLED_SINK_PPID_A    0x3D9U
#define PMI_WLED_SINK_PPID_B    0x1D9U
#define WLED_SINK_SYNC_REG      0x47U
#define WLED_SINK_BRIGHT_LSB(n) ((UCHAR)(0x57U + ((n) * 0x10U)))
#define WLED_SINK_BRIGHT_MSB(n) ((UCHAR)(0x58U + ((n) * 0x10U)))

/* Adreno 308 (MSM8917) 3D Hardware Bring-up Registers */
#define KGSL_3D0_PHYS           0x01C00000ULL
#define KGSL_3D0_SIZE           0x10000U
#define OXILI_GCC_PHYS          0x01859000ULL
#define OXILI_GCC_SIZE          0x1000U
#define GCC_SMMU_VOTE_PAGE_PHYS 0x01845000ULL
#define GCC_SMMU_VOTE_OFFSET    0x00CU
#define GCC_SMMU_GPU_VOTE_MASK  ((1U << 2) | (1U << 3) | (1U << 12) | (1U << 13))

#define OXILI_GFX3D_CMD_RCGR    0x000U
#define OXILI_GFX3D_CFG_RCGR    0x004U
#define OXILI_GDSC_GX           0x01CU
#define OXILI_GFX3D_CBCR        0x020U
#define OXILI_GMEM_CBCR         0x024U
#define OXILI_AHB_CBCR          0x028U
#define OXILI_BIMC_GPU_CBCR     0x030U
#define OXILI_BIMC_GFX_CBCR     0x034U
#define OXILI_TIMER_CBCR        0x040U
#define OXILI_AON_CBCR          0x04CU

#define A3XX_RBBM_CLOCK_CTL       (0x010U * 4U)
#define A3XX_RBBM_SP_HYST_CNT     (0x012U * 4U)
#define A3XX_RBBM_WAIT_IDLE_CLKS  (0x013U * 4U)
#define A3XX_RBBM_AHB_CTL0        (0x020U * 4U)
#define A3XX_RBBM_AHB_CTL1        (0x021U * 4U)
#define A3XX_RBBM_RBBM_CTL        (0x022U * 4U)
#define A3XX_RBBM_STATUS          (0x030U * 4U)
#define A3XX_RBBM_GPU_BUSY_MASKED (0x045U * 4U)
#define A3XX_RBBM_INT_0_STATUS    (0x064U * 4U)

#define A3XX_CP_RB_BASE           (0x1C0U * 4U)
#define A3XX_CP_RB_CNTL           (0x1C1U * 4U)
#define A3XX_CP_RB_RPTR           (0x1C4U * 4U)
#define A3XX_CP_RB_WPTR           (0x1C5U * 4U)
#define A3XX_CP_PFP_UCODE_ADDR    (0x1C9U * 4U)
#define A3XX_CP_PFP_UCODE_DATA    (0x1CAU * 4U)
#define A3XX_CP_ME_CNTL           (0x1F6U * 4U)
#define A3XX_CP_ME_STATUS         (0x1F7U * 4U)
#define A3XX_CP_ME_RAM_WADDR      (0x1F8U * 4U)
#define A3XX_CP_ME_RAM_DATA       (0x1FAU * 4U)
#define A3XX_CP_SCRATCH_REG0      (0x578U * 4U)
#define A3XX_CP_SCRATCH_REG1_IDX  0x579U
#define A3XX_CP_SCRATCH_REG1      (0x579U * 4U)

#define CP_TYPE0_PKT(reg, count)    ((0U << 30) | ((((count) - 1U) & 0x3FFFU) << 16) | ((reg) & 0x7FFFU))
#define CP_TYPE3_PKT(opcode, count) ((3U << 30) | ((((count) - 1U) & 0x3FFFU) << 16) | (((opcode) & 0xFFU) << 8))
#define CP_WAIT_MEM_WRITES          0x12U
#define CP_WAIT_FOR_IDLE            0x26U
#define CP_MEM_WRITE                0x3DU
#define CP_EVENT_WRITE              0x46U
#define CP_ME_INIT                  0x48U
#define EV_CACHE_FLUSH_TS           0x04U
#define ADRENO_RB_SIZE_BYTES        32768U
#define ADRENO_RB_SIZE_LOG2_QW      12U
#define ADRENO_GPU_SCRATCH_MAGIC    0x3085C0DEU
#define ADRENO_FENCE_MAGIC          0x308FECE1U
#define ADRENO_FLUSH_MAGIC          0x308CA5E1U

typedef struct _RIVA_WDDM_CTX {
    PDEVICE_OBJECT              PhysicalDeviceObject;
    HANDLE                      DeviceHandle;
    DXGKRNL_INTERFACE           DxgkInterface;
    DXGK_DISPLAY_INFORMATION    DisplayInfo;
    ULONG                       ChildUid;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation;

    PUCHAR                      FbVa;
    SIZE_T                      FbSize;
    BOOLEAN                     SourceVisible;
    BOOLEAN                     Started;

    /* Native Brightness (PM8937 PWM + optional WLED via SPMI) */
    PVOID                       SpmiChnlVa;
    PVOID                       SpmiObsVa;
    PVOID                       WledChnlVa;
    ULONG                       PwmMaxVal;
    UCHAR                       BrightnessPct;

    /* Adreno 308 3D Bring-up Resources */
    PVOID                       KgslVa;
    PVOID                       OxiliVa;
    PULONG                      RbVa;
    PHYSICAL_ADDRESS            RbPa;
    PULONG                      FenceVa;
    PHYSICAL_ADDRESS            FencePa;
} RIVA_WDDM_CTX, *PRIVA_WDDM_CTX;

static VOID
WriteDiagDword(
    _In_ PCWSTR Name,
    _In_ ULONG  Value
    )
{
    if (KeGetCurrentIrql() > PASSIVE_LEVEL) return;
    UNICODE_STRING keyPath;
    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\RivaAdrenoWddm\\Parameters");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE hKey = NULL;
    ULONG disp = 0;
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_WRITE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp))) {
        UNICODE_STRING valName;
        RtlInitUnicodeString(&valName, Name);
        ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
        ZwClose(hKey);
    }
}

/* -------------------------------------------------------------------------
 * PM8937 PWM Native Backlight Helpers
 * ------------------------------------------------------------------------- */

static BOOLEAN
SpmiReadReg(
    _In_  PVOID  ChBase,
    _In_  UCHAR  Reg,
    _Out_ PUCHAR OutVal
    )
{
    if (ChBase == NULL) return FALSE;
    ULONG cmd = (SPMI_CMD_EXT_READL << 27) | ((ULONG)Reg << 4);
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ChBase + SPMI_REG_CMD), cmd);
    for (ULONG i = 0; i < 500; i++) {
        ULONG st = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ChBase + SPMI_REG_STATUS));
        if (st & 0x01U) {
            if (st & 0x0EU) return FALSE;
            *OutVal = (UCHAR)(READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ChBase + SPMI_REG_RDATA0)) & 0xFFU);
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static BOOLEAN
SpmiWriteReg(
    _In_ PVOID ChBase,
    _In_ UCHAR Reg,
    _In_ UCHAR Val
    )
{
    if (ChBase == NULL) return FALSE;
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ChBase + SPMI_REG_WDATA0), (ULONG)Val);
    ULONG cmd = (SPMI_CMD_EXT_WRITEL << 27) | ((ULONG)Reg << 4);
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ChBase + SPMI_REG_CMD), cmd);
    for (ULONG i = 0; i < 500; i++) {
        ULONG st = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ChBase + SPMI_REG_STATUS));
        if (st & 0x01U) {
            return ((st & 0x0EU) == 0U);
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static VOID
InitPwmBacklight(
    _Inout_ PRIVA_WDDM_CTX Ctx
    )
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = SPMI_CORE_PHYS;
    PVOID coreVa = MmMapIoSpace(pa, 0x2000, MmNonCached);
    if (coreVa == NULL) {
        WriteDiagDword(L"DiagPwmCh", 0xFFFF0001U);
        return;
    }

    LONG pwmCh = -1;
    LONG wledCh = -1;
    for (ULONG ch = 0; ch < SPMI_MAX_CHANNELS; ch++) {
        ULONG val = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)coreVa + SPMI_CHNL_TABLE_OFF + 4 * ch));
        ULONG ppid = (val >> 8) & 0xFFFU;
        if (ppid == PM8937_PWM_PPID && pwmCh < 0) {
            pwmCh = (LONG)ch;
        } else if ((ppid == PMI_WLED_SINK_PPID_A || ppid == PMI_WLED_SINK_PPID_B) && wledCh < 0) {
            wledCh = (LONG)ch;
        }
    }
    MmUnmapIoSpace(coreVa, 0x2000);

    WriteDiagDword(L"DiagPwmCh", (ULONG)pwmCh);
    WriteDiagDword(L"DiagWledCh", (ULONG)wledCh);

    if (wledCh >= 0) {
        pa.QuadPart = SPMI_CHNLS_PHYS + ((ULONGLONG)wledCh * SPMI_CHNL_STRIDE);
        Ctx->WledChnlVa = MmMapIoSpace(pa, PAGE_SIZE, MmNonCached);
    }

    Ctx->PwmMaxVal = 511U;
    Ctx->BrightnessPct = 70U;

    if (pwmCh >= 0) {
        pa.QuadPart = SPMI_CHNLS_PHYS + ((ULONGLONG)pwmCh * SPMI_CHNL_STRIDE);
        Ctx->SpmiChnlVa = MmMapIoSpace(pa, PAGE_SIZE, MmNonCached);

        pa.QuadPart = SPMI_OBS_PHYS + ((ULONGLONG)pwmCh * SPMI_CHNL_STRIDE);
        Ctx->SpmiObsVa = MmMapIoSpace(pa, PAGE_SIZE, MmNonCached);

        if (Ctx->SpmiObsVa != NULL) {
            UCHAR sizeClk = 0, enCtl = 0, lsb = 0, msb = 0;
            if (SpmiReadReg(Ctx->SpmiObsVa, PM8937_PWM_SIZE_CLK, &sizeClk)) {
                Ctx->PwmMaxVal = ((sizeClk & 0x04U) != 0U) ? 511U : 63U;
                WriteDiagDword(L"DiagPwmSizeClk", sizeClk);
            }
            if (SpmiReadReg(Ctx->SpmiObsVa, PM8937_PWM_ENABLE_CTL, &enCtl)) {
                WriteDiagDword(L"DiagPwmEn", enCtl);
            }
            if (SpmiReadReg(Ctx->SpmiObsVa, PM8937_PWM_VAL_LSB, &lsb) &&
                SpmiReadReg(Ctx->SpmiObsVa, PM8937_PWM_VAL_MSB, &msb)) {
                ULONG raw = (ULONG)lsb | (((ULONG)(msb & 0x01U)) << 8);
                ULONG pct = (raw * 100U + (Ctx->PwmMaxVal / 2U)) / Ctx->PwmMaxVal;
                if (pct > 100U) pct = 100U;
                Ctx->BrightnessPct = (UCHAR)pct;
            }
        }
    }
}

static VOID
ApplyPwmBrightness(
    _Inout_ PRIVA_WDDM_CTX Ctx,
    _In_    UCHAR          Pct
    )
{
    if (Pct > 100U) Pct = 100U;
    Ctx->BrightnessPct = Pct;
    WriteDiagDword(L"DiagBrightPct", Pct);

    /* Keep minimum visible level (>= 5% raw when Pct > 0) so screen never goes pitch black */
    ULONG effPct = (Pct > 0U && Pct < 5U) ? 5U : (ULONG)Pct;

    if (Ctx->SpmiChnlVa != NULL) {
        ULONG raw = (effPct * Ctx->PwmMaxVal) / 100U;
        if (Pct > 0U && raw < 2U) raw = 2U;

        BOOLEAN ok1 = SpmiWriteReg(Ctx->SpmiChnlVa, PM8937_PWM_VAL_LSB, (UCHAR)(raw & 0xFFU));
        BOOLEAN ok2 = SpmiWriteReg(Ctx->SpmiChnlVa, PM8937_PWM_VAL_MSB, (UCHAR)((raw >> 8) & 0x01U));
        BOOLEAN ok3 = SpmiWriteReg(Ctx->SpmiChnlVa, PM8937_PWM_ENABLE_CTL, (Pct > 0U) ? 0x80U : 0x00U);
        BOOLEAN ok4 = SpmiWriteReg(Ctx->SpmiChnlVa, PM8937_PWM_SYNC, 0x01U);
        WriteDiagDword(L"DiagPwmWriteOk", (ok1 ? 1U : 0U) | (ok2 ? 2U : 0U) | (ok3 ? 4U : 0U) | (ok4 ? 8U : 0U));
    }

    if (Ctx->WledChnlVa != NULL) {
        ULONG wraw = (Pct == 0U) ? 0U : ((effPct * 4095U) / 100U);
        if (Pct > 0U && wraw < 32U) wraw = 32U;
        UCHAR lsb = (UCHAR)(wraw & 0xFFU);
        UCHAR msb = (UCHAR)((wraw >> 8) & 0x0FU);
        for (ULONG s = 0; s < 4U; s++) {
            (VOID)SpmiWriteReg(Ctx->WledChnlVa, WLED_SINK_BRIGHT_LSB(s), lsb);
            (VOID)SpmiWriteReg(Ctx->WledChnlVa, WLED_SINK_BRIGHT_MSB(s), msb);
        }
        BOOLEAN wSync1 = SpmiWriteReg(Ctx->WledChnlVa, WLED_SINK_SYNC_REG, 0x0FU);
        BOOLEAN wSync2 = SpmiWriteReg(Ctx->WledChnlVa, WLED_SINK_SYNC_REG, 0x00U);
        WriteDiagDword(L"DiagWledWriteOk", (wSync1 ? 1U : 0U) | (wSync2 ? 2U : 0U));
    }
}

/* -------------------------------------------------------------------------
 * Adreno 308 3D Hardware Bring-up (Stage 1B: Clocks, Microcode, PM4 ME/Fence)
 * ------------------------------------------------------------------------- */

static BOOLEAN
EnableOxiliCbcr(
    _In_  PUCHAR OxBase,
    _In_  ULONG  Offset,
    _Out_ PULONG FinalVal
    )
{
    volatile ULONG *reg = (volatile ULONG *)(OxBase + Offset);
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

static VOID
InitAdreno308Hardware(
    _Inout_ PRIVA_WDDM_CTX Ctx
    )
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = KGSL_3D0_PHYS;
    Ctx->KgslVa = MmMapIoSpace(pa, KGSL_3D0_SIZE, MmNonCached);
    pa.QuadPart = OXILI_GCC_PHYS;
    Ctx->OxiliVa = MmMapIoSpace(pa, OXILI_GCC_SIZE, MmNonCached);

    if (Ctx->KgslVa == NULL || Ctx->OxiliVa == NULL) {
        WriteDiagDword(L"GpuInitOk", 0);
        return;
    }

    PUCHAR ox = (PUCHAR)Ctx->OxiliVa;
    PUCHAR kg = (PUCHAR)Ctx->KgslVa;

    /* 1. Safe 19.2 MHz XO RCG */
    WRITE_REGISTER_ULONG((volatile ULONG *)(ox + OXILI_GFX3D_CFG_RCGR), 0x00000000U);
    ULONG cmd = READ_REGISTER_ULONG((volatile ULONG *)(ox + OXILI_GFX3D_CMD_RCGR));
    WRITE_REGISTER_ULONG((volatile ULONG *)(ox + OXILI_GFX3D_CMD_RCGR), cmd | 0x00000001U);
    for (ULONG i = 0; i < 5000; i++) {
        if ((READ_REGISTER_ULONG((volatile ULONG *)(ox + OXILI_GFX3D_CMD_RCGR)) & 0x1U) == 0U) break;
        KeStallExecutionProcessor(1);
    }

    /* 2. Power on OXILI_GX GDSC */
    volatile ULONG *gdscReg = (volatile ULONG *)(ox + OXILI_GDSC_GX);
    ULONG gdscVal = READ_REGISTER_ULONG(gdscReg);
    WRITE_REGISTER_ULONG(gdscReg, gdscVal & ~0x00000001U);
    BOOLEAN gdscOn = FALSE;
    for (ULONG i = 0; i < 10000; i++) {
        gdscVal = READ_REGISTER_ULONG(gdscReg);
        if ((gdscVal & 0x80000000U) != 0U) { gdscOn = TRUE; break; }
        KeStallExecutionProcessor(2);
    }
    WriteDiagDword(L"GpuGdscOn", gdscOn ? 1U : 0U);

    /* 3. Enable OXILI + BIMC_GFX + GPU SMMU (GTCU/GTBU) clocks */
    ULONG v = 0;
    (VOID)EnableOxiliCbcr(ox, OXILI_AON_CBCR, &v);
    BOOLEAN ahbOk   = EnableOxiliCbcr(ox, OXILI_AHB_CBCR, &v);
    (VOID)EnableOxiliCbcr(ox, OXILI_BIMC_GPU_CBCR, &v);
    (VOID)EnableOxiliCbcr(ox, OXILI_BIMC_GFX_CBCR, &v);
    BOOLEAN gfx3dOk = EnableOxiliCbcr(ox, OXILI_GFX3D_CBCR, &v);
    (VOID)EnableOxiliCbcr(ox, OXILI_GMEM_CBCR, &v);
    (VOID)EnableOxiliCbcr(ox, OXILI_TIMER_CBCR, &v);

    pa.QuadPart = GCC_SMMU_VOTE_PAGE_PHYS;
    PVOID vaVote = MmMapIoSpace(pa, PAGE_SIZE, MmNonCached);
    if (vaVote != NULL) {
        volatile ULONG *voteReg = (volatile ULONG *)((PUCHAR)vaVote + GCC_SMMU_VOTE_OFFSET);
        ULONG cur = READ_REGISTER_ULONG(voteReg);
        WRITE_REGISTER_ULONG(voteReg, cur | GCC_SMMU_GPU_VOTE_MASK);
        KeStallExecutionProcessor(50);
        WriteDiagDword(L"GpuSmmuVote", READ_REGISTER_ULONG(voteReg));
        MmUnmapIoSpace(vaVote, PAGE_SIZE);
    }

    if (!gdscOn || !ahbOk || !gfx3dOk) {
        WriteDiagDword(L"GpuInitOk", 0);
        return;
    }

    KeStallExecutionProcessor(100);

    /* 4. RBBM init */
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_CLOCK_CTL),       0x00000000U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_GPU_BUSY_MASKED), 0xFFFFFFFFU);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_SP_HYST_CNT),     0x00000010U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_WAIT_IDLE_CLKS),  0x00000010U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_AHB_CTL0),        0x00000001U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_AHB_CTL1),        0xA6FFFFFFU);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_RBBM_CTL),        0x00030000U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_SCRATCH_REG1),      0x00000000U);

    /* 5. Allocate Ringbuffer (32 KB) + Fence page (4 KB) < 4 GB */
    PHYSICAL_ADDRESS lowA, highA, bndA;
    lowA.QuadPart = 0; highA.QuadPart = 0xFFFFFFFFULL; bndA.QuadPart = 0;
    Ctx->RbVa = (PULONG)MmAllocateContiguousMemorySpecifyCache(ADRENO_RB_SIZE_BYTES, lowA, highA, bndA, MmNonCached);
    Ctx->FenceVa = (PULONG)MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lowA, highA, bndA, MmNonCached);
    if (Ctx->RbVa == NULL || Ctx->FenceVa == NULL) {
        WriteDiagDword(L"GpuInitOk", 0);
        return;
    }
    RtlZeroMemory(Ctx->RbVa, ADRENO_RB_SIZE_BYTES);
    RtlZeroMemory(Ctx->FenceVa, PAGE_SIZE);
    Ctx->RbPa    = MmGetPhysicalAddress(Ctx->RbVa);
    Ctx->FencePa = MmGetPhysicalAddress(Ctx->FenceVa);

    /* 6. Halt CP ME/PFP, configure RB, upload official A300 PFP + PM4 microcode */
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_CNTL), 0x50000000U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_CNTL), (ADRENO_RB_SIZE_LOG2_QW & 0x3FU) | (1U << 27));
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_BASE), Ctx->RbPa.LowPart);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_RPTR), 0U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_WPTR), 0U);

    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_PFP_UCODE_ADDR), 0U);
    for (ULONG i = 1; i < gA300PfpUcode_COUNT; i++) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_PFP_UCODE_DATA), gA300PfpUcode[i]);
    }
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_RAM_WADDR), 0U);
    for (ULONG i = 1; i < gA300Pm4Ucode_COUNT; i++) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_RAM_DATA), gA300Pm4Ucode[i]);
    }

    /* 7. Build PM4 command stream (exact a3xx_me_init from riva-kernel + SCRATCH1 + MEM_WRITE + CACHE_FLUSH_TS) */
    ULONG idx = 0;
    Ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_ME_INIT, 17);
    Ctx->RbVa[idx++] = 0x000003F7U;
    Ctx->RbVa[idx++] = 0x00000000U;
    Ctx->RbVa[idx++] = 0x00000000U;
    Ctx->RbVa[idx++] = 0x00000000U;
    Ctx->RbVa[idx++] = 0x00000080U;
    Ctx->RbVa[idx++] = 0x00000100U;
    Ctx->RbVa[idx++] = 0x00000180U;
    Ctx->RbVa[idx++] = 0x00006600U;
    Ctx->RbVa[idx++] = 0x00000150U;
    Ctx->RbVa[idx++] = 0x0000014EU;
    Ctx->RbVa[idx++] = 0x00000154U;
    Ctx->RbVa[idx++] = 0x00000001U;
    Ctx->RbVa[idx++] = 0x00000000U;
    Ctx->RbVa[idx++] = 0x00000000U;
    Ctx->RbVa[idx++] = 0x00000000U;
    Ctx->RbVa[idx++] = 0x00000000U;
    Ctx->RbVa[idx++] = 0x00000000U;

    Ctx->RbVa[idx++] = CP_TYPE0_PKT(A3XX_CP_SCRATCH_REG1_IDX, 1);
    Ctx->RbVa[idx++] = ADRENO_GPU_SCRATCH_MAGIC;

    Ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_MEM_WRITE, 2);
    Ctx->RbVa[idx++] = Ctx->FencePa.LowPart;
    Ctx->RbVa[idx++] = ADRENO_FENCE_MAGIC;

    Ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_EVENT_WRITE, 3);
    Ctx->RbVa[idx++] = EV_CACHE_FLUSH_TS;
    Ctx->RbVa[idx++] = Ctx->FencePa.LowPart + 4U;
    Ctx->RbVa[idx++] = ADRENO_FLUSH_MAGIC;

    Ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_WAIT_MEM_WRITES, 1);
    Ctx->RbVa[idx++] = 0x00000000U;
    Ctx->RbVa[idx++] = CP_TYPE3_PKT(CP_WAIT_FOR_IDLE, 1);
    Ctx->RbVa[idx++] = 0x00000000U;

    KeMemoryBarrier();

    /* 8. Unhalt CP ME/PFP and ring the doorbell! */
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_CNTL), 0x00000000U);
    KeStallExecutionProcessor(50);
    WRITE_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_WPTR), idx);

    for (ULONG i = 0; i < 2000; i++) {
        if (Ctx->FenceVa[0] == ADRENO_FENCE_MAGIC || Ctx->FenceVa[1] == ADRENO_FLUSH_MAGIC) break;
        KeStallExecutionProcessor(10);
    }

    WriteDiagDword(L"GpuRbbmStatus", READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_STATUS)));
    WriteDiagDword(L"GpuRbbmInt0",   READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_RBBM_INT_0_STATUS)));
    WriteDiagDword(L"GpuCpMeCntl",   READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_CNTL)));
    WriteDiagDword(L"GpuCpMeStatus", READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_ME_STATUS)));
    WriteDiagDword(L"GpuRbWptr",     idx);
    WriteDiagDword(L"GpuRbRptr",     READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_RB_RPTR)));
    WriteDiagDword(L"GpuScratch1",   READ_REGISTER_ULONG((volatile ULONG *)(kg + A3XX_CP_SCRATCH_REG1)));
    WriteDiagDword(L"GpuFenceVal",   Ctx->FenceVa[0]);
    WriteDiagDword(L"GpuFlushVal",   Ctx->FenceVa[1]);
    WriteDiagDword(L"GpuInitOk",     1U);
}

static VOID
CleanupAdreno308Hardware(
    _Inout_ PRIVA_WDDM_CTX Ctx
    )
{
    if (Ctx->RbVa != NULL) {
        MmFreeContiguousMemory(Ctx->RbVa);
        Ctx->RbVa = NULL;
    }
    if (Ctx->FenceVa != NULL) {
        MmFreeContiguousMemory(Ctx->FenceVa);
        Ctx->FenceVa = NULL;
    }
    if (Ctx->KgslVa != NULL) {
        MmUnmapIoSpace(Ctx->KgslVa, KGSL_3D0_SIZE);
        Ctx->KgslVa = NULL;
    }
    if (Ctx->OxiliVa != NULL) {
        MmUnmapIoSpace(Ctx->OxiliVa, OXILI_GCC_SIZE);
        Ctx->OxiliVa = NULL;
    }
}

/* -------------------------------------------------------------------------
 * Native Windows Brightness Interface v2 (DXGK_BRIGHTNESS_INTERFACE_2)
 * ------------------------------------------------------------------------- */

static NTSTATUS APIENTRY
RivaGetPossibleBrightness(
    _In_  PVOID  Context,
    _In_  ULONG  BufferSize,
    _Out_ PUCHAR LevelCount,
    _Out_writes_bytes_(BufferSize) PUCHAR BrightnessLevels
    )
{
    UNREFERENCED_PARAMETER(Context);
    if (BufferSize < 101 || LevelCount == NULL || BrightnessLevels == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    for (UCHAR i = 0; i <= 100; i++) {
        BrightnessLevels[i] = i;
    }
    *LevelCount = 101;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaSetBrightness(
    _In_ PVOID Context,
    _In_ UCHAR Brightness
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)Context;
    ApplyPwmBrightness(ctx, Brightness);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaGetBrightness(
    _In_  PVOID  Context,
    _Out_ PUCHAR Brightness
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)Context;
    if (Brightness == NULL) return STATUS_INVALID_PARAMETER;
    *Brightness = ctx->BrightnessPct;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaGetBrightnessCaps(
    _In_  PVOID                 Context,
    _Out_ DXGK_BRIGHTNESS_CAPS *BrightnessCaps
    )
{
    UNREFERENCED_PARAMETER(Context);
    if (BrightnessCaps == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(BrightnessCaps, sizeof(*BrightnessCaps));
    BrightnessCaps->SmoothBrightness = 1;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaSetBrightnessState(
    _In_ PVOID                  Context,
    _In_ DXGK_BRIGHTNESS_STATE *BrightnessState
    )
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(BrightnessState);
    return STATUS_SUCCESS;
}

static VOID APIENTRY
RivaInterfaceRefDeref(
    _In_ PVOID Context
    )
{
    UNREFERENCED_PARAMETER(Context);
}

/* -------------------------------------------------------------------------
 * Core DXGK / KMDOD Callbacks
 * ------------------------------------------------------------------------- */

static NTSTATUS APIENTRY
RivaAddDevice(
    _In_  PDEVICE_OBJECT PhysicalDeviceObject,
    _Out_ PVOID         *MiniportDeviceContext
    )
{
    WriteDiagDword(L"DiagStep", 0x02);
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(RIVA_WDDM_CTX),
        WDDM_POOL_TAG);
    if (ctx == NULL) {
        WriteDiagDword(L"DiagLastErr", (ULONG)STATUS_NO_MEMORY);
        return STATUS_NO_MEMORY;
    }
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->PhysicalDeviceObject = PhysicalDeviceObject;
    ctx->ChildUid             = CHILD_UID_INTERNAL_LCD;
    ctx->Rotation             = D3DKMDT_VPPR_IDENTITY;
    ctx->BrightnessPct        = 70U;
    *MiniportDeviceContext = ctx;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaRemoveDevice(
    _In_ PVOID MiniportDeviceContext
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;
    if (ctx != NULL) {
        ExFreePoolWithTag(ctx, WDDM_POOL_TAG);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaStartDevice(
    _In_  PVOID              MiniportDeviceContext,
    _In_  PDXGK_START_INFO   DxgkStartInfo,
    _In_  PDXGKRNL_INTERFACE DxgkInterface,
    _Out_ PULONG             NumberOfVideoPresentSources,
    _Out_ PULONG             NumberOfChildren
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;
    UNREFERENCED_PARAMETER(DxgkStartInfo);

    WriteDiagDword(L"DiagStep", 0x03);
    ctx->DxgkInterface = *DxgkInterface;
    ctx->DeviceHandle  = DxgkInterface->DeviceHandle;

    DXGK_DEVICE_INFO devInfo;
    RtlZeroMemory(&devInfo, sizeof(devInfo));
    NTSTATUS devSt = ctx->DxgkInterface.DxgkCbGetDeviceInformation(ctx->DeviceHandle, &devInfo);
    WriteDiagDword(L"DiagDevInfoStatus", (ULONG)devSt);
    if (!NT_SUCCESS(devSt)) {
        return devSt;
    }

    RtlZeroMemory(&ctx->DisplayInfo, sizeof(ctx->DisplayInfo));
    NTSTATUS status = ctx->DxgkInterface.DxgkCbAcquirePostDisplayOwnership(
        ctx->DeviceHandle,
        &ctx->DisplayInfo);
    WriteDiagDword(L"DiagPostStatus", (ULONG)status);

    if (!NT_SUCCESS(status) || ctx->DisplayInfo.PhysicAddress.QuadPart == 0 ||
        ctx->DisplayInfo.Width == 0 || ctx->DisplayInfo.Height == 0) {
        ctx->DisplayInfo.PhysicAddress.QuadPart = DEFAULT_FB_PHYS;
        ctx->DisplayInfo.Width                  = DEFAULT_FB_WIDTH;
        ctx->DisplayInfo.Height                 = DEFAULT_FB_HEIGHT;
        ctx->DisplayInfo.Pitch                  = DEFAULT_FB_PITCH;
        ctx->DisplayInfo.ColorFormat            = D3DDDIFMT_A8R8G8B8;
        ctx->DisplayInfo.TargetId               = CHILD_UID_INTERNAL_LCD;
        ctx->DisplayInfo.AcpiId                 = 0;
    }

    if (ctx->DisplayInfo.TargetId != D3DDDI_ID_UNINITIALIZED) {
        ctx->ChildUid = ctx->DisplayInfo.TargetId;
    } else {
        ctx->ChildUid = CHILD_UID_INTERNAL_LCD;
        ctx->DisplayInfo.TargetId = CHILD_UID_INTERNAL_LCD;
    }

    WriteDiagDword(L"DiagFbBase", (ULONG)ctx->DisplayInfo.PhysicAddress.LowPart);
    WriteDiagDword(L"DiagFbW", ctx->DisplayInfo.Width);
    WriteDiagDword(L"DiagFbH", ctx->DisplayInfo.Height);
    WriteDiagDword(L"DiagFbPitch", ctx->DisplayInfo.Pitch);
    WriteDiagDword(L"DiagFbFmt", (ULONG)ctx->DisplayInfo.ColorFormat);
    WriteDiagDword(L"DiagChildUid", ctx->ChildUid);

    ctx->FbSize = (SIZE_T)ctx->DisplayInfo.Pitch * (SIZE_T)ctx->DisplayInfo.Height;
    ctx->FbVa   = (PUCHAR)MmMapIoSpaceEx(ctx->DisplayInfo.PhysicAddress, ctx->FbSize, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (ctx->FbVa == NULL) {
        ctx->FbVa = (PUCHAR)MmMapIoSpace(ctx->DisplayInfo.PhysicAddress, ctx->FbSize, MmNonCached);
    }
    if (ctx->FbVa == NULL) {
        WriteDiagDword(L"DiagLastErr", (ULONG)STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    InitPwmBacklight(ctx);
    InitAdreno308Hardware(ctx);

    ctx->SourceVisible = TRUE;
    ctx->Started       = TRUE;

    *NumberOfVideoPresentSources = 1;
    *NumberOfChildren            = 1;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaStopDevice(
    _In_ PVOID MiniportDeviceContext
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;
    WriteDiagDword(L"DiagStopCalled", 1);
    ctx->Started = FALSE;

    CleanupAdreno308Hardware(ctx);

    if (ctx->FbVa != NULL) {
        MmUnmapIoSpace(ctx->FbVa, ctx->FbSize);
        ctx->FbVa = NULL;
    }
    if (ctx->SpmiChnlVa != NULL) {
        MmUnmapIoSpace(ctx->SpmiChnlVa, PAGE_SIZE);
        ctx->SpmiChnlVa = NULL;
    }
    if (ctx->SpmiObsVa != NULL) {
        MmUnmapIoSpace(ctx->SpmiObsVa, PAGE_SIZE);
        ctx->SpmiObsVa = NULL;
    }
    if (ctx->WledChnlVa != NULL) {
        MmUnmapIoSpace(ctx->WledChnlVa, PAGE_SIZE);
        ctx->WledChnlVa = NULL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaStopDeviceAndReleasePostDisplayOwnership(
    _In_  PVOID                     MiniportDeviceContext,
    _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    _Out_ PDXGK_DISPLAY_INFORMATION DisplayInfo
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;
    UNREFERENCED_PARAMETER(TargetId);
    WriteDiagDword(L"DiagReleaseCalled", 1);

    if (DisplayInfo != NULL) {
        *DisplayInfo = ctx->DisplayInfo;
    }
    return RivaStopDevice(MiniportDeviceContext);
}

static VOID APIENTRY
RivaUnload(VOID)
{
}

static NTSTATUS APIENTRY
RivaDispatchIoRequest(
    _In_ PVOID                 MiniportDeviceContext,
    _In_ ULONG                 VidPnSourceId,
    _In_ PVIDEO_REQUEST_PACKET VideoRequestPacket
    )
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(VidPnSourceId);
    UNREFERENCED_PARAMETER(VideoRequestPacket);
    return STATUS_NOT_SUPPORTED;
}

static BOOLEAN APIENTRY
RivaInterruptRoutine(
    _In_ PVOID MiniportDeviceContext,
    _In_ ULONG MessageNumber
    )
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(MessageNumber);
    return FALSE;
}

static VOID APIENTRY
RivaDpcRoutine(
    _In_ PVOID MiniportDeviceContext
    )
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
}

static NTSTATUS APIENTRY
RivaQueryChildRelations(
    _In_                                 PVOID                 MiniportDeviceContext,
    _Out_writes_bytes_(ChildRelationsSize) PDXGK_CHILD_DESCRIPTOR ChildRelations,
    _In_                                 ULONG                 ChildRelationsSize
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;
    WriteDiagDword(L"DiagStep", 0x05);
    if (ChildRelationsSize < sizeof(DXGK_CHILD_DESCRIPTOR) * 2) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlZeroMemory(ChildRelations, ChildRelationsSize);
    ChildRelations[0].ChildDeviceType                 = TypeVideoOutput;
    ChildRelations[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_INTERNAL;
    ChildRelations[0].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
    ChildRelations[0].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
    ChildRelations[0].ChildCapabilities.HpdAwareness  = HpdAwarenessAlwaysConnected;
    ChildRelations[0].AcpiUid                         = ctx->DisplayInfo.AcpiId;
    ChildRelations[0].ChildUid                        = ctx->ChildUid;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaQueryChildStatus(
    _In_    PVOID              MiniportDeviceContext,
    _Inout_ PDXGK_CHILD_STATUS ChildStatus,
    _In_    BOOLEAN            NonDestructiveOnly
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;
    UNREFERENCED_PARAMETER(NonDestructiveOnly);
    WriteDiagDword(L"DiagStep", 0x06);

    if (ChildStatus->ChildUid != ctx->ChildUid) {
        return STATUS_INVALID_PARAMETER;
    }

    switch (ChildStatus->Type) {
        case StatusConnection:
            ChildStatus->HotPlug.Connected = TRUE;
            return STATUS_SUCCESS;
        case StatusRotation:
            ChildStatus->Rotation.Angle = 0;
            return STATUS_SUCCESS;
        default:
            return STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS APIENTRY
RivaQueryDeviceDescriptor(
    _In_    PVOID                  MiniportDeviceContext,
    _In_    ULONG                  ChildUid,
    _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor
    )
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(ChildUid);
    UNREFERENCED_PARAMETER(DeviceDescriptor);
    return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
}

static NTSTATUS APIENTRY
RivaSetPowerState(
    _In_ PVOID              MiniportDeviceContext,
    _In_ ULONG              HardwareUid,
    _In_ DEVICE_POWER_STATE DevicePowerState,
    _In_ POWER_ACTION       ActionType
    )
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(HardwareUid);
    UNREFERENCED_PARAMETER(DevicePowerState);
    UNREFERENCED_PARAMETER(ActionType);
    return STATUS_SUCCESS;
}

static VOID APIENTRY
RivaResetDevice(
    _In_ PVOID MiniportDeviceContext
    )
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
}

static NTSTATUS APIENTRY
RivaQueryInterface(
    _In_ PVOID           MiniportDeviceContext,
    _In_ PQUERY_INTERFACE QueryInterface
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;

    if (IsEqualGUID(QueryInterface->InterfaceType, &GUID_DEVINTERFACE_BRIGHTNESS_2) &&
        QueryInterface->Size >= sizeof(DXGK_BRIGHTNESS_INTERFACE_2) &&
        QueryInterface->Version == DXGK_BRIGHTNESS_INTERFACE_VERSION_2) {
        PDXGK_BRIGHTNESS_INTERFACE_2 br = (PDXGK_BRIGHTNESS_INTERFACE_2)QueryInterface->Interface;
        br->Size                  = sizeof(DXGK_BRIGHTNESS_INTERFACE_2);
        br->Version               = DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
        br->Context               = ctx;
        br->InterfaceReference    = RivaInterfaceRefDeref;
        br->InterfaceDereference  = RivaInterfaceRefDeref;
        br->GetPossibleBrightness = RivaGetPossibleBrightness;
        br->SetBrightness         = RivaSetBrightness;
        br->GetBrightness         = RivaGetBrightness;
        br->GetBrightnessCaps     = RivaGetBrightnessCaps;
        br->SetBrightnessState    = RivaSetBrightnessState;
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_SUPPORTED;
}

static ULONG g_QaiCount = 0;

static NTSTATUS APIENTRY
RivaQueryAdapterInfo(
    _In_ CONST HANDLE             hAdapter,
    _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    g_QaiCount++;
    WriteDiagDword(L"DiagStep", 0x04);
    WriteDiagDword(L"DiagQaiCount", g_QaiCount);
    WriteDiagDword(L"DiagQaiType", (ULONG)pQueryAdapterInfo->Type);
    WriteDiagDword(L"DiagQaiSize", pQueryAdapterInfo->OutputDataSize);
    WriteDiagDword(L"DiagCapsSize", (ULONG)sizeof(DXGK_DRIVERCAPS));

    switch (pQueryAdapterInfo->Type) {
        case DXGKQAITYPE_DRIVERCAPS: {
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DRIVERCAPS)) {
                WriteDiagDword(L"DiagLastErr", (ULONG)STATUS_BUFFER_TOO_SMALL);
                return STATUS_BUFFER_TOO_SMALL;
            }
            DXGK_DRIVERCAPS *caps = (DXGK_DRIVERCAPS *)pQueryAdapterInfo->pOutputData;
            RtlZeroMemory(caps, sizeof(*caps));
            caps->WDDMVersion = DXGKDDI_WDDMv1_2;
            caps->HighestAcceptableAddress.QuadPart = -1;
            caps->SupportNonVGA = TRUE;
            caps->SupportSmoothRotation = TRUE;
            return STATUS_SUCCESS;
        }
        default:
            WriteDiagDword(L"DiagLastErr", (ULONG)STATUS_NOT_SUPPORTED);
            return STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS APIENTRY
RivaNotifyAcpiEvent(
    _In_  CONST PVOID      MiniportDeviceContext,
    _In_  DXGK_EVENT_TYPE  EventType,
    _In_  ULONG            Event,
    _In_  PVOID            Argument,
    _Out_ PULONG           AcpiFlags
    )
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(Event);
    UNREFERENCED_PARAMETER(Argument);
    if (AcpiFlags != NULL) *AcpiFlags = 0;
    return STATUS_SUCCESS;
}

static VOID APIENTRY
RivaControlEtwLogging(
    _In_ BOOLEAN Enable,
    _In_ ULONG   Flags,
    _In_ UCHAR   Level
    )
{
    UNREFERENCED_PARAMETER(Enable);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Level);
}

static NTSTATUS APIENTRY
RivaSetPalette(
    _In_ CONST HANDLE              hAdapter,
    _In_ CONST DXGKARG_SETPALETTE *pSetPalette
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pSetPalette);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY
RivaSetPointerPosition(
    _In_ CONST HANDLE                      hAdapter,
    _In_ CONST DXGKARG_SETPOINTERPOSITION *pSetPointerPosition
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pSetPointerPosition);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaSetPointerShape(
    _In_ CONST HANDLE                   hAdapter,
    _In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pSetPointerShape);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY
RivaEscape(
    _In_ CONST HANDLE          hAdapter,
    _In_ CONST DXGKARG_ESCAPE *pEscape
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pEscape);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY
RivaCollectDbgInfo(
    _In_ CONST HANDLE                  hAdapter,
    _In_ CONST DXGKARG_COLLECTDBGINFO *pCollectDbgInfo
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pCollectDbgInfo);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaGetScanLine(
    _In_    CONST HANDLE        hAdapter,
    _Inout_ DXGKARG_GETSCANLINE *pGetScanLine
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    pGetScanLine->InVerticalBlank = TRUE;
    pGetScanLine->ScanLine = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaSystemDisplayEnable(
    _In_  PVOID                               MiniportDeviceContext,
    _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID      TargetId,
    _In_  PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS Flags,
    _Out_ UINT                               *Width,
    _Out_ UINT                               *Height,
    _Out_ D3DDDIFORMAT                       *ColorFormat
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;
    UNREFERENCED_PARAMETER(TargetId);
    UNREFERENCED_PARAMETER(Flags);
    if (ctx == NULL || ctx->FbVa == NULL) {
        return STATUS_UNSUCCESSFUL;
    }
    *Width       = ctx->DisplayInfo.Width;
    *Height      = ctx->DisplayInfo.Height;
    *ColorFormat = ctx->DisplayInfo.ColorFormat;
    return STATUS_SUCCESS;
}

static VOID APIENTRY
RivaSystemDisplayWrite(
    _In_ PVOID MiniportDeviceContext,
    _In_reads_bytes_(SourceHeight * SourceStride) PVOID Source,
    _In_ UINT  SourceWidth,
    _In_ UINT  SourceHeight,
    _In_ UINT  SourceStride,
    _In_ UINT  PositionX,
    _In_ UINT  PositionY
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)MiniportDeviceContext;
    if (ctx == NULL || ctx->FbVa == NULL || Source == NULL) return;
    const ULONG fbW = ctx->DisplayInfo.Width;
    const ULONG fbH = ctx->DisplayInfo.Height;
    const ULONG dstPitch = ctx->DisplayInfo.Pitch;
    if (PositionX >= fbW || PositionY >= fbH) return;

    UINT copyW = (PositionX + SourceWidth > fbW) ? (fbW - PositionX) : SourceWidth;
    UINT copyH = (PositionY + SourceHeight > fbH) ? (fbH - PositionY) : SourceHeight;
    SIZE_T rowBytes = (SIZE_T)copyW * 4U;

    for (UINT y = 0; y < copyH; y++) {
        PUCHAR dst = ctx->FbVa + (SIZE_T)(PositionY + y) * dstPitch + (SIZE_T)PositionX * 4U;
        PUCHAR src = (PUCHAR)Source + (SIZE_T)y * SourceStride;
        RtlCopyMemory(dst, src, rowBytes);
    }
}

static NTSTATUS APIENTRY
RivaGetChildContainerId(
    _In_    PVOID                    MiniportDeviceContext,
    _In_    ULONG                    ChildUid,
    _Inout_ PDXGK_CHILD_CONTAINER_ID ContainerId
    )
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(ChildUid);
    UNREFERENCED_PARAMETER(ContainerId);
    return STATUS_NOT_SUPPORTED;
}

/* -------------------------------------------------------------------------
 * VidPN Management (Single Native 720x1280 @ 60Hz A8R8G8B8 Mode)
 * ------------------------------------------------------------------------- */

static NTSTATUS
AddSingleSourceModeDims(
    _In_ CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *SrcIf,
    _In_ D3DKMDT_HVIDPNSOURCEMODESET              SrcSet,
    _In_ ULONG                                    Width,
    _In_ ULONG                                    Height,
    _In_ ULONG                                    Stride
    )
{
    D3DKMDT_VIDPN_SOURCE_MODE *mode = NULL;
    NTSTATUS status = SrcIf->pfnCreateNewModeInfo(SrcSet, &mode);
    if (!NT_SUCCESS(status)) return status;

    mode->Type = D3DKMDT_RMT_GRAPHICS;
    mode->Format.Graphics.PrimSurfSize.cx      = Width;
    mode->Format.Graphics.PrimSurfSize.cy      = Height;
    mode->Format.Graphics.VisibleRegionSize    = mode->Format.Graphics.PrimSurfSize;
    mode->Format.Graphics.Stride               = Stride;
    mode->Format.Graphics.PixelFormat          = D3DDDIFMT_A8R8G8B8;
    mode->Format.Graphics.ColorBasis           = D3DKMDT_CB_SCRGB;
    mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;

    status = SrcIf->pfnAddMode(SrcSet, mode);
    if (!NT_SUCCESS(status)) {
        SrcIf->pfnReleaseModeInfo(SrcSet, mode);
        if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
            return STATUS_SUCCESS;
        }
    }
    return NT_SUCCESS(status) ? STATUS_SUCCESS : status;
}

static NTSTATUS
AddNativeSourceMode(
    _In_ PRIVA_WDDM_CTX                        Ctx,
    _In_ CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *SrcIf,
    _In_ D3DKMDT_HVIDPNSOURCEMODESET           SrcSet
    )
{
    NTSTATUS st = AddSingleSourceModeDims(SrcIf, SrcSet,
        Ctx->DisplayInfo.Width, Ctx->DisplayInfo.Height, Ctx->DisplayInfo.Pitch);
    if (!NT_SUCCESS(st)) return st;

    /* Also advertise Landscape (Height x Width) so Windows Settings unlocks manual 90/270 rotation */
    if (Ctx->DisplayInfo.Width != Ctx->DisplayInfo.Height) {
        (VOID)AddSingleSourceModeDims(SrcIf, SrcSet,
            Ctx->DisplayInfo.Height, Ctx->DisplayInfo.Width, Ctx->DisplayInfo.Height * 4U);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
AddNativeTargetMode(
    _In_ PRIVA_WDDM_CTX                        Ctx,
    _In_ CONST DXGK_VIDPNTARGETMODESET_INTERFACE *TgtIf,
    _In_ D3DKMDT_HVIDPNTARGETMODESET           TgtSet
    )
{
    D3DKMDT_VIDPN_TARGET_MODE *mode = NULL;
    NTSTATUS status = TgtIf->pfnCreateNewModeInfo(TgtSet, &mode);
    if (!NT_SUCCESS(status)) return status;

    mode->VideoSignalInfo.VideoStandard             = D3DKMDT_VSS_OTHER;
    mode->VideoSignalInfo.TotalSize.cx              = Ctx->DisplayInfo.Width;
    mode->VideoSignalInfo.TotalSize.cy              = Ctx->DisplayInfo.Height;
    mode->VideoSignalInfo.ActiveSize                = mode->VideoSignalInfo.TotalSize;
    mode->VideoSignalInfo.VSyncFreq.Numerator       = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.VSyncFreq.Denominator     = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.HSyncFreq.Numerator       = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.HSyncFreq.Denominator     = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.PixelRate                 = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.ScanLineOrdering          = D3DDDI_VSSLO_PROGRESSIVE;
    mode->Preference                                = D3DKMDT_MP_PREFERRED;

    status = TgtIf->pfnAddMode(TgtSet, mode);
    if (!NT_SUCCESS(status)) {
        TgtIf->pfnReleaseModeInfo(TgtSet, mode);
        if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
            return STATUS_SUCCESS;
        }
    }
    return NT_SUCCESS(status) ? STATUS_SUCCESS : status;
}

static NTSTATUS APIENTRY
RivaIsSupportedVidPn(
    _In_    CONST HANDLE             hAdapter,
    _Inout_ DXGKARG_ISSUPPORTEDVIDPN *pIsSupportedVidPn
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    pIsSupportedVidPn->IsVidPnSupported = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaRecommendFunctionalVidPn(
    _In_ CONST HANDLE                         hAdapter,
    _In_ CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN *pRecommendFunctionalVidPn
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pRecommendFunctionalVidPn);
    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

static NTSTATUS APIENTRY
RivaEnumVidPnCofuncModality(
    _In_ CONST HANDLE                       hAdapter,
    _In_ CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *pEnumCofuncModality
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)hAdapter;
    WriteDiagDword(L"DiagStep", 0x07);
    CONST DXGK_VIDPN_INTERFACE *vidPnIf = NULL;
    NTSTATUS status = ctx->DxgkInterface.DxgkCbQueryVidPnInterface(
        pEnumCofuncModality->hConstrainingVidPn,
        DXGK_VIDPN_INTERFACE_VERSION_V1,
        &vidPnIf);
    if (!NT_SUCCESS(status)) return status;

    D3DKMDT_HVIDPNTOPOLOGY topo = 0;
    CONST DXGK_VIDPNTOPOLOGY_INTERFACE *topoIf = NULL;
    status = vidPnIf->pfnGetTopology(pEnumCofuncModality->hConstrainingVidPn, &topo, &topoIf);
    if (!NT_SUCCESS(status)) return status;

    CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    status = topoIf->pfnAcquireFirstPathInfo(topo, &path);
    while (NT_SUCCESS(status) && path != NULL) {
        /* Source mode set (skip if pivot) */
        if (!((pEnumCofuncModality->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE) &&
              (pEnumCofuncModality->EnumPivot.VidPnSourceId == path->VidPnSourceId))) {
            D3DKMDT_HVIDPNSOURCEMODESET srcSet = 0;
            CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *srcIf = NULL;
            if (NT_SUCCESS(vidPnIf->pfnAcquireSourceModeSet(
                    pEnumCofuncModality->hConstrainingVidPn, path->VidPnSourceId, &srcSet, &srcIf))) {
                CONST D3DKMDT_VIDPN_SOURCE_MODE *pinned = NULL;
                NTSTATUS pinSt = srcIf->pfnAcquirePinnedModeInfo(srcSet, &pinned);
                if (NT_SUCCESS(pinSt) && pinned != NULL) {
                    srcIf->pfnReleaseModeInfo(srcSet, pinned);
                    vidPnIf->pfnReleaseSourceModeSet(pEnumCofuncModality->hConstrainingVidPn, srcSet);
                } else {
                    vidPnIf->pfnReleaseSourceModeSet(pEnumCofuncModality->hConstrainingVidPn, srcSet);
                    if (NT_SUCCESS(vidPnIf->pfnCreateNewSourceModeSet(
                            pEnumCofuncModality->hConstrainingVidPn, path->VidPnSourceId, &srcSet, &srcIf))) {
                        if (NT_SUCCESS(AddNativeSourceMode(ctx, srcIf, srcSet))) {
                            if (!NT_SUCCESS(vidPnIf->pfnAssignSourceModeSet(
                                    pEnumCofuncModality->hConstrainingVidPn, path->VidPnSourceId, srcSet))) {
                                vidPnIf->pfnReleaseSourceModeSet(pEnumCofuncModality->hConstrainingVidPn, srcSet);
                            }
                        } else {
                            vidPnIf->pfnReleaseSourceModeSet(pEnumCofuncModality->hConstrainingVidPn, srcSet);
                        }
                    }
                }
            }
        }

        /* Target mode set (skip if pivot) */
        if (!((pEnumCofuncModality->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET) &&
              (pEnumCofuncModality->EnumPivot.VidPnTargetId == path->VidPnTargetId))) {
            D3DKMDT_HVIDPNTARGETMODESET tgtSet = 0;
            CONST DXGK_VIDPNTARGETMODESET_INTERFACE *tgtIf = NULL;
            if (NT_SUCCESS(vidPnIf->pfnAcquireTargetModeSet(
                    pEnumCofuncModality->hConstrainingVidPn, path->VidPnTargetId, &tgtSet, &tgtIf))) {
                CONST D3DKMDT_VIDPN_TARGET_MODE *pinned = NULL;
                NTSTATUS pinSt = tgtIf->pfnAcquirePinnedModeInfo(tgtSet, &pinned);
                if (NT_SUCCESS(pinSt) && pinned != NULL) {
                    tgtIf->pfnReleaseModeInfo(tgtSet, pinned);
                    vidPnIf->pfnReleaseTargetModeSet(pEnumCofuncModality->hConstrainingVidPn, tgtSet);
                } else {
                    vidPnIf->pfnReleaseTargetModeSet(pEnumCofuncModality->hConstrainingVidPn, tgtSet);
                    if (NT_SUCCESS(vidPnIf->pfnCreateNewTargetModeSet(
                            pEnumCofuncModality->hConstrainingVidPn, path->VidPnTargetId, &tgtSet, &tgtIf))) {
                        if (NT_SUCCESS(AddNativeTargetMode(ctx, tgtIf, tgtSet))) {
                            if (!NT_SUCCESS(vidPnIf->pfnAssignTargetModeSet(
                                    pEnumCofuncModality->hConstrainingVidPn, path->VidPnTargetId, tgtSet))) {
                                vidPnIf->pfnReleaseTargetModeSet(pEnumCofuncModality->hConstrainingVidPn, tgtSet);
                            }
                        } else {
                            vidPnIf->pfnReleaseTargetModeSet(pEnumCofuncModality->hConstrainingVidPn, tgtSet);
                        }
                    }
                }
            }
        }

        /* Scaling & Rotation support */
        D3DKMDT_VIDPN_PRESENT_PATH modPath = *path;
        BOOLEAN updatePath = FALSE;
        if (path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED &&
            !((pEnumCofuncModality->EnumPivotType == D3DKMDT_EPT_SCALING) &&
              (pEnumCofuncModality->EnumPivot.VidPnSourceId == path->VidPnSourceId) &&
              (pEnumCofuncModality->EnumPivot.VidPnTargetId == path->VidPnTargetId))) {
            RtlZeroMemory(&modPath.ContentTransformation.ScalingSupport, sizeof(modPath.ContentTransformation.ScalingSupport));
            modPath.ContentTransformation.ScalingSupport.Identity = 1;
            modPath.ContentTransformation.ScalingSupport.Centered = 1;
            updatePath = TRUE;
        }
        if (path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED &&
            !((pEnumCofuncModality->EnumPivotType == D3DKMDT_EPT_ROTATION) &&
              (pEnumCofuncModality->EnumPivot.VidPnSourceId == path->VidPnSourceId) &&
              (pEnumCofuncModality->EnumPivot.VidPnTargetId == path->VidPnTargetId))) {
            RtlZeroMemory(&modPath.ContentTransformation.RotationSupport, sizeof(modPath.ContentTransformation.RotationSupport));
            modPath.ContentTransformation.RotationSupport.Identity  = 1;
            modPath.ContentTransformation.RotationSupport.Rotate90  = 1;
            modPath.ContentTransformation.RotationSupport.Rotate180 = 1;
            modPath.ContentTransformation.RotationSupport.Rotate270 = 1;
            updatePath = TRUE;
        }
        if (updatePath) {
            (VOID)topoIf->pfnUpdatePathSupportInfo(topo, &modPath);
        }

        CONST D3DKMDT_VIDPN_PRESENT_PATH *nextPath = NULL;
        status = topoIf->pfnAcquireNextPathInfo(topo, path, &nextPath);
        topoIf->pfnReleasePathInfo(topo, path);
        path = (status == STATUS_SUCCESS) ? nextPath : NULL;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaSetVidPnSourceVisibility(
    _In_ CONST HANDLE                            hAdapter,
    _In_ CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *pSetVidPnSourceVisibility
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)hAdapter;
    ctx->SourceVisible = pSetVidPnSourceVisibility->Visible;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaCommitVidPn(
    _In_ CONST HANDLE           hAdapter,
    _In_ CONST DXGKARG_COMMITVIDPN *pCommitVidPn
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)hAdapter;
    WriteDiagDword(L"DiagStep", 0x08);

    if (!pCommitVidPn->Flags.PathPoweredOff && pCommitVidPn->hFunctionalVidPn != 0) {
        CONST DXGK_VIDPN_INTERFACE *vidPnIf = NULL;
        if (NT_SUCCESS(ctx->DxgkInterface.DxgkCbQueryVidPnInterface(
                pCommitVidPn->hFunctionalVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidPnIf))) {
            D3DKMDT_HVIDPNTOPOLOGY topo = 0;
            CONST DXGK_VIDPNTOPOLOGY_INTERFACE *topoIf = NULL;
            if (NT_SUCCESS(vidPnIf->pfnGetTopology(pCommitVidPn->hFunctionalVidPn, &topo, &topoIf))) {
                CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
                if (NT_SUCCESS(topoIf->pfnAcquireFirstPathInfo(topo, &path)) && path != NULL) {
                    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot = path->ContentTransformation.Rotation;
                    if (rot == D3DKMDT_VPPR_IDENTITY || rot == D3DKMDT_VPPR_ROTATE90 ||
                        rot == D3DKMDT_VPPR_ROTATE180 || rot == D3DKMDT_VPPR_ROTATE270) {
                        ctx->Rotation = rot;
                    } else {
                        ctx->Rotation = D3DKMDT_VPPR_IDENTITY;
                    }
                    topoIf->pfnReleasePathInfo(topo, path);
                }
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaUpdateActiveVidPnPresentPath(
    _In_ CONST HANDLE                             hAdapter,
    _In_ CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *pUpdateActiveVidPnPresentPath
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)hAdapter;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot =
        pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo.ContentTransformation.Rotation;
    if (rot == D3DKMDT_VPPR_IDENTITY || rot == D3DKMDT_VPPR_ROTATE90 ||
        rot == D3DKMDT_VPPR_ROTATE180 || rot == D3DKMDT_VPPR_ROTATE270) {
        ctx->Rotation = rot;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
RivaRecommendMonitorModes(
    _In_ CONST HANDLE                      hAdapter,
    _In_ CONST DXGKARG_RECOMMENDMONITORMODES *pRecommendMonitorModes
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)hAdapter;
    D3DKMDT_MONITOR_SOURCE_MODE *mode = NULL;
    NTSTATUS status = pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(
        pRecommendMonitorModes->hMonitorSourceModeSet, &mode);
    if (!NT_SUCCESS(status)) return status;

    mode->VideoSignalInfo.VideoStandard         = D3DKMDT_VSS_OTHER;
    mode->VideoSignalInfo.TotalSize.cx          = ctx->DisplayInfo.Width;
    mode->VideoSignalInfo.TotalSize.cy          = ctx->DisplayInfo.Height;
    mode->VideoSignalInfo.ActiveSize            = mode->VideoSignalInfo.TotalSize;
    mode->VideoSignalInfo.VSyncFreq.Numerator   = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.VSyncFreq.Denominator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.HSyncFreq.Numerator   = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.HSyncFreq.Denominator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.PixelRate             = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    mode->VideoSignalInfo.ScanLineOrdering      = D3DDDI_VSSLO_PROGRESSIVE;
    mode->Origin                                = D3DKMDT_MCO_DRIVER;
    mode->Preference                            = D3DKMDT_MP_PREFERRED;
    mode->ColorBasis                            = D3DKMDT_CB_SRGB;
    mode->ColorCoeffDynamicRanges.FirstChannel  = 8;
    mode->ColorCoeffDynamicRanges.SecondChannel = 8;
    mode->ColorCoeffDynamicRanges.ThirdChannel  = 8;
    mode->ColorCoeffDynamicRanges.FourthChannel = 8;

    status = pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnAddMode(
        pRecommendMonitorModes->hMonitorSourceModeSet, mode);
    if (!NT_SUCCESS(status)) {
        pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(
            pRecommendMonitorModes->hMonitorSourceModeSet, mode);
        if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
            return STATUS_SUCCESS;
        }
    }
    return NT_SUCCESS(status) ? STATUS_SUCCESS : status;
}

static NTSTATUS APIENTRY
RivaQueryVidPnHWCapability(
    _In_    CONST HANDLE                  hAdapter,
    _Inout_ DXGKARG_QUERYVIDPNHWCAPABILITY *pVidPnHWCaps
    )
{
    UNREFERENCED_PARAMETER(hAdapter);
    RtlZeroMemory(&pVidPnHWCaps->VidPnHWCaps, sizeof(pVidPnHWCaps->VidPnHWCaps));
    pVidPnHWCaps->VidPnHWCaps.DriverRotation     = 1;
    pVidPnHWCaps->VidPnHWCaps.DriverColorConvert = 1;
    return STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * PresentDisplayOnly (Fast Aligned 32-bit Blit + 0/90/180/270 Rotation)
 * ------------------------------------------------------------------------- */

static VOID
CopyRowAligned32(
    _Out_writes_bytes_(PixelCount * 4) volatile ULONG *Dst,
    _In_reads_bytes_(PixelCount * 4)   const ULONG    *Src,
    _In_                               ULONG           PixelCount
    )
{
    for (ULONG x = 0; x < PixelCount; x++) {
        Dst[x] = Src[x];
    }
}

static VOID
BlitRectRotated(
    _In_ PUCHAR                               FbVa,
    _In_ ULONG                                FbW,
    _In_ ULONG                                FbH,
    _In_ ULONG                                DstPitch,
    _In_ const UCHAR                         *SrcBase,
    _In_ ULONG                                SrcPitch,
    _In_ LONG                                 Left,
    _In_ LONG                                 Top,
    _In_ LONG                                 Right,
    _In_ LONG                                 Bottom,
    _In_ D3DKMDT_VIDPN_PRESENT_PATH_ROTATION  Rot
    )
{
    const ULONG dstStridePx = DstPitch / 4U;
    volatile ULONG *fb32    = (volatile ULONG *)FbVa;

    if (Rot == D3DKMDT_VPPR_ROTATE90) {
        /* Source is FbH x FbW (1280x720) -> Physical FbW x FbH (720x1280) */
        for (LONG y = Top; y < Bottom; y++) {
            const ULONG *srcRow = (const ULONG *)(SrcBase + (SIZE_T)y * SrcPitch);
            ULONG dstX = FbW - 1U - (ULONG)y;
            for (LONG x = Left; x < Right; x++) {
                fb32[(SIZE_T)(ULONG)x * dstStridePx + dstX] = srcRow[x];
            }
        }
    } else if (Rot == D3DKMDT_VPPR_ROTATE180) {
        for (LONG y = Top; y < Bottom; y++) {
            const ULONG *srcRow = (const ULONG *)(SrcBase + (SIZE_T)y * SrcPitch);
            ULONG dstY = FbH - 1U - (ULONG)y;
            volatile ULONG *dstRow = fb32 + (SIZE_T)dstY * dstStridePx;
            for (LONG x = Left; x < Right; x++) {
                dstRow[FbW - 1U - (ULONG)x] = srcRow[x];
            }
        }
    } else if (Rot == D3DKMDT_VPPR_ROTATE270) {
        /* Source is FbH x FbW (1280x720) -> Physical FbW x FbH (720x1280) */
        for (LONG y = Top; y < Bottom; y++) {
            const ULONG *srcRow = (const ULONG *)(SrcBase + (SIZE_T)y * SrcPitch);
            ULONG dstX = (ULONG)y;
            for (LONG x = Left; x < Right; x++) {
                ULONG dstY = FbH - 1U - (ULONG)x;
                fb32[(SIZE_T)dstY * dstStridePx + dstX] = srcRow[x];
            }
        }
    }
}

static BOOLEAN g_FirstPresentLogged = FALSE;

static NTSTATUS APIENTRY
RivaPresentDisplayOnly(
    _In_ CONST HANDLE               hAdapter,
    _In_ CONST DXGKARG_PRESENT_DISPLAYONLY *pPresent
    )
{
    PRIVA_WDDM_CTX ctx = (PRIVA_WDDM_CTX)hAdapter;
    if (!g_FirstPresentLogged) {
        g_FirstPresentLogged = TRUE;
        WriteDiagDword(L"DiagStep", 0x09);
        WriteDiagDword(L"DiagPresBpp", pPresent->BytesPerPixel);
        WriteDiagDword(L"DiagPresPitch", pPresent->Pitch);
    }

    if (ctx->FbVa == NULL || pPresent->pSource == NULL || !ctx->SourceVisible) {
        return STATUS_SUCCESS;
    }

    if (pPresent->BytesPerPixel < 4U) {
        return STATUS_INVALID_PARAMETER;
    }

    const ULONG fbW      = ctx->DisplayInfo.Width;
    const ULONG fbH      = ctx->DisplayInfo.Height;
    const ULONG dstPitch = ctx->DisplayInfo.Pitch;
    const ULONG srcPitch = pPresent->Pitch;
    const PUCHAR srcBase = (PUCHAR)pPresent->pSource;
    const D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot =
        pPresent->Flags.Rotate ? ctx->Rotation : D3DKMDT_VPPR_IDENTITY;

    __try {
        if (rot != D3DKMDT_VPPR_IDENTITY) {
            const ULONG srcW = (rot == D3DKMDT_VPPR_ROTATE180) ? fbW : fbH;
            const ULONG srcH = (rot == D3DKMDT_VPPR_ROTATE180) ? fbH : fbW;

            if (pPresent->NumMoves > 0 || pPresent->NumDirtyRects == 0 || pPresent->pDirtyRect == NULL) {
                BlitRectRotated(ctx->FbVa, fbW, fbH, dstPitch, srcBase, srcPitch,
                    0, 0, (LONG)srcW, (LONG)srcH, rot);
            } else {
                for (ULONG i = 0; i < pPresent->NumDirtyRects; i++) {
                    const RECT *r = &pPresent->pDirtyRect[i];
                    LONG left   = (r->left < 0) ? 0 : r->left;
                    LONG top    = (r->top < 0) ? 0 : r->top;
                    LONG right  = ((ULONG)r->right > srcW) ? (LONG)srcW : r->right;
                    LONG bottom = ((ULONG)r->bottom > srcH) ? (LONG)srcH : r->bottom;
                    if (right <= left || bottom <= top) continue;
                    BlitRectRotated(ctx->FbVa, fbW, fbH, dstPitch, srcBase, srcPitch,
                        left, top, right, bottom, rot);
                }
            }
            return STATUS_SUCCESS;
        }

        /* Identity (0 deg): Apply move rects first if requested */
        for (ULONG i = 0; i < pPresent->NumMoves; i++) {
            const D3DKMT_MOVE_RECT *mv = &pPresent->pMoves[i];
            LONG w = mv->DestRect.right - mv->DestRect.left;
            LONG h = mv->DestRect.bottom - mv->DestRect.top;
            if (w <= 0 || h <= 0) continue;
            if (mv->DestRect.left < 0 || mv->DestRect.top < 0 ||
                (ULONG)mv->DestRect.right > fbW || (ULONG)mv->DestRect.bottom > fbH) continue;
            if (mv->SourcePoint.x < 0 || mv->SourcePoint.y < 0 ||
                (ULONG)(mv->SourcePoint.x + w) > fbW || (ULONG)(mv->SourcePoint.y + h) > fbH) continue;

            if (mv->DestRect.top > mv->SourcePoint.y) {
                for (LONG y = h - 1; y >= 0; y--) {
                    volatile ULONG *dst = (volatile ULONG *)(ctx->FbVa + (SIZE_T)(mv->DestRect.top + y) * dstPitch + (SIZE_T)mv->DestRect.left * 4U);
                    const volatile ULONG *src = (const volatile ULONG *)(ctx->FbVa + (SIZE_T)(mv->SourcePoint.y + y) * dstPitch + (SIZE_T)mv->SourcePoint.x * 4U);
                    for (LONG x = 0; x < w; x++) dst[x] = src[x];
                }
            } else if (mv->DestRect.top < mv->SourcePoint.y) {
                for (LONG y = 0; y < h; y++) {
                    volatile ULONG *dst = (volatile ULONG *)(ctx->FbVa + (SIZE_T)(mv->DestRect.top + y) * dstPitch + (SIZE_T)mv->DestRect.left * 4U);
                    const volatile ULONG *src = (const volatile ULONG *)(ctx->FbVa + (SIZE_T)(mv->SourcePoint.y + y) * dstPitch + (SIZE_T)mv->SourcePoint.x * 4U);
                    for (LONG x = 0; x < w; x++) dst[x] = src[x];
                }
            } else if (mv->DestRect.left > mv->SourcePoint.x) {
                for (LONG y = 0; y < h; y++) {
                    volatile ULONG *dst = (volatile ULONG *)(ctx->FbVa + (SIZE_T)(mv->DestRect.top + y) * dstPitch + (SIZE_T)mv->DestRect.left * 4U);
                    const volatile ULONG *src = (const volatile ULONG *)(ctx->FbVa + (SIZE_T)(mv->SourcePoint.y + y) * dstPitch + (SIZE_T)mv->SourcePoint.x * 4U);
                    for (LONG x = w - 1; x >= 0; x--) dst[x] = src[x];
                }
            } else {
                for (LONG y = 0; y < h; y++) {
                    volatile ULONG *dst = (volatile ULONG *)(ctx->FbVa + (SIZE_T)(mv->DestRect.top + y) * dstPitch + (SIZE_T)mv->DestRect.left * 4U);
                    const volatile ULONG *src = (const volatile ULONG *)(ctx->FbVa + (SIZE_T)(mv->SourcePoint.y + y) * dstPitch + (SIZE_T)mv->SourcePoint.x * 4U);
                    for (LONG x = 0; x < w; x++) dst[x] = src[x];
                }
            }
        }

        /* Apply dirty rects */
        if (pPresent->NumDirtyRects > 0 && pPresent->pDirtyRect != NULL) {
            for (ULONG i = 0; i < pPresent->NumDirtyRects; i++) {
                const RECT *r = &pPresent->pDirtyRect[i];
                LONG left   = (r->left < 0) ? 0 : r->left;
                LONG top    = (r->top < 0) ? 0 : r->top;
                LONG right  = ((ULONG)r->right > fbW) ? (LONG)fbW : r->right;
                LONG bottom = ((ULONG)r->bottom > fbH) ? (LONG)fbH : r->bottom;
                if (right <= left || bottom <= top) continue;

                ULONG pxCount = (ULONG)(right - left);
                for (LONG y = top; y < bottom; y++) {
                    volatile ULONG *dst = (volatile ULONG *)(ctx->FbVa + (SIZE_T)y * dstPitch + (SIZE_T)left * 4U);
                    const ULONG    *src = (const ULONG *)(srcBase   + (SIZE_T)y * srcPitch + (SIZE_T)left * 4U);
                    CopyRowAligned32(dst, src, pxCount);
                }
            }
        } else {
            for (ULONG y = 0; y < fbH; y++) {
                volatile ULONG *dst = (volatile ULONG *)(ctx->FbVa + (SIZE_T)y * dstPitch);
                const ULONG    *src = (const ULONG *)(srcBase   + (SIZE_T)y * srcPitch);
                CopyRowAligned32(dst, src, fbW);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }

    return STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * DriverEntry
 * ------------------------------------------------------------------------- */

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WriteDiagDword(L"DiagStep", 0x01);

    KMDDOD_INITIALIZATION_DATA init;
    RtlZeroMemory(&init, sizeof(init));

    init.Version                                     = DXGKDDI_INTERFACE_VERSION_WIN8;
    init.DxgkDdiAddDevice                            = RivaAddDevice;
    init.DxgkDdiStartDevice                          = RivaStartDevice;
    init.DxgkDdiStopDevice                           = RivaStopDevice;
    init.DxgkDdiRemoveDevice                         = RivaRemoveDevice;
    init.DxgkDdiDispatchIoRequest                    = RivaDispatchIoRequest;
    init.DxgkDdiInterruptRoutine                     = RivaInterruptRoutine;
    init.DxgkDdiDpcRoutine                           = RivaDpcRoutine;
    init.DxgkDdiQueryChildRelations                  = RivaQueryChildRelations;
    init.DxgkDdiQueryChildStatus                     = RivaQueryChildStatus;
    init.DxgkDdiQueryDeviceDescriptor                = RivaQueryDeviceDescriptor;
    init.DxgkDdiSetPowerState                        = RivaSetPowerState;
    init.DxgkDdiResetDevice                          = RivaResetDevice;
    init.DxgkDdiUnload                               = RivaUnload;
    init.DxgkDdiQueryInterface                       = RivaQueryInterface;
    init.DxgkDdiQueryAdapterInfo                     = RivaQueryAdapterInfo;
    init.DxgkDdiSetPointerPosition                   = RivaSetPointerPosition;
    init.DxgkDdiSetPointerShape                      = RivaSetPointerShape;
    init.DxgkDdiIsSupportedVidPn                     = RivaIsSupportedVidPn;
    init.DxgkDdiRecommendFunctionalVidPn             = RivaRecommendFunctionalVidPn;
    init.DxgkDdiEnumVidPnCofuncModality              = RivaEnumVidPnCofuncModality;
    init.DxgkDdiSetVidPnSourceVisibility             = RivaSetVidPnSourceVisibility;
    init.DxgkDdiCommitVidPn                          = RivaCommitVidPn;
    init.DxgkDdiUpdateActiveVidPnPresentPath         = RivaUpdateActiveVidPnPresentPath;
    init.DxgkDdiRecommendMonitorModes                = RivaRecommendMonitorModes;
    init.DxgkDdiQueryVidPnHWCapability               = RivaQueryVidPnHWCapability;
    init.DxgkDdiPresentDisplayOnly                   = RivaPresentDisplayOnly;
    init.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = RivaStopDeviceAndReleasePostDisplayOwnership;
    init.DxgkDdiSystemDisplayEnable                  = RivaSystemDisplayEnable;
    init.DxgkDdiSystemDisplayWrite                   = RivaSystemDisplayWrite;

    NTSTATUS status = DxgkInitializeDisplayOnlyDriver(DriverObject, RegistryPath, &init);
    WriteDiagDword(L"DiagEntryStatus", (ULONG)status);
    return status;
}
