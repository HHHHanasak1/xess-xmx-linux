// unread_env.h - the environment variables of a DLL's own prefix that the DLL does not read. A regular build of the
// shim (igdext64.dll, IGDEXT_*) and of the D3D11 bridge (libxess_dx11.dll, XESS_DX11_*) leaves the developer switches
// of docs/dev/debugging.md out: only the debug package's builds of them read those (IGDEXT_DEBUG, DX11BRIDGE_DEBUG).
// Their logs name each such variable that is set, so that a switch that does nothing in this build, or a misspelt
// name, does not go unnoticed. The regular builds do not hold the names of the switches they leave out.
// Header only; needs <windows.h>.
#pragma once
#include <cstring>

// Logs one line for every variable whose name starts with prefix and is none of read[0..count) (the variables the
// DLL reads): "<name>=<value>: not read by this <dll> (...)".
inline void LogUnreadEnv(const char* prefix, const char* const* read, size_t count, const char* dll,
                         void (*log)(const char* fmt, ...))
{
    char* env = GetEnvironmentStringsA();
    if (!env)
        return;
    const size_t np = strlen(prefix);
    for (const char* e = env; *e; e += strlen(e) + 1) {
        const char* eq = strchr(e, '=');
        const size_t n = eq ? (size_t)(eq - e) : strlen(e);
        if (n <= np || _strnicmp(e, prefix, np) != 0)
            continue;
        bool known = false;
        for (size_t i = 0; i < count && !known; ++i)
            known = strlen(read[i]) == n && _strnicmp(e, read[i], n) == 0;
        if (!known)
            log("%s: not read by this %s (the developer switches of docs/dev/debugging.md are only in the debug "
                "package's %s)",
                e, dll, dll);
    }
    FreeEnvironmentStringsA(env);
}
