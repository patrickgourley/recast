#include <ctype.h>

#include "runtime.h"

/* Resource-only DLLs (language.dll, Rise of Rome's languagex.dll) are mapped at
   their own 4 MB slots from here, never run. */
#define RESOURCE_DLL_BASE 0x0F000000u
#define RESOURCE_DLL_SLOT 0x00400000u
#define RESOURCE_DLL_SLOTS 4

void resources_init(void) {}

static uint32_t resource_root(uint32_t module) {
    uint32_t pe = module + MEM32(module + 0x3c);
    uint32_t rva = MEM32(pe + 24 + 112);
    return rva ? module + rva : 0;
}

uint32_t module_load_resources(const char *path, uint32_t *base_out) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        LOG("cannot open module %s", path);
        *base_out = 0;
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc((size_t)len);
    fread(d, 1, (size_t)len, f);
    fclose(f);
    uint32_t pe = *(uint32_t *)(d + 0x3c), opt = pe + 24;
    static int slots_used;
    if (slots_used == RESOURCE_DLL_SLOTS || *(uint32_t *)(d + opt + 56) > RESOURCE_DLL_SLOT) {
        LOG("no room for module %s", path);
        free(d);
        *base_out = 0;
        return 0;
    }
    uint32_t base = RESOURCE_DLL_BASE + RESOURCE_DLL_SLOT * (uint32_t)slots_used++;
    memcpy(M + base, d, *(uint32_t *)(d + opt + 60));
    uint16_t nsec = *(uint16_t *)(d + pe + 6), osz = *(uint16_t *)(d + pe + 20);
    for (int i = 0; i < nsec; i++) {
        uint8_t *s = d + opt + osz + 40 * i;
        memcpy(M + base + *(uint32_t *)(s + 12), d + *(uint32_t *)(s + 20), *(uint32_t *)(s + 16));
    }
    free(d);
    *base_out = base;
    LOG("loaded resources of %s at %08x", path, base);
    return base;
}

static bool name_matches(uint32_t root, uint32_t entry, uint32_t want) {
    uint32_t id = MEM32(entry);
    if (want < 0x10000) return !(id & 0x80000000u) && id == want;
    const char *s = gstr(want);
    if (s[0] == '#') return !(id & 0x80000000u) && id == (uint32_t)atoi(s + 1);
    if (!(id & 0x80000000u)) return false;
    uint32_t str = root + (id & 0x7FFFFFFFu);
    uint16_t n = MEM16(str);
    if (strlen(s) != n) return false;
    for (uint16_t i = 0; i < n; i++)
        if (toupper(MEM16(str + 2 + 2 * i)) != toupper((unsigned char)s[i])) return false;
    return true;
}

static uint32_t find_child(uint32_t root, uint32_t dir, uint32_t want, bool any) {
    uint32_t n = MEM16(dir + 12) + MEM16(dir + 14);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t e = dir + 16 + 8 * i;
        if (any || name_matches(root, e, want)) return MEM32(e + 4);
    }
    return 0xFFFFFFFFu;
}

bool res_find(uint32_t module, uint32_t type, uint32_t name, uint32_t *data, uint32_t *size) {
    uint32_t root = resource_root(module);
    if (!root) return false;
    uint32_t t = find_child(root, root, type, false);
    if (t == 0xFFFFFFFFu || !(t & 0x80000000u)) return false;
    uint32_t nm = find_child(root, root + (t & 0x7FFFFFFFu), name, false);
    if (nm == 0xFFFFFFFFu || !(nm & 0x80000000u)) return false;
    uint32_t lang = find_child(root, root + (nm & 0x7FFFFFFFu), 0, true);
    if (lang == 0xFFFFFFFFu || (lang & 0x80000000u)) return false;
    uint32_t de = root + lang;
    *data = module + MEM32(de);
    *size = MEM32(de + 4);
    return true;
}

int res_load_string(uint32_t module, uint32_t id, char *out, int max) {
    uint32_t data, size;
    out[0] = 0;
    if (!module || !res_find(module, 6, id / 16 + 1, &data, &size)) return 0;
    uint32_t p = data;
    for (uint32_t i = 0; i < id % 16; i++) p += 2 + 2 * MEM16(p);
    int n = MEM16(p);
    int k = 0;
    for (; k < n && k < max - 1; k++) {
        uint16_t w = MEM16(p + 2 + 2 * k);
        out[k] = w < 256 ? (char)w : '?';
    }
    out[k] = 0;
    return k;
}
