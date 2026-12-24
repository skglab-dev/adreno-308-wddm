/*
 * Qualcomm Adreno 308 (MSM8917 / Xiaomi Redmi 5A)
 * Stage 3A ARM64 User-Mode Display Driver (RivaAdrenoUmd.dll)
 *
 * Exports OpenAdapter10_2 & OpenAdapter10 so dxgkrnl validates the WDDM 2.0
 * adapter cleanly (unlocking Device Manager + dxdiag WDDM 2.0 + Task Manager GPU).
 * Returns DXGI_ERROR_UNSUPPORTED on D3D10/11 device creation so DWM safely uses WARP
 * until Stage 3B (Mesa d3d10umd + freedreno a3xx) replaces this DLL.
 */

#include <windows.h>

#ifndef DXGI_ERROR_UNSUPPORTED
#define DXGI_ERROR_UNSUPPORTED ((HRESULT)0x887A0004L)
#endif

BOOL WINAPI
DllMain(
    _In_ HINSTANCE hinstDLL,
    _In_ DWORD     fdwReason,
    _In_ LPVOID    lpvReserved
    )
{
    UNREFERENCED_PARAMETER(hinstDLL);
    UNREFERENCED_PARAMETER(fdwReason);
    UNREFERENCED_PARAMETER(lpvReserved);
    return TRUE;
}

HRESULT APIENTRY
OpenAdapter10_2(
    _Inout_ PVOID pOpenData
    )
{
    UNREFERENCED_PARAMETER(pOpenData);
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT APIENTRY
OpenAdapter10(
    _Inout_ PVOID pOpenData
    )
{
    UNREFERENCED_PARAMETER(pOpenData);
    return DXGI_ERROR_UNSUPPORTED;
}
