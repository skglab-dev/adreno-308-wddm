# Qualcomm Adreno 308 Full WDDM 2.0 Driver — Xiaomi Redmi 5A (`riva` / MSM8917)

Dokumentasi teknis arsitektur, hasil analisa log `wddm2_log.txt`, dan perbaikan bug **blank hitam** pada driver GPU **Full WDDM 2.0** (`RivaAdrenoWddm2.sys` + `RivaAdrenoUmd.dll`) untuk **Windows 11 ARM64** di **Xiaomi Redmi 5A (`riva`, Qualcomm Snapdragon 425 / MSM8917, Adreno 308)**.

---

## 1. Ringkasan Status Hardware & Software

| Komponen | Status | Detail |
| :--- | :--- | :--- |
| **ACPI Device** | ✅ Terdeteksi | `ACPI\RIVA0308\0` (`0x01C00000` KGSL 3D0, `0x01859000` OXILI GCC, IRQ 65) |
| **Adreno 308 3D Bring-up** | ✅ 100% Jalan | `GpuGdscOn=1`, `GpuSmmuVote=0x300e`, microcode `a300_pfp` + `a300_pm4`, PM4 ringbuffer & DMA fence aktif (`GpuScratch1=0x3085c0de`, `GpuFenceVal=0x308fece1`, `GpuFlushVal=0x308ca5e1`, `GpuInitOk=1`) |
| **KMD (`RivaAdrenoWddm2.sys`)** | ✅ `v2.0.0.9` | Full WDDM 2.0 (`DXGKDDI_INTERFACE_VERSION_WDDM2_0 = 0x5023`, Physical Mode, 2 GPU Nodes: `3D` + `Copy/Paging`, 512 MB Aperture Segment, Self-Healing Boot Guard) |
| **UMD (`RivaAdrenoUmd.dll`)** | ✅ Mesa `26.2.0` ARM64 | Gallium `d3d10umd` native ARM64 (`/MT` static CRT), mendukung WDDM `CreateContextCb`, `AllocateCb` (Primary), `SetDisplayModeCb`, `PresentCb`, dan `RIVA_ESCAPE_PRESENT` scanout bridge |
| **Fallback Aman (KMDOD)** | ✅ `v1.0.0.7` | Display-only driver (`RivaAdrenoWddm.sys`) tetap disimpan terpisah untuk rollback cepat |

---

## 2. Analisa Root Cause Blank Hitam (`wddm2_log.txt` v2.0.0.8)

Dari hasil log perangkat (`wddm2_log.txt`) saat menginstall `v2.0.0.8`:

```text
DiagStep       = 0x4
GpuInitOk      = 0x1       (Adreno 308 PM4 + DMA fence 100% sukses)
DiagPacOk      = 0x1       (PhysicalAdapterCaps OK)
DiagCreateDev  = 0x1       (dxgkrnl berhasil membuat DxgkDevice)
DiagCreateCtx  = 0x1       (dxgkrnl berhasil membuat DxgkContext)
DiagQaiType    = 0x19      (25 = DXGKQAITYPE_ADAPTERPERFDATA)
DiagCallMask   = 0xd       (biner: 1101 -> hanya Bit 0, 2, 3)
RivaUmd.log    = TIDAK TERBUAT (padahal RivaAdrenoUmd.dll ada di System32)
```

### Makna `DiagCallMask = 0xD`:
- **Dipanggil:** `IsSupportedVidPn` (Bit 0), `RecommendMonitorModes` (Bit 2), `EnumVidPnCofuncModality` (Bit 3).
- **TIDAK PERNAH dipanggil:** `CommitVidPn` (Bit 4), `SetVidPnSourceVisibility` (Bit 5), `SetVidPnSourceAddress` (Bit 6), `CreateAllocation` (Bit 9), `Present` (Bit 13), `Escape` (Bit 14).

### 4 Penyebab Utama (Root Causes) yang Ditemukan:

1. **`UserModeDriverName` di INF hanya berisi 1 entry (`RivaAdrenoUmd.dll`) — FATAL**
   - Di arsitektur WDDM, registry `UserModeDriverName` (`REG_MULTI_SZ`) diindeks berdasarkan versi Direct3D:
     - Index `[0]` = Direct3D 9
     - Index `[1]` = Direct3D 10
     - **Index `[2]` = Direct3D 11 (dipakai oleh `dwm.exe` / Desktop Window Manager!)**
     - Index `[3]` = Direct3D 11.1 / 12
   - Karena `v2.0.0.8` hanya menulis 1 string, **`d3d11.dll` di dalam `dwm.exe` membaca string kosong di index `[2]`** sehingga **`RivaAdrenoUmd.dll` tidak pernah diload sama sekali**. Akibatnya `dwm.exe` gagal membuat D3D11 device, tidak pernah membuat Primary Surface, dan `dxgkrnl` tidak pernah memanggil `CommitVidPn` → **layar blank hitam**.

2. **ACL `PnpLockdown = 1` pada `RivaAdrenoUmd.dll` tanpa izin AppContainer**
   - Dengan `PnpLockdown = 1`, file yang dicopy INF ke `System32` perlu section `[RivaWddm2_UmdFiles.security]` yang memberi izin Read+Execute ke AppContainer (`AC` dan `S-1-15-2-2`) agar `dwm.exe` dan proses UWP bisa meload DLL tersebut.

3. **Kontrak WDDM Primary / Present belum lengkap di Mesa `d3d10umd` bawaan**
   - Mesa `d3d10umd` bawaan awalnya ditulis untuk `D3D_DRIVER_TYPE_SOFTWARE`, bukan WDDM hardware runtime (`dwm.exe`):
     - `CreateDevice` tidak memanggil `pfnCreateContextCb` untuk membuat WDDM context.
     - `CreateResource` dengan `pPrimaryDesc != NULL` tidak memanggil `pfnAllocateCb` untuk mendaftarkan Primary Surface ke `dxgkrnl`.
     - `_SetDisplayMode` hanya mengembalikan `S_OK` tanpa memanggil `pfnSetDisplayModeCb`.
     - `_Present` tidak memanggil `pDXGIBaseCallbacks->pfnPresentCb`.
   - Di sisi KMD (`RivaCreateAllocation`), `ai->Flags.Primary` dan `ai->VidPnSourceId` belum diset ketika UMD meminta alokasi Primary.

4. **Konfigurasi Scheduler & Logging DWM**
   - `EnablePreemption = 0` di `HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\Scheduler` dan `LoadOrderGroup = Video` belum ditambahkan di INF.
   - `dwm.exe` berjalan sebagai `Window Manager\DWM-1` yang sering tidak punya izin tulis ke `C:\Windows\Temp`, sehingga log UMD dipindahkan ke `C:\RivaLog\RivaUmd.log` (dengan izin `Everyone:F`).

---

## 3. Perbaikan di `v2.0.0.9`

### A. `RivaAdrenoWddm2.inf`
- Mengubah `UserModeDriverName` menjadi **4 entry**:
  ```ini
  HKR,, UserModeDriverName, %REG_MULTI_SZ%, RivaAdrenoUmd.dll, RivaAdrenoUmd.dll, RivaAdrenoUmd.dll, RivaAdrenoUmd.dll
  ```
- Menambahkan `[RivaWddm2_UmdFiles.security]` dengan SDDL:
  `"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGX;;;BU)(A;;GRGX;;;AC)(A;;GRGX;;;S-1-15-2-2)"`
- Menambahkan `EnablePreemption = 0` dan `LoadOrderGroup = Video`.

### B. Mesa `26.2.0` ARM64 UMD (`RivaAdrenoUmd.dll`)
- **`Device.cpp`**: Memanggil `pfnCreateContextCb` (Node 0) saat `CreateDevice` dan `pfnDestroyContextCb` saat `DestroyDevice`.
- **`Resource.cpp`**: Saat `CreateResource` dipanggil dengan `pCreateResource->pPrimaryDesc != NULL`, memanggil `pfnAllocateCb` dengan `Flags.Primary = 1` dan struct `RIVA_ALLOC_DESC` (32 byte fixed-layout) lalu membebaskannya via `pfnDeallocateCb` saat `DestroyResource`.
- **`DxgiFns.cpp`**:
  - `_SetDisplayMode` memanggil `pfnSetDisplayModeCb` dengan handle Primary allocation.
  - `_Present` mem-flush Gallium `softpipe`, mem-blit framebuffer langsung ke `0x90000000` via `RIVA_ESCAPE_PRESENT` (`D3DKMTEscape`), lalu memanggil `pDXGIBaseCallbacks->pfnPresentCb` agar `dxgkrnl` / `dwm.exe` menyelesaikan flip WDDM.
- **`Adapter.cpp`**: Mengarahkan `RivaUmdTrace` ke `C:\RivaLog\RivaUmd.log` untuk memverifikasi setiap tahap dari `OpenAdapter10_2` hingga `_Present`.

### C. KMD (`RivaAdrenoWddm2.sys`)
- Menambahkan parsing `RIVA_ALLOC_DESC` (Magic `0x52414C43`) di `RivaCreateAllocation`.
- Mengeset `ai->Flags.Primary = 1`, `ai->VidPnSourceId`, serta mencatat `DiagPrimaryAlloc = 1` saat Primary Surface dibuat.
- Tetap mempertahankan **Self-Healing Boot Guard**: jika 2 kali boot gagal sebelum scanout pertama, driver otomatis menolak load (`DiagBootGuardTripped = 1`) sehingga Windows aman kembali ke `Microsoft Basic Display Driver`.

---

## 5. Update `v2.0.0.10` (Analisa `RivaUmd.log` dari `v2.0.0.9`)

Di `v2.0.0.9`, **`RivaAdrenoUmd.dll` sudah berhasil diload** oleh `dwm.exe` (`pid=436`), `Explorer.EXE` (`pid=2064`), dan `TextInputHost.exe` (`pid=4444`):

```text
DiagCallMask = 0x8d (IsSupportedVidPn, RecommendMonitorModes, EnumVidPnCofuncModality, ControlInterrupt)
124x OpenAdapter10_2: called
124x OpenAdapterCommon: d3d10_create_screen OK
 62x GetCaps: Type=130 Size=4   (D3D11DDICAPS_3DPIPELINESUPPORT)
 41x CreateDevice: CreateContextCb OK
```

Namun `CreateResource: PRIMARY`, `_SetDisplayMode`, dan `_Present` belum pernah dipanggil karena 2 bug di Mesa `d3d10umd`:

1. **`CreateDevice` mengembalikan `DXGI_STATUS_NO_REDIRECTION`** (`Device.cpp`), yang melarang DXGI memakai shared resource presentation path dengan `dwm.exe` dan membuat `Explorer.EXE` / `TextInputHost.exe` crash `0xc000027b` di `Windows.UI.Xaml.dll`.
2. **`GetCaps(Type=130)` (`D3D11DDICAPS_3DPIPELINESUPPORT`) mengembalikan `0`**, sehingga runtime D3D11 tidak melihat dukungan pipeline `10_0`.

### Perbaikan `v2.0.0.10`:
- **`Device.cpp`**: `CreateDevice` sekarang mengembalikan `S_OK` (redirection ON).
- **`Adapter.cpp`**: `GetCaps(D3D11DDICAPS_3DPIPELINESUPPORT)` sekarang mengembalikan `D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_0)`.
- **`Resource.cpp`**: Menambahkan log `CreateResource: UNSUPPORTED ...` jika ada format/bind flag yang ditolak oleh `softpipe`.

---

## 4. Cara Install & Cek Log di Redmi 5A

1. Copy seluruh isi folder `out\ARM64\Release\` ke Redmi 5A (misalnya `C:\Wddm2\`).
2. Jalankan **`install_wddm2.bat`** (klik kanan → **Run as Administrator**).
3. Script akan otomatis:
   - Membuat `C:\RivaLog` dengan izin `Everyone:F`,
   - Mengimpor `WoARivaTestCert.cer` ke `Root` & `TrustedPublisher`,
   - Menghapus paket driver GPU lama,
   - Menginstall `RivaAdrenoWddm2.inf` (`v2.0.0.9`),
   - Menyimpan seluruh hasil diagnosa KMD + UMD + Event Log ke **`wddm2_log.txt`**.

### Rollback Aman (Jika Layar Masih Blank)
- Cukup **restart paksa 2 kali** → Self-Healing Boot Guard otomatis menonaktifkan `RivaAdrenoWddm2.sys` dan Windows kembali tampil dengan Basic Display Driver, lalu kirimkan file `wddm2_log.txt` (dan `C:\RivaLog\RivaUmd.log`) untuk analisa lanjutan.
