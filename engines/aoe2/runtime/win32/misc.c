#include <SDL3/SDL.h>

#include "win32.h"

typedef struct {
    char path[256];
} RegKey;

typedef struct {
    char key[512];
    uint32_t type, size;
    uint8_t data[512];
} RegValue;

static RegValue reg_values[256];
static int n_reg_values;

/* What the DVD's installer leaves in the registry. The game asks for CDPath
   before single-player games, as its check that the disc is in; drive letters
   map to the game folder, which holds the disc's files. */
static void reg_install_defaults(void) {
    static const char key[] = "HKLM\\Software\\Microsoft\\Microsoft Games\\Age of Empires\\2.0\\CDPath";
    for (int i = 0; i < n_reg_values; i++)
        if (!strcasecmp(reg_values[i].key, key)) return;
    if (n_reg_values >= 256) return;
    RegValue *v = &reg_values[n_reg_values++];
    snprintf(v->key, sizeof v->key, "%s", key);
    v->type = 1;
    v->size = 4;
    memcpy(v->data, "D:\\", 4);
}

static void reg_load(void) {
    static bool loaded;
    if (loaded) return;
    loaded = true;
    char p[1024];
    snprintf(p, sizeof p, "%s/registry.bin", user_root);
    FILE *f = fopen(p, "rb");
    if (f) {
        n_reg_values = (int)fread(reg_values, sizeof *reg_values, 256, f);
        fclose(f);
    }
    reg_install_defaults();
}

static void reg_save(void) {
    char p[1024];
    snprintf(p, sizeof p, "%s/registry.bin", user_root);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fwrite(reg_values, sizeof *reg_values, (size_t)n_reg_values, f);
    fclose(f);
}

static void reg_name(char *out, size_t n, uint32_t hkey, const char *value) {
    RegKey *k = handle_get(hkey, H_KEY);
    snprintf(out, n, "%s\\%s", k ? k->path : "?", value ? value : "");
}

WINAPI_SHIM(ADVAPI32, RegCreateKeyExA, 9) {
    RegKey *parent = handle_get(ARG(0), H_KEY);
    RegKey *k = calloc(1, sizeof *k);
    snprintf(k->path, sizeof k->path, "%s\\%s", parent ? parent->path : (ARG(0) == 0x80000002u ? "HKLM" : "HKCU"),
             gstr(ARG(1)));
    MEM32(ARG(7)) = handle_new(H_KEY, k);
    if (ARG(8)) MEM32(ARG(8)) = 2;
    return 0;
}

WINAPI_SHIM(ADVAPI32, RegCloseKey, 1) {
    free(handle_get(ARG(0), H_KEY));
    handle_close(ARG(0));
    return 0;
}

WINAPI_SHIM(ADVAPI32, RegQueryValueExA, 6) {
    reg_load();
    char name[512];
    reg_name(name, sizeof name, ARG(0), gstr(ARG(1)));
    for (int i = 0; i < n_reg_values; i++) {
        RegValue *v = &reg_values[i];
        if (strcasecmp(v->key, name)) continue;
        if (ARG(3)) MEM32(ARG(3)) = v->type;
        if (ARG(5)) {
            uint32_t cap = MEM32(ARG(5));
            MEM32(ARG(5)) = v->size;
            if (ARG(4)) {
                if (cap < v->size) return 234;
                memcpy(M + ARG(4), v->data, v->size);
            }
        }
        return 0;
    }
    if (trace_calls) LOG("RegQueryValueExA(%s) not found", name);
    return 2;
}

WINAPI_SHIM(ADVAPI32, RegSetValueExA, 6) {
    reg_load();
    char name[512];
    reg_name(name, sizeof name, ARG(0), gstr(ARG(1)));
    RegValue *v = NULL;
    for (int i = 0; i < n_reg_values; i++)
        if (!strcasecmp(reg_values[i].key, name)) v = &reg_values[i];
    if (!v && n_reg_values < 256) v = &reg_values[n_reg_values++];
    if (!v) return 1;
    snprintf(v->key, sizeof v->key, "%s", name);
    v->type = ARG(3);
    v->size = ARG(5) > 512 ? 512 : ARG(5);
    memcpy(v->data, M + ARG(4), v->size);
    reg_save();
    return 0;
}

WINAPI_SHIM(WINMM, timeGetTime, 0) { return SDL_GetTicks(); }
WINAPI_SHIM(WINMM, timeBeginPeriod, 1) { return 0; }
WINAPI_SHIM(WINMM, timeEndPeriod, 1) { return 0; }
WINAPI_SHIM(WINMM, mixerGetNumDevs, 0) { return 0; }
WINAPI_SHIM(WINMM, mixerOpen, 5) { return 1; }
WINAPI_SHIM(WINMM, mixerClose, 1) { return 0; }
WINAPI_SHIM(WINMM, mixerGetLineInfoA, 3) { return 1; }
WINAPI_SHIM(WINMM, mixerGetLineControlsA, 3) { return 1; }
WINAPI_SHIM(WINMM, mixerGetControlDetailsA, 3) { return 1; }
WINAPI_SHIM(WINMM, mixerSetControlDetails, 3) { return 1; }

WINAPI_SHIM(WINMM, mciGetErrorStringA, 3) {
    gstrncpy(ARG(1), "MCI not available", ARG(2));
    return 1;
}

static const char *const dplay_methods[] = {
    "QueryInterface", "AddRef", "Release", "AddPlayerToGroup", "Close", "CreateGroup", "CreatePlayer",
    "DeletePlayerFromGroup", "DestroyGroup", "DestroyPlayer", "EnumGroupPlayers", "EnumGroups", "EnumPlayers",
    "EnumSessions", "GetCaps", "GetGroupData", "GetGroupName", "GetMessageCount", "GetPlayerAddress",
    "GetPlayerCaps", "GetPlayerData", "GetPlayerName", "GetSessionDesc", "Initialize", "Open", "Receive", "Send",
    "SetGroupData", "SetGroupName", "SetPlayerData", "SetPlayerName", "SetSessionDesc", "AddGroupToGroup",
    "CreateGroupInGroup", "DeleteGroupFromGroup", "EnumConnections", "EnumGroupsInGroup",
    "GetGroupConnectionSettings", "InitializeConnection", "SecureOpen", "SendChatMessage",
    "SetGroupConnectionSettings", "StartSession", "GetGroupFlags", "GetGroupParent", "GetPlayerAccount",
    "GetPlayerFlags", "GetGroupOwner", "SetGroupOwner", "SendEx", "GetMessageQueue", "CancelMessage",
    "CancelPriority"};

static uint32_t dplay_object(void) {
    static uint32_t vt;
    if (!vt) vt = com_vtable("IDirectPlay", NULL, dplay_methods, 53);
    return com_object(vt, 0);
}

WINAPI_SHIM(DPLAYX, DirectPlayCreate, 3) {
    MEM32(ARG(1)) = dplay_object();
    return 0;
}

WINAPI_SHIM(IDirectPlay, QueryInterface, 3) {
    MEM32(ARG(2)) = dplay_object();
    return 0;
}

WINAPI_SHIM(IDirectPlay, AddRef, 1) { return ++MEM32(ARG(0) + 4); }
WINAPI_SHIM(IDirectPlay, Release, 1) { return MEM32(ARG(0) + 4) ? --MEM32(ARG(0) + 4) : 0; }
WINAPI_SHIM(DPLAYX, DirectPlayEnumerateA, 2) { return 0; }

WINAPI_SHIM(DPLAYX, DirectPlayLobbyCreateA, 5) {
    MEM32(ARG(1)) = 0;
    return 0x80004005u;
}

WINAPI_SHIM(ole32, CoInitialize, 1) { return 0; }
WINAPI_SHIM(ole32, CoUninitialize, 0) { return 0; }

WINAPI_SHIM(ole32, CoCreateInstance, 5) {
    MEM32(ARG(4)) = 0;
    return 0x80040154u;
}

WINAPI_SHIM(ole32, CoCreateGuid, 1) {
    for (int i = 0; i < 16; i++) MEM8(ARG(0) + i) = (uint8_t)rand();
    return 0;
}

WINAPI_SHIM(WSOCK32, WSAStartup, 2) { return 10091; }
WINAPI_SHIM(WSOCK32, WSACleanup, 0) { return 0; }
WINAPI_SHIM(WSOCK32, gethostname, 2) {
    gstrncpy(ARG(0), "localhost", ARG(1));
    return 0;
}
WINAPI_SHIM(WSOCK32, gethostbyname, 1) { return 0; }

/* Every queried file reports version 4.07.00.0700 (DirectX 7 era), which
   satisfies the game's "DirectX 6.1a or higher" check on dplayx.dll. */
WINAPI_SHIM(VERSION, GetFileVersionInfoSizeA, 2) {
    if (ARG(1)) MEM32(ARG(1)) = 0;
    return 64;
}

WINAPI_SHIM(VERSION, GetFileVersionInfoA, 4) {
    uint32_t d = ARG(3);
    memset(M + d, 0, ARG(2) < 64 ? ARG(2) : 64);
    MEM32(d) = 0xFEEF04BDu;
    MEM32(d + 4) = 0x00010000u;
    MEM32(d + 8) = 0x00040007u;
    MEM32(d + 12) = 0x000002BCu;
    MEM32(d + 16) = 0x00040007u;
    MEM32(d + 20) = 0x000002BCu;
    MEM32(d + 32) = 0x00040004u;
    MEM32(d + 36) = 2;
    return 1;
}

WINAPI_SHIM(VERSION, VerQueryValueA, 4) {
    const char *sub = gstr(ARG(1));
    if (sub && !strcmp(sub, "\\")) {
        MEM32(ARG(2)) = ARG(0);
        MEM32(ARG(3)) = 52;
        return 1;
    }
    return 0;
}


WINAPI_SHIM(IMM32, ImmGetContext, 1) { return 0; }
WINAPI_SHIM(IMM32, ImmReleaseContext, 2) { return 1; }
WINAPI_SHIM(IMM32, ImmAssociateContext, 2) { return 0; }
WINAPI_SHIM(IMM32, ImmGetOpenStatus, 1) { return 0; }
WINAPI_SHIM(IMM32, ImmSetOpenStatus, 2) { return 1; }
WINAPI_SHIM(IMM32, ImmNotifyIME, 4) { return 1; }
WINAPI_SHIM(IMM32, ImmGetDefaultIMEWnd, 1) { return 0; }

/* EBUEula.dll shows the licence agreement on first run; report it accepted. */
RAW_SHIM(EBUEula, EBUEula) {
    c->eax = 1;
    c->esp += 4;
}
