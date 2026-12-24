@echo off
set PATH=D:\tools\winflexbison;%PATH%
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" x64_arm64
set "INCLUDE=C:\Program Files (x86)\Windows Kits\10\Include\10.0.28000.0\um;C:\Program Files (x86)\Windows Kits\10\Include\10.0.28000.0\shared;%INCLUDE%"
ninja -C D:\mesa-riva\build-arm64 -f build-noregen.ninja

