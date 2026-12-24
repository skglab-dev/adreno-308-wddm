# Qualcomm Adreno 308 (MSM8917 / Xiaomi Redmi 5A) — Windows 11 ARM64 WDDM Driver

Open-source **Windows 11 ARM64** GPU driver experiments and working bring-up for **Qualcomm Adreno 308** (Snapdragon 425 / MSM8917, `ACPI\RIVA0308`) on **Xiaomi Redmi 5A (`riva`)**.

## Repository Structure

| Folder | Description |
| :--- | :--- |
| **`RivaAdrenoWddm2/`** | **Full WDDM 2.0 Render + Display KMD** (`v2.0.0.19`, `DxgkInitialize`, Physical Mode `0x5023`, 2 nodes: `3D` + `Copy/Paging`, 512 MB aperture segment, Self-Healing Boot Guard) + Mesa `26.2.0` ARM64 UMD (`RivaAdrenoUmd.dll`). Includes documentation [ADRENO308_WDDM2_RIVA.md](RivaAdrenoWddm2/ADRENO308_WDDM2_RIVA.md) and signed ARM64 binaries in `out/ARM64/Release/`. |
| **`RivaAdrenoWddm/`** | **WDDM 1.2 Display-Only (KMDOD) Fallback Driver** (`v1.0.0.7`). Verified working on Redmi 5A (`720x1280` live desktop + 4-way display rotation). |
| **`RivaAdreno308/`** | **Stage 1 / 1B Hardware Bring-up Driver** (OXILI GDSC, clocks, SMMU vote, `a300_pfp` + `a300_pm4` microcode, PM4 ringbuffer & DMA fence test). |
| **`mesa-d3d10umd-riva/`** | Modified **Mesa `26.2.0` `d3d10umd`** source files built natively for ARM64 (`Adapter.cpp`, `Device.cpp`, `DxgiFns.cpp`, `Resource.cpp`, `State.h`, `d3d10_gdi.c`, `build_mesa_umd.bat`). |

## Hardware Bring-up Status (Verified on Redmi 5A)
- **OXILI GDSC & Clocks:** `GpuGdscOn=0x1`, `GpuSmmuVote=0x300e`
- **Adreno 308 Microcode & PM4 Ringbuffer:** `GpuScratch1=0x3085c0de`, `GpuFenceVal=0x308fece1`, `GpuFlushVal=0x308ca5e1`, `GpuInitOk=0x1`
- **Full WDDM 2.0 + Mesa `26.2.0` UMD:**
  - `dwm.exe`, `Explorer.EXE`, `TextInputHost.exe` all load `RivaAdrenoUmd.dll` with zero crashes.
  - `CreateContextCb`, `AllocateCb` (shared/primary), `OpenResource`, `pfnPresentCb`, and `pfnEscapeCb` all return `0x00000000`.
  - Live Windows 11 Bloom wallpaper & desktop icons displayed on Redmi 5A (`v2.0.0.17`).
  - `v2.0.0.19` adds full-screen render target scanout hook in `Flush()` and smart fallback in `_Present()`.
