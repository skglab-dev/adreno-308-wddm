@echo off
title Uninstall RivaAdrenoWddm2 Offline (Drive F:)
echo [1/3] Menghapus oem6.inf dari F:\ secara offline via DISM...
dism /Image:F:\ /Remove-Driver /Driver:oem6.inf
if errorlevel 1 (
  echo [!] Gagal hapus oem6.inf. Pastikan klik kanan - Run as Administrator!
  pause
  exit /b 1
)

echo [2/3] Menghapus F:\Windows\System32\RivaAdrenoUmd.dll jika masih tersisa...
if exist "F:\Windows\System32\RivaAdrenoUmd.dll" del /f /q "F:\Windows\System32\RivaAdrenoUmd.dll"

echo [3/3] Selesai! Driver GPU lama sudah dihapus dari F:\.
echo Sekarang Windows akan kembali memakai Microsoft Basic Display Driver saat boot.
pause
