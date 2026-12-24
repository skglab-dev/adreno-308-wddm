$ErrorActionPreference = "Stop"

$Root    = Split-Path -Parent $MyInvocation.MyCommand.Path
$ObjDir  = Join-Path $Root "obj\ARM64\Release"
$OutDir  = Join-Path $Root "out\ARM64\Release"
New-Item -ItemType Directory -Force -Path $ObjDir, $OutDir | Out-Null

$VcBase   = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC"
if (-not (Test-Path $VcBase)) { $VcBase = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC" }
$VcVer    = (Get-ChildItem $VcBase | Sort-Object Name -Descending | Select-Object -First 1).Name
$ClExe    = Join-Path $VcBase "$VcVer\bin\Hostx64\arm64\cl.exe"
$LinkExe  = Join-Path $VcBase "$VcVer\bin\Hostx64\arm64\link.exe"

$KitBase  = "C:\Program Files (x86)\Windows Kits\10"
$KitVer   = (Get-ChildItem "$KitBase\Include" | Where-Object { Test-Path (Join-Path $_.FullName "km\dispmprt.h") } | Sort-Object Name -Descending | Select-Object -First 1).Name
$ShVer    = (Get-ChildItem "$KitBase\Include" | Where-Object { Test-Path (Join-Path $_.FullName "shared\specstrings.h") } | Sort-Object Name -Descending | Select-Object -First 1).Name
$KmInc    = "$KitBase\Include\$KitVer\km"
$KitShInc = "$KitBase\Include\$KitVer\shared"
$CrtInc   = "$KitBase\Include\$KitVer\km\crt"
$ShInc    = "$KitBase\Include\$ShVer\shared"
$VcInc    = "$VcBase\$VcVer\include"
$KmLib    = "$KitBase\Lib\$KitVer\km\arm64"
$Inf2Cat  = "$KitBase\bin\$KitVer\x86\Inf2Cat.exe"
$SignTool = "$KitBase\bin\$ShVer\x64\signtool.exe"

Write-Host "[1/3] Compiling RivaAdrenoWddm.c (ARM64 WDDM KMDOD)..."
& $ClExe /nologo /c /kernel /W3 /Ox /Oi /GS- /Zc:wchar_t- /D_ARM64_ /DARM64 /D_WIN64 /DWINNT=1 /DNTDDI_VERSION=0x0A00000B /D_WIN32_WINNT=0x0A00 /DDXGKDDI_INTERFACE_VERSION=0x300E `
    "/I$KmInc" "/I$ShInc" "/I$KitShInc" "/I$CrtInc" "/I$VcInc" `
    "/Fo$ObjDir\RivaAdrenoWddm.obj" (Join-Path $Root "RivaAdrenoWddm.c")
if ($LASTEXITCODE -ne 0) { throw "cl.exe failed" }

Write-Host "[2/3] Linking RivaAdrenoWddm.sys (ARM64)..."
& $LinkExe /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /MACHINE:ARM64 /ENTRY:DriverEntry /NODEFAULTLIB /MERGE:_TEXT=.text `
    "/LIBPATH:$KmLib" `
    "$ObjDir\RivaAdrenoWddm.obj" displib.lib ntoskrnl.lib hal.lib libcntpr.lib BufferOverflowFastFailK.lib `
    "/OUT:$OutDir\RivaAdrenoWddm.sys"
if ($LASTEXITCODE -ne 0) { throw "link.exe failed" }

Write-Host "[3/3] Creating catalog & test-signing (SHA256)..."
Copy-Item (Join-Path $Root "RivaAdrenoWddm.inf") (Join-Path $OutDir "RivaAdrenoWddm.inf") -Force
& $Inf2Cat "/driver:$OutDir" /os:10_VB_ARM64
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed" }

$CertSubject = "WoA Riva FocalTech Test Cert"
& $SignTool sign /v /s My /n $CertSubject /fd SHA256 "$OutDir\RivaAdrenoWddm.sys"
& $SignTool sign /v /s My /n $CertSubject /fd SHA256 "$OutDir\rivaadrenowddm.cat"

Write-Host "`n[+] RivaAdrenoWddm.sys (WDDM KMDOD ARM64) BUILD BERHASIL!"
Get-ChildItem $OutDir | Select-Object Name, Length
