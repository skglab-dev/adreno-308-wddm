# Riva Adreno 308: catatan bring-up (17 Des 2026)

Status: perbaikan BELUM dikompilasi (tidak ada WDK di sini) dan BELUM diuji di perangkat.

## Yang diperbaiki
1. Offset register (cocok dengan a3xx.xml Linux): WAIT_IDLE_CLOCKS 0x033, RBBM_CTL 0x100, GPU_BUSY_MASKED 0x088.
2. Tulisan ke clock AON/GMEM/TIMER dihapus: tidak terdaftar untuk MSM8917 di clock-gcc-8952.c.
3. Init A306A seperti a3xx_hw_init: VBIF, UCHE, CP_DEBUG, queue threshold, BLKSZ ringbuffer.
4. DxgkCbNotifyInterrupt kini lewat DxgkCbSynchronizeExecution (wajib di IRQL interrupt).
5. VSync melaporkan alamat flip terakhir; blit dipindah ke DPC timer.
6. CP dihentikan sebelum ringbuffer dibebaskan; mapping milik OS tidak lagi di-unmap.

## Cara uji
Simpan akses ke mode recovery/BasicDisplay. Build, pasang, reboot, lalu:

    reg query HKLM\SYSTEM\CurrentControlSet\Services\RivaAdrenoWddm2\Parameters

| Hasil | Artinya |
|---|---|
| GpuGdscOn = 0 | power domain GPU tidak menyala |
| Scratch1 != 0x3085C0DE | CP tidak jalan: clock, microcode, atau fetch ringbuffer (cek SMMU) |
| Scratch1 benar, FenceVal != 0x308FECE1 | CP jalan, tulis memori gagal: curigai SMMU 0x1F00000 |
| GpuInitOk = 1 | PM4 hidup |
| DiagSyncStatus != 0 | interrupt tidak tersambung: cek DSDT (IRQ GPU = SPI 33, GSIV 65) |

Jika BootFailCount >= 2, driver sengaja menolak dimuat. Set ke 0 untuk mencoba lagi.

## Belum dikerjakan
- Interrupt GPU asli (ISR membaca RBBM_INT_0_STATUS) dan fence dari hardware. Fence sekarang masih palsu.
- CP_PROTECT sebelum menerima command dari user mode.
- UMD masih stub: belum ada akselerasi 3D.

## Progress 17 Des 2026 (verifikasi terhadap kernel source)
- Verifikasi a3xx_reg.h (LineageOS msm8937 lineage-19.1): offset WAIT_IDLE 0x033, RBBM_CTL 0x100, GPU_BUSY_MASKED 0x088 cocok.
- Verifikasi gcc-msm8916.c: register clock GPU ada di GCC 0x59018..0x59028, 0x31024, 0x31040, GDSC oxili di 0x5901c.
- Verifikasi adreno_a3xx.c: a306a_vbif = RR_QOS 0x3, OUT_RD/WR_LIM 0x10; CP_QUEUE_THRESHOLDS a306/a306a = 0x000E0602; UCHE_CACHE_MODE = 0x1; RBBM_AHB_CTL1 = 0xA6FFFFFF. Semua cocok dengan driver saat ini.
- Microcode: a3xx_microcode_load memuat PFP (addr 0) lalu PM4 (addr 0) dari index 1 (index 0 = versi), sama seperti driver.
- Catatan: clock branch GPU di GCC perlu dipastikan aktif lewat clock framework/DSDT; driver saat ini menulis langsung CBCR/GDSC.
- Build: WDK 10.0.28000.0 hanya punya km/, 10.0.26100.0 hanya punya shared/. Perlu gabung include dir km (28000) + shared (28000, lalu 26100).
- Build BERHASIL 17 Des 2026: `build_wddm2_arm64.ps1` (setelah urutan include KitShInc sebelum ShInc): RivaAdrenoWddm2.sys 39328 B, RivaAdrenoUmd.dll 3488 B, rivaadrenowddm2.cat tersigning "WoA Riva FocalTech Test Cert". Output di out\ARM64\Release\.
- Power management (17 Des 2026): `RivaSetPowerState` D0 -> InitAdreno308Hardware + restart timer VSync; D1-D3 -> batalkan timer, KeFlushQueuedDpcs, CleanupAdreno308Hardware; flag `GpuSuspended` mencegah init/cleanup ganda. `RivaResetDevice` kini cleanup+init+restart timer. Build ulang sukses.

## Soal UMD
github.com/freedreno/freedreno berisi alat reverse engineering dan contoh (fdre-a3xx berguna untuk tes clear/segitiga
pertama dari KMD). Driver a3xx yang dipelihara ada di Mesa (src/gallium/drivers/freedreno). Rencana d3d10umd + a3xx berisiko besar: D3D10 mewajibkan
geometry shader, yang tidak disediakan driver a3xx. Jalur yang lebih realistis adalah UMD D3D9
(feature level 9_x). Turnip (Vulkan) juga tidak mendukung a3xx.
