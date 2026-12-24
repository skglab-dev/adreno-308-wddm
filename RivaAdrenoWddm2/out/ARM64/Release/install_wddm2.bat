@echo off
setlocal
set LOG=%~dp0wddm2_log.txt
echo === Qualcomm Adreno 308 Full WDDM 2.0 (v2.0.0.19) Install & Check === > "%LOG%"
echo Timestamp: %DATE% %TIME% >> "%LOG%"
echo. >> "%LOG%"

echo [1/4] Menyiapkan C:\RivaLog, mengimpor sertifikat, dan menghapus driver GPU lama...
if not exist "C:\RivaLog" mkdir "C:\RivaLog" >nul 2>&1
icacls "C:\RivaLog" /grant Everyone:(OI)(CI)F /T >nul 2>&1
del /f /q "C:\RivaLog\RivaUmd.log" >nul 2>&1
del /f /q "C:\Windows\Temp\RivaUmd.log" >nul 2>&1

certutil -addstore -f Root "%~dp0WoARivaTestCert.cer" >nul 2>&1
certutil -addstore -f TrustedPublisher "%~dp0WoARivaTestCert.cer" >nul 2>&1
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

reg delete "HKLM\SYSTEM\CurrentControlSet\Services\RivaAdrenoWddm2\Parameters" /f >nul 2>&1

echo [2/4] Scan ulang hardware ACPI\RIVA0308...
pnputil /scan-devices >> "%LOG%" 2>&1

echo [3/4] Menginstall RivaAdrenoWddm2.inf (Full WDDM 2.0 v2.0.0.19)...
pnputil /add-driver "%~dp0RivaAdrenoWddm2.inf" /install >> "%LOG%" 2>&1

echo [4/4] Menunggu 10 detik untuk DWM & dxgkrnl lalu mengumpulkan log...
timeout /t 10 /nobreak >nul

echo. >> "%LOG%"
echo --- RivaAdrenoWddm2 Parameters (Diag) --- >> "%LOG%"
reg query "HKLM\SYSTEM\CurrentControlSet\Services\RivaAdrenoWddm2\Parameters" >> "%LOG%" 2>&1

echo. >> "%LOG%"
echo --- RivaAdrenoUmd.dll Check --- >> "%LOG%"
dir "C:\Windows\System32\RivaAdrenoUmd.dll" >> "%LOG%" 2>&1

echo. >> "%LOG%"
echo --- C:\RivaLog\RivaUmd.log --- >> "%LOG%"
if exist "C:\RivaLog\RivaUmd.log" (
  type "C:\RivaLog\RivaUmd.log" >> "%LOG%" 2>&1
) else (
  echo (tidak ada C:\RivaLog\RivaUmd.log) >> "%LOG%"
)

echo. >> "%LOG%"
echo --- Display Class Devices --- >> "%LOG%"
pnputil /enum-devices /class Display >> "%LOG%" 2>&1

echo. >> "%LOG%"
echo --- Recent Application Errors (dwm.exe / crash) --- >> "%LOG%"
powershell -NoProfile -Command ^
  "$since = (Get-Date).AddMinutes(-3); " ^
  "Get-WinEvent -FilterHashtable @{LogName='Application'; Level=2; StartTime=$since} -MaxEvents 10 -ErrorAction SilentlyContinue | Format-Table TimeCreated, Id, ProviderName, Message -Wrap" >> "%LOG%" 2>&1

echo.
echo Selesai! Log tersimpan di: %LOG%
pause
