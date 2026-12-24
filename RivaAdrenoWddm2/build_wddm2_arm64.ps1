$ErrorActionPreference = "Stop"

$Root    = Split-Path -Parent $MyInvocation.MyCommand.Path
$ObjDir  = Join-Path $Root "obj\ARM64\Release"
$OutDir  = Join-Path $Root "out\ARM64\Release"
New-Item -ItemType Directory -Force -Path $ObjDir, $OutDir | Out-Null

$VcBase   = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC"
if (-not (Test-Path $VcBase)) { $VcBase = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC" }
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
$UmInc    = "$KitBase\Include\$ShVer\um"
$UcrtInc  = "$KitBase\Include\$ShVer\ucrt"
$VcInc    = "$VcBase\$VcVer\include"
$KmLib    = "$KitBase\Lib\$KitVer\km\arm64"
$UmLib    = "$KitBase\Lib\$ShVer\um\arm64"
$Inf2Cat  = "$KitBase\bin\$KitVer\x86\Inf2Cat.exe"
$SignTool = "$KitBase\bin\$ShVer\x64\signtool.exe"

Write-Host "[1/5] Compiling RivaAdrenoWddm2.c (ARM64 Full WDDM 2.0 KMD)..."
& $ClExe /nologo /c /kernel /W3 /Ox /Oi /GS- /Zc:wchar_t- /D_ARM64_ /DARM64 /D_WIN64 /DWINNT=1 /DNTDDI_VERSION=0x0A00000B /D_WIN32_WINNT=0x0A00 /DDXGKDDI_INTERFACE_VERSION=0x5023 `
    "/I$KmInc" "/I$KitShInc" "/I$ShInc" "/I$CrtInc" "/I$VcInc" `
    "/Fo$ObjDir\RivaAdrenoWddm2.obj" (Join-Path $Root "RivaAdrenoWddm2.c")
if ($LASTEXITCODE -ne 0) { throw "KMD cl.exe failed" }

Write-Host "[2/5] Linking RivaAdrenoWddm2.sys (ARM64)..."
& $LinkExe /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /MACHINE:ARM64 /ENTRY:DriverEntry /NODEFAULTLIB /MERGE:_TEXT=.text `
    "/LIBPATH:$KmLib" `
    "$ObjDir\RivaAdrenoWddm2.obj" displib.lib ntoskrnl.lib hal.lib libcntpr.lib BufferOverflowFastFailK.lib `
    "/OUT:$OutDir\RivaAdrenoWddm2.sys"
if ($LASTEXITCODE -ne 0) { throw "KMD link.exe failed" }

Write-Host "[3/5] Copying Mesa 26.2.0 ARM64 RivaAdrenoUmd.dll..."
$MesaUmd = "D:\mesa-riva\build-arm64\src\gallium\targets\d3d10umd\RivaAdrenoUmd.dll"
if (-not (Test-Path $MesaUmd)) { throw "Mesa RivaAdrenoUmd.dll not found at $MesaUmd" }
Copy-Item $MesaUmd (Join-Path $OutDir "RivaAdrenoUmd.dll") -Force

Write-Host "[4/5] Creating catalog & test-signing (SHA256)..."
Copy-Item (Join-Path $Root "RivaAdrenoWddm2.inf") (Join-Path $OutDir "RivaAdrenoWddm2.inf") -Force
& $Inf2Cat "/driver:$OutDir" /os:10_VB_ARM64
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed" }

$CertSubject = "WoA Riva Test Cert"
& $SignTool sign /v /s My /n $CertSubject /fd SHA256 "$OutDir\RivaAdrenoWddm2.sys"
if ($LASTEXITCODE -ne 0) { throw "SignTool .sys failed" }
& $SignTool sign /v /s My /n $CertSubject /fd SHA256 "$OutDir\RivaAdrenoUmd.dll"
if ($LASTEXITCODE -ne 0) { throw "SignTool .dll failed" }
& $SignTool sign /v /s My /n $CertSubject /fd SHA256 "$OutDir\rivaadrenowddm2.cat"
if ($LASTEXITCODE -ne 0) { throw "SignTool .cat failed" }

Write-Host "`n[+] RivaAdrenoWddm2 (Full WDDM 2.0 KMD + UMD ARM64) BUILD BERHASIL!"
Get-ChildItem $OutDir | Select-Object Name, Length
