@echo off
set LOG=%~dp0adreno308_log.txt
echo === Adreno 308 Stage 1B (VBIF + Microcode + PM4 Ringbuffer) Check === > "%LOG%"
echo Timestamp: %DATE% %TIME% >> "%LOG%"
echo. >> "%LOG%"
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RIVA0308\0\Device Parameters" >> "%LOG%" 2>&1
echo. >> "%LOG%"
echo (Target: GpuScratch1=0x3085c0de, FenceVal=0x308fece1 or CacheFlushVal=0x308ca5e1, Stage1BPass=0x1) >> "%LOG%"
type "%LOG%"
echo.
echo [OK] Log tersimpan di: %LOG%
pause
