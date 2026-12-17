// dwmapi.dll HiJack Project

#include <windows.h>
#include <cstring>
#include <cwchar>

#include "../ProxyCommon/SiblingPath.h"

// Every export is a forwarder to the REAL system dwmapi.dll, by absolute path.
//
// Do NOT forward by bare module name ("DWMAPI.Func"): dwmapi is not a KnownDLL,
// so the loader resolves "DWMAPI" through the normal search order, finds THIS
// proxy in the Steam root (application directory first) and forwards to itself.
// The export then never resolves (GetProcAddress fails with ERROR_BAD_EXE_FORMAT,
// 193) and any module that imports dwmapi from the Steam root fails to load.
// Steam 11.34.72.15 made steamui.dll import DwmSetWindowAttribute, which turned
// that into "Failed to load steamui.dll" at startup.
//
// ponytail: assumes Windows lives in C:\Windows (the usual case). A forwarder
// string is fixed at link time and cannot expand %SystemRoot%; if a machine ever
// needs another root, change this one macro (or switch to dynamic stubs, which
// need MASM for the x64 jump thunks).
#define DWMAPI_REAL "C:\\Windows\\System32\\dwmapi."

#pragma comment(linker, "/EXPORT:DllCanUnloadNow=" DWMAPI_REAL "DllCanUnloadNow,@111")
#pragma comment(linker, "/EXPORT:DllGetClassObject=" DWMAPI_REAL "DllGetClassObject,@115")
#pragma comment(linker, "/EXPORT:DwmAttachMilContent=" DWMAPI_REAL "DwmAttachMilContent,@116")
#pragma comment(linker, "/EXPORT:DwmDefWindowProc=" DWMAPI_REAL "DwmDefWindowProc,@117")
#pragma comment(linker, "/EXPORT:DwmDetachMilContent=" DWMAPI_REAL "DwmDetachMilContent,@118")
#pragma comment(linker, "/EXPORT:DwmEnableBlurBehindWindow=" DWMAPI_REAL "DwmEnableBlurBehindWindow,@119")
#pragma comment(linker, "/EXPORT:DwmEnableComposition=" DWMAPI_REAL "DwmEnableComposition,@102")
#pragma comment(linker, "/EXPORT:DwmEnableMMCSS=" DWMAPI_REAL "DwmEnableMMCSS,@120")
#pragma comment(linker, "/EXPORT:DwmExtendFrameIntoClientArea=" DWMAPI_REAL "DwmExtendFrameIntoClientArea,@121")
#pragma comment(linker, "/EXPORT:DwmFlush=" DWMAPI_REAL "DwmFlush,@122")
#pragma comment(linker, "/EXPORT:DwmGetColorizationColor=" DWMAPI_REAL "DwmGetColorizationColor,@123")
#pragma comment(linker, "/EXPORT:DwmGetCompositionTimingInfo=" DWMAPI_REAL "DwmGetCompositionTimingInfo,@125")
#pragma comment(linker, "/EXPORT:DwmGetGraphicsStreamClient=" DWMAPI_REAL "DwmGetGraphicsStreamClient,@126")
#pragma comment(linker, "/EXPORT:DwmGetGraphicsStreamTransformHint=" DWMAPI_REAL "DwmGetGraphicsStreamTransformHint,@129")
#pragma comment(linker, "/EXPORT:DwmGetTransportAttributes=" DWMAPI_REAL "DwmGetTransportAttributes,@130")
#pragma comment(linker, "/EXPORT:DwmGetUnmetTabRequirements=" DWMAPI_REAL "DwmGetUnmetTabRequirements,@133")
#pragma comment(linker, "/EXPORT:DwmGetWindowAttribute=" DWMAPI_REAL "DwmGetWindowAttribute,@134")
#pragma comment(linker, "/EXPORT:DwmInvalidateIconicBitmaps=" DWMAPI_REAL "DwmInvalidateIconicBitmaps,@149")
#pragma comment(linker, "/EXPORT:DwmIsCompositionEnabled=" DWMAPI_REAL "DwmIsCompositionEnabled,@188")
#pragma comment(linker, "/EXPORT:DwmModifyPreviousDxFrameDuration=" DWMAPI_REAL "DwmModifyPreviousDxFrameDuration,@189")
#pragma comment(linker, "/EXPORT:DwmQueryThumbnailSourceSize=" DWMAPI_REAL "DwmQueryThumbnailSourceSize,@190")
#pragma comment(linker, "/EXPORT:DwmRegisterThumbnail=" DWMAPI_REAL "DwmRegisterThumbnail,@191")
#pragma comment(linker, "/EXPORT:DwmRenderGesture=" DWMAPI_REAL "DwmRenderGesture,@192")
#pragma comment(linker, "/EXPORT:DwmSetDxFrameDuration=" DWMAPI_REAL "DwmSetDxFrameDuration,@193")
#pragma comment(linker, "/EXPORT:DwmSetIconicLivePreviewBitmap=" DWMAPI_REAL "DwmSetIconicLivePreviewBitmap,@194")
#pragma comment(linker, "/EXPORT:DwmSetIconicThumbnail=" DWMAPI_REAL "DwmSetIconicThumbnail,@195")
#pragma comment(linker, "/EXPORT:DwmSetPresentParameters=" DWMAPI_REAL "DwmSetPresentParameters,@196")
#pragma comment(linker, "/EXPORT:DwmSetWindowAttribute=" DWMAPI_REAL "DwmSetWindowAttribute,@197")
#pragma comment(linker, "/EXPORT:DwmShowContact=" DWMAPI_REAL "DwmShowContact,@198")
#pragma comment(linker, "/EXPORT:DwmTetherContact=" DWMAPI_REAL "DwmTetherContact,@199")
#pragma comment(linker, "/EXPORT:DwmTetherTextContact=" DWMAPI_REAL "DwmTetherTextContact,@156")
#pragma comment(linker, "/EXPORT:DwmTransitionOwnedWindow=" DWMAPI_REAL "DwmTransitionOwnedWindow,@200")
#pragma comment(linker, "/EXPORT:DwmUnregisterThumbnail=" DWMAPI_REAL "DwmUnregisterThumbnail,@201")
#pragma comment(linker, "/EXPORT:DwmUpdateThumbnailProperties=" DWMAPI_REAL "DwmUpdateThumbnailProperties,@202")
#pragma comment(linker, "/EXPORT:DwmpAllocateSecurityDescriptor=" DWMAPI_REAL "DwmpAllocateSecurityDescriptor,@136")
#pragma comment(linker, "/EXPORT:DwmpDxGetWindowSharedSurface=" DWMAPI_REAL "DwmpDxGetWindowSharedSurface,@100")
#pragma comment(linker, "/EXPORT:DwmpDxUpdateWindowSharedSurface=" DWMAPI_REAL "DwmpDxUpdateWindowSharedSurface,@101")
#pragma comment(linker, "/EXPORT:DwmpDxgiIsThreadDesktopComposited=" DWMAPI_REAL "DwmpDxgiIsThreadDesktopComposited,@128")
#pragma comment(linker, "/EXPORT:DwmpEnableDDASupport=" DWMAPI_REAL "DwmpEnableDDASupport,@143")
#pragma comment(linker, "/EXPORT:DwmpFreeSecurityDescriptor=" DWMAPI_REAL "DwmpFreeSecurityDescriptor,@137")
#pragma comment(linker, "/EXPORT:DwmpGetColorizationParameters=" DWMAPI_REAL "DwmpGetColorizationParameters,@127")
#pragma comment(linker, "/EXPORT:DwmpRenderFlick=" DWMAPI_REAL "DwmpRenderFlick,@135")
#pragma comment(linker, "/EXPORT:DwmpSetColorizationParameters=" DWMAPI_REAL "DwmpSetColorizationParameters,@131")
#pragma comment(linker, "/EXPORT:DwmpUpdateProxyWindowForCapture=" DWMAPI_REAL "DwmpUpdateProxyWindowForCapture,@183")
#pragma comment(linker, "/EXPORT:#103=" DWMAPI_REAL "#103,@103,NONAME")
#pragma comment(linker, "/EXPORT:#104=" DWMAPI_REAL "#104,@104,NONAME")
#pragma comment(linker, "/EXPORT:#105=" DWMAPI_REAL "#105,@105,NONAME")
#pragma comment(linker, "/EXPORT:#106=" DWMAPI_REAL "#106,@106,NONAME")
#pragma comment(linker, "/EXPORT:#107=" DWMAPI_REAL "#107,@107,NONAME")
#pragma comment(linker, "/EXPORT:#108=" DWMAPI_REAL "#108,@108,NONAME")
#pragma comment(linker, "/EXPORT:#109=" DWMAPI_REAL "#109,@109,NONAME")
#pragma comment(linker, "/EXPORT:#110=" DWMAPI_REAL "#110,@110,NONAME")
#pragma comment(linker, "/EXPORT:#112=" DWMAPI_REAL "#112,@112,NONAME")
#pragma comment(linker, "/EXPORT:#113=" DWMAPI_REAL "#113,@113,NONAME")
#pragma comment(linker, "/EXPORT:#114=" DWMAPI_REAL "#114,@114,NONAME")
#pragma comment(linker, "/EXPORT:#124=" DWMAPI_REAL "#124,@124,NONAME")
#pragma comment(linker, "/EXPORT:#132=" DWMAPI_REAL "#132,@132,NONAME")
#pragma comment(linker, "/EXPORT:#138=" DWMAPI_REAL "#138,@138,NONAME")
#pragma comment(linker, "/EXPORT:#139=" DWMAPI_REAL "#139,@139,NONAME")
#pragma comment(linker, "/EXPORT:#140=" DWMAPI_REAL "#140,@140,NONAME")
#pragma comment(linker, "/EXPORT:#141=" DWMAPI_REAL "#141,@141,NONAME")
#pragma comment(linker, "/EXPORT:#142=" DWMAPI_REAL "#142,@142,NONAME")
#pragma comment(linker, "/EXPORT:#144=" DWMAPI_REAL "#144,@144,NONAME")
#pragma comment(linker, "/EXPORT:#145=" DWMAPI_REAL "#145,@145,NONAME")
#pragma comment(linker, "/EXPORT:#146=" DWMAPI_REAL "#146,@146,NONAME")
#pragma comment(linker, "/EXPORT:#147=" DWMAPI_REAL "#147,@147,NONAME")
#pragma comment(linker, "/EXPORT:#148=" DWMAPI_REAL "#148,@148,NONAME")
#pragma comment(linker, "/EXPORT:#150=" DWMAPI_REAL "#150,@150,NONAME")
#pragma comment(linker, "/EXPORT:#151=" DWMAPI_REAL "#151,@151,NONAME")
#pragma comment(linker, "/EXPORT:#152=" DWMAPI_REAL "#152,@152,NONAME")
#pragma comment(linker, "/EXPORT:#153=" DWMAPI_REAL "#153,@153,NONAME")
#pragma comment(linker, "/EXPORT:#154=" DWMAPI_REAL "#154,@154,NONAME")
#pragma comment(linker, "/EXPORT:#155=" DWMAPI_REAL "#155,@155,NONAME")
#pragma comment(linker, "/EXPORT:#157=" DWMAPI_REAL "#157,@157,NONAME")
#pragma comment(linker, "/EXPORT:#158=" DWMAPI_REAL "#158,@158,NONAME")
#pragma comment(linker, "/EXPORT:#159=" DWMAPI_REAL "#159,@159,NONAME")
#pragma comment(linker, "/EXPORT:#160=" DWMAPI_REAL "#160,@160,NONAME")
#pragma comment(linker, "/EXPORT:#161=" DWMAPI_REAL "#161,@161,NONAME")
#pragma comment(linker, "/EXPORT:#162=" DWMAPI_REAL "#162,@162,NONAME")
#pragma comment(linker, "/EXPORT:#163=" DWMAPI_REAL "#163,@163,NONAME")
#pragma comment(linker, "/EXPORT:#164=" DWMAPI_REAL "#164,@164,NONAME")
#pragma comment(linker, "/EXPORT:#165=" DWMAPI_REAL "#165,@165,NONAME")
#pragma comment(linker, "/EXPORT:#166=" DWMAPI_REAL "#166,@166,NONAME")
#pragma comment(linker, "/EXPORT:#167=" DWMAPI_REAL "#167,@167,NONAME")
#pragma comment(linker, "/EXPORT:#168=" DWMAPI_REAL "#168,@168,NONAME")
#pragma comment(linker, "/EXPORT:#169=" DWMAPI_REAL "#169,@169,NONAME")
#pragma comment(linker, "/EXPORT:#170=" DWMAPI_REAL "#170,@170,NONAME")
#pragma comment(linker, "/EXPORT:#171=" DWMAPI_REAL "#171,@171,NONAME")
#pragma comment(linker, "/EXPORT:#172=" DWMAPI_REAL "#172,@172,NONAME")
#pragma comment(linker, "/EXPORT:#173=" DWMAPI_REAL "#173,@173,NONAME")
#pragma comment(linker, "/EXPORT:#174=" DWMAPI_REAL "#174,@174,NONAME")
#pragma comment(linker, "/EXPORT:#175=" DWMAPI_REAL "#175,@175,NONAME")
#pragma comment(linker, "/EXPORT:#176=" DWMAPI_REAL "#176,@176,NONAME")
#pragma comment(linker, "/EXPORT:#177=" DWMAPI_REAL "#177,@177,NONAME")
#pragma comment(linker, "/EXPORT:#178=" DWMAPI_REAL "#178,@178,NONAME")
#pragma comment(linker, "/EXPORT:#179=" DWMAPI_REAL "#179,@179,NONAME")
#pragma comment(linker, "/EXPORT:#180=" DWMAPI_REAL "#180,@180,NONAME")
#pragma comment(linker, "/EXPORT:#181=" DWMAPI_REAL "#181,@181,NONAME")
#pragma comment(linker, "/EXPORT:#182=" DWMAPI_REAL "#182,@182,NONAME")
#pragma comment(linker, "/EXPORT:#184=" DWMAPI_REAL "#184,@184,NONAME")
#pragma comment(linker, "/EXPORT:#185=" DWMAPI_REAL "#185,@185,NONAME")
#pragma comment(linker, "/EXPORT:#186=" DWMAPI_REAL "#186,@186,NONAME")
#pragma comment(linker, "/EXPORT:#187=" DWMAPI_REAL "#187,@187,NONAME")

// Only inject when the host process is steam.exe (case-insensitive).
// LoadLibrary itself guarantees that AmethystTool.dll's DllMain
// runs at most once per process, so multiple hijack DLLs can safely
// call this without additional synchronisation. AmethystTool.dll is
// loaded from this proxy's own directory by absolute path (R6).
BOOL AmethystToolLoad(HMODULE self)
{
    // GetModuleFileNameW: see dllmain.cpp's IsSteamHost for why the ANSI
    // variant is avoided even though only the pure-ASCII "steam.exe" suffix
    // is compared here.
    wchar_t exePath[MAX_PATH];
    if (GetModuleFileNameW(NULL, exePath, MAX_PATH))
    {
        const wchar_t* exeName = wcsrchr(exePath, L'\\');
        exeName = exeName ? exeName + 1 : exePath;
        if (_wcsicmp(exeName, L"steam.exe") != 0)
            return TRUE;   // not Steam — let the proxy load, but don't inject
    }
    return ProxyCommon::LoadSiblingDll(self, L"AmethystTool.dll") != NULL;
}


BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, PVOID pvReserved)
{
    switch (dwReason)
    {
    case DLL_PROCESS_ATTACH:
        {
            DisableThreadLibraryCalls(hModule);
            if ( !AmethystToolLoad(hModule) )
                return FALSE;
            break;
        }
    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
    case DLL_PROCESS_DETACH:
        break;
    }
    return TRUE;
}

