#include "qqmusic_rpc.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

extern "C"
{
FARPROC g_orig_vSetDdrawflag  = nullptr;
FARPROC g_orig_AlphaBlend     = nullptr;
FARPROC g_orig_DllInitialize  = nullptr;
FARPROC g_orig_GradientFill   = nullptr;
FARPROC g_orig_TransparentBlt = nullptr;
}

namespace
{
HMODULE g_real_msimg32 = nullptr;

bool LoadRealMsimg32()
{
    if (g_real_msimg32 != nullptr)
    {
        return true;
    }

    wchar_t sys_dir[MAX_PATH] = {};
    const UINT len = GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 16)
    {
        return false;
    }

    wchar_t dll_path[MAX_PATH] = {};
    lstrcpynW(dll_path, sys_dir, MAX_PATH);
    lstrcatW(dll_path, L"\\msimg32.dll");

    g_real_msimg32 = LoadLibraryW(dll_path);
    if (g_real_msimg32 == nullptr)
    {
        return false;
    }

    g_orig_vSetDdrawflag  = GetProcAddress(g_real_msimg32, "vSetDdrawflag");
    g_orig_AlphaBlend     = GetProcAddress(g_real_msimg32, "AlphaBlend");
    g_orig_DllInitialize  = GetProcAddress(g_real_msimg32, "DllInitialize");
    g_orig_GradientFill   = GetProcAddress(g_real_msimg32, "GradientFill");
    g_orig_TransparentBlt = GetProcAddress(g_real_msimg32, "TransparentBlt");
    return true;
}
} // namespace

#if defined(_MSC_VER)
#define DEFINE_PROXY(name)                                                                                             \
    extern "C" __declspec(naked) void Proxy_##name()                                                                   \
    {                                                                                                                  \
        __asm { jmp dword ptr [g_orig_##name] }                                                                        \
    }
#elif defined(__GNUC__) || defined(__clang__)
#define DEFINE_PROXY(name)                                                                                             \
    extern "C" __attribute__((naked)) void Proxy_##name()                                                              \
    {                                                                                                                  \
        __asm__ volatile("jmp *%0" : : "m"(g_orig_##name));                                                            \
    }
#else
#error "Unsupported compiler for x86 msimg32 proxy stubs"
#endif

DEFINE_PROXY(vSetDdrawflag)
DEFINE_PROXY(AlphaBlend)
DEFINE_PROXY(DllInitialize)
DEFINE_PROXY(GradientFill)
DEFINE_PROXY(TransparentBlt)

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    if (fdwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hinstDLL);
        if (!LoadRealMsimg32())
        {
            return FALSE;
        }
        qqmusic_rpc::Start();
    }
    else if (fdwReason == DLL_PROCESS_DETACH)
    {
        if (lpvReserved == nullptr)
        {
            qqmusic_rpc::Stop();
        }
    }
    return TRUE;
}
