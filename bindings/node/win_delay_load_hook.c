#ifdef _MSC_VER
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <delayimp.h>

static FARPROC WINAPI jxrc_delay_load_hook(unsigned int dliNotify, PDelayLoadInfo pdli) {
    if (dliNotify == dliNotePreLoadLibrary && pdli && pdli->szDll &&
        _stricmp(pdli->szDll, "node.exe") == 0) {
        return (FARPROC)GetModuleHandleA(NULL);
    }
    return NULL;
}

const PfnDliHook __pfnDliNotifyHook2 = jxrc_delay_load_hook;
#endif
