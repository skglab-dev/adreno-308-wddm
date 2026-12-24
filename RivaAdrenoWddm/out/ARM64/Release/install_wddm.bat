@echo off
setlocal
set LOG=%~dp0wddm_log.txt
echo === RivaAdrenoWddm v1.0.0.4 Install & Check === > "%LOG%"
echo Timestamp: %DATE% %TIME% >> "%LOG%"
echo. >> "%LOG%"

echo [1/4] Membersihkan device & driver lama (termasuk sisa file terhapus)...
pnputil /remove-device "ACPI\RIVA0308\0" >> "%LOG%" 2>&1

powershell -NoProfile -Command ^
  "$pkgs = pnputil /enum-drivers | Out-String; " ^
  "$blocks = $pkgs -split '(\r?\n){2,}'; " ^
  "foreach ($b in $blocks) { " ^
  "  if (($b -match 'rivaadreno' -or $b -match 'Qualcomm Adreno 308') -and $b -match 'oem\d+\.inf') { " ^
  "    $oem = $Matches[0]; " ^
  "    Write-Host \"Menghapus driver lama: $oem\"; " ^
  "    pnputil /delete-driver $oem /uninstall /force " ^
  "  } " ^
  "}" >> "%LOG%" 2>&1

reg delete "HKLM\SYSTEM\CurrentControlSet\Services\RivaAdrenoWddm\Parameters" /f >nul 2>&1

echo [2/4] Scan ulang hardware ACPI\RIVA0308...
pnputil /scan-devices >> "%LOG%" 2>&1

echo [3/4] Menginstall RivaAdrenoWddm.inf v1.0.0.4...
pnputil /add-driver "%~dp0RivaAdrenoWddm.inf" /install >> "%LOG%" 2>&1

echo [4/4] Mengecek status Display Adapters dan Diagnostik...
echo. >> "%LOG%"
echo --- RivaAdrenoWddm Parameters (Diag) --- >> "%LOG%"
reg query "HKLM\SYSTEM\CurrentControlSet\Services\RivaAdrenoWddm\Parameters" >> "%LOG%" 2>&1
echo. >> "%LOG%"
echo --- Display Class Devices --- >> "%LOG%"
pnputil /enum-devices /class Display >> "%LOG%" 2>&1
echo. >> "%LOG%"
echo --- Recent System / PnP Events (Last 3 min) --- >> "%LOG%"
powershell -NoProfile -Command ^
  "$since = (Get-Date).AddMinutes(-3); " ^
  "Get-WinEvent -FilterHashtable @{LogName='System'; StartTime=$since} -MaxEvents 20 -ErrorAction SilentlyContinue | Format-Table TimeCreated, Id, LevelDisplayName, ProviderName, Message -Wrap" >> "%LOG%" 2>&1

echo.
echo Selesai! Log tersimpan di: %LOG%
pause
