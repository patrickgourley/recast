// More of the C runtime: what Visual C++ 7 games (MSVCR70, aliased to MSVCRT) import beyond what
// runtime.cpp provides. Included into runtime.cpp after the main shims.

static uint32_t CrtIob;  // _iob: stdin, stdout, stderr (32-byte FILEs)

static bool CrtIsStdStream(uint32_t f) { return CrtIob && f >= CrtIob + 32 && f < CrtIob + 96; }

static void RegisterCrtShims()
{
	const char* C = "MSVCRT.dll";
	AddShim(C, "memcpy", 0, true, [](CPU* c, uint32_t) { memmove(M + Arg(c, 0), M + Arg(c, 1), Arg(c, 2)); return Arg(c, 0); });
	AddShim(C, "strlen", 0, true, [](CPU* c, uint32_t) { return (uint32_t)strlen((const char*)M + Arg(c, 0)); });
	AddShim(C, "strchr", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		const char* s = (const char*)M + Arg(c, 0); const char* r = strchr(s, (int)(Arg(c, 1) & 0xFF));
		return r ? Arg(c, 0) + (uint32_t)(r - s) : 0; });
	AddShim(C, "strrchr", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		const char* s = (const char*)M + Arg(c, 0); const char* r = strrchr(s, (int)(Arg(c, 1) & 0xFF));
		return r ? Arg(c, 0) + (uint32_t)(r - s) : 0; });
	AddShim(C, "strstr", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		const char* s = (const char*)M + Arg(c, 0); const char* r = strstr(s, (const char*)M + Arg(c, 1));
		return r ? Arg(c, 0) + (uint32_t)(r - s) : 0; });
	AddShim(C, "strncmp", 0, true, [](CPU* c, uint32_t) { return (uint32_t)strncmp((const char*)M + Arg(c, 0), (const char*)M + Arg(c, 1), Arg(c, 2)); });
	AddShim(C, "_stricmp", 0, true, [](CPU* c, uint32_t) { return (uint32_t)strcasecmp((const char*)M + Arg(c, 0), (const char*)M + Arg(c, 1)); });
	AddShim(C, "_strlwr", 0, true, [](CPU* c, uint32_t) { for (uint32_t p = Arg(c, 0); M[p]; p++) M[p] = (uint8_t)tolower(M[p]); return Arg(c, 0); });
	AddShim(C, "_strdup", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		if (!Arg(c, 0)) return 0;
		uint32_t n = (uint32_t)strlen((const char*)M + Arg(c, 0)) + 1, p = Heap.Alloc(n);
		memcpy(M + p, M + Arg(c, 0), n); return p; });
	// strtok keeps its position between calls, as the guest's would.
	AddShim(C, "strtok", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		static uint32_t next = 0;
		uint32_t p = Arg(c, 0) ? Arg(c, 0) : next;
		if (!p) return 0;
		const char* delim = (const char*)M + Arg(c, 1);
		while (M[p] && strchr(delim, M[p])) p++;
		if (!M[p]) { next = 0; return 0; }
		uint32_t start = p;
		while (M[p] && !strchr(delim, M[p])) p++;
		if (M[p]) { M[p] = 0; next = p + 1; } else next = 0;
		return start; });
	AddShim(C, "atoi", 0, true, [](CPU* c, uint32_t) { return (uint32_t)atoi((const char*)M + Arg(c, 0)); });
	AddShim(C, "strtol", 0, true, [](CPU* c, uint32_t) {
		const char* s = (const char*)M + Arg(c, 0); char* end; long v = strtol(s, &end, (int)Arg(c, 2));
		if (Arg(c, 1)) W32(Arg(c, 1), Arg(c, 0) + (uint32_t)(end - s)); return (uint32_t)(int32_t)v; });
	AddShim(C, "strtod", 0, true, [](CPU* c, uint32_t) {
		const char* s = (const char*)M + Arg(c, 0); char* end; double v = strtod(s, &end);
		if (Arg(c, 1)) W32(Arg(c, 1), Arg(c, 0) + (uint32_t)(end - s)); FPUSH(c, v); return c->r[0].e; });
	AddShim(C, "toupper", 0, true, [](CPU* c, uint32_t) { return (uint32_t)toupper((int)Arg(c, 0)); });
	auto ctype = [](int (*fn)(int)) { return [fn](CPU* c, uint32_t) { int v = (int)Arg(c, 0); return (uint32_t)(v >= 0 && v < 256 && fn(v) ? 1 : 0); }; };
	AddShim(C, "isalnum", 0, true, ctype(isalnum));
	AddShim(C, "isalpha", 0, true, ctype(isalpha));
	AddShim(C, "isdigit", 0, true, ctype(isdigit));
	AddShim(C, "isspace", 0, true, ctype(isspace));
	AddShim(C, "iswspace", 0, true, [](CPU* c, uint32_t) { uint32_t v = Arg(c, 0) & 0xFFFF; return (uint32_t)(v == ' ' || (v >= 9 && v <= 13)); });
	AddShim(C, "_isctype", 0, true, [](CPU* c, uint32_t) {
		int v = (int)Arg(c, 0); uint32_t mask = Arg(c, 1), f = 0;
		if (v >= 0 && v < 256)
		{
			if (isupper(v)) f |= 1; if (islower(v)) f |= 2; if (isdigit(v)) f |= 4; if (isspace(v)) f |= 8;
			if (ispunct(v)) f |= 0x10; if (iscntrl(v)) f |= 0x20; if (v == ' ' || v == '\t') f |= 0x40; if (isxdigit(v)) f |= 0x80; if (isalpha(v)) f |= 0x100;
		}
		return f & mask; });
	AddShim(C, "_finite", 0, true, [](CPU* c, uint32_t) { return (uint32_t)std::isfinite(ArgF64(c, 0)); });
	AddShim(C, "_itow", 0, true, [](CPU* c, uint32_t) {
		int32_t v = (int32_t)Arg(c, 0); int radix = (int)Arg(c, 2);
		std::string s;
		bool neg = v < 0 && radix == 10; uint32_t u = neg ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
		do { s.insert(s.begin(), "0123456789abcdefghijklmnopqrstuvwxyz"[u % radix]); u /= radix; } while (u);
		if (neg) s.insert(s.begin(), '-');
		PutW(Arg(c, 1), Widen(s)); return Arg(c, 1); });
	AddShim(C, "calloc", 0, true, [](CPU* c, uint32_t) { uint32_t n = Arg(c, 0) * Arg(c, 1), p = Heap.Alloc(n); memset(M + p, 0, n); return p; });
	AddShim(C, "realloc", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		if (!Arg(c, 0)) return Heap.Alloc(Arg(c, 1));
		if (!Arg(c, 1)) { Heap.Free(Arg(c, 0)); return 0; }
		return Heap.Realloc(Arg(c, 0), Arg(c, 1)); });
	AddShim(C, "clock", 0, true, [](CPU*, uint32_t) { return (uint32_t)(GuestNanos() / 1000000); });
	AddShim(C, "localtime", 0, true, [](CPU* c, uint32_t) {
		static uint32_t tmOut = 0;
		if (!tmOut) tmOut = Heap.Alloc(36);
		time_t t = (time_t)(int32_t)R32(Arg(c, 0)); struct tm lt; localtime_r(&t, &lt);
		int32_t f[9] = { lt.tm_sec, lt.tm_min, lt.tm_hour, lt.tm_mday, lt.tm_mon, lt.tm_year, lt.tm_wday, lt.tm_yday, lt.tm_isdst };
		memcpy(M + tmOut, f, 36); return tmOut; });
	AddShim(C, "setlocale", 0, true, [](CPU*, uint32_t) {
		static uint32_t name = 0;
		if (!name) { name = Heap.Alloc(4); PutA(name, "C", 4); }
		return name; });
	AddShim(C, "wcstombs", 0, true, [](CPU* c, uint32_t) {
		std::string s = Narrow(GuestW(Arg(c, 1)));
		if (Arg(c, 0)) { uint32_t n = std::min<uint32_t>((uint32_t)s.size() + 1, Arg(c, 2)); memcpy(M + Arg(c, 0), s.c_str(), n); }
		return (uint32_t)s.size(); });
	AddShim(C, "swprintf", 0, true, [](CPU* c, uint32_t) {
		std::u16string s = FormatGuest(GuestW(Arg(c, 1)), c->r[4].e + 12, true);
		PutW(Arg(c, 0), s); return (uint32_t)s.size(); });
	auto scan = [](CPU* c, const std::string& input, uint32_t fmtArg, bool wide) -> uint32_t {
		// The conversions games use to parse numbers and words: %d %i %u %x %o, %f %e %g, %s, %c and
		// %%, with assignment suppression (*), field widths, and h/l sizes.
		std::string fmt = wide ? Narrow(GuestW(fmtArg)) : GuestA(fmtArg);
		const char* in = input.c_str();
		uint32_t argp = c->r[4].e + 12, assigned = 0;
		for (size_t i = 0; i < fmt.size(); i++)
		{
			if (isspace((unsigned char)fmt[i])) { while (isspace((unsigned char)*in)) in++; continue; }
			if (fmt[i] != '%') { if (*in != fmt[i]) break; in++; continue; }
			i++;
			if (i < fmt.size() && fmt[i] == '%') { while (isspace((unsigned char)*in)) in++; if (*in != '%') break; in++; continue; }
			bool store = true;
			if (i < fmt.size() && fmt[i] == '*') { store = false; i++; }
			size_t width = 0;
			while (i < fmt.size() && isdigit((unsigned char)fmt[i])) width = width * 10 + (fmt[i++] - '0');
			bool shortMod = false, longMod = false;
			while (i < fmt.size() && (fmt[i] == 'l' || fmt[i] == 'h')) { shortMod |= fmt[i] == 'h'; longMod |= fmt[i] == 'l'; i++; }
			char conv = i < fmt.size() ? fmt[i] : 0;
			if (conv != 'c') while (isspace((unsigned char)*in)) in++;
			std::string field(in, width ? strnlen(in, width) : strlen(in));
			const char* f = field.c_str();
			char* end = nullptr;
			uint32_t dst = store ? R32(argp) : 0;
			if (store && conv) argp += 4;
			if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o')
			{
				int base = conv == 'x' || conv == 'X' ? 16 : conv == 'o' ? 8 : conv == 'i' ? 0 : 10;
				uint32_t v = conv == 'd' || conv == 'i' ? (uint32_t)strtol(f, &end, base) : (uint32_t)strtoul(f, &end, base);
				if (end == f) break;
				in += end - f;
				if (!store) continue;
				if (shortMod) W16(dst, v); else W32(dst, v);
				assigned++;
			}
			else if (conv == 'f' || conv == 'g' || conv == 'e' || conv == 'G' || conv == 'E')
			{
				double v = strtod(f, &end);
				if (end == f) break;
				in += end - f;
				if (!store) continue;
				if (longMod) { uint64_t u; memcpy(&u, &v, 8); W64(dst, u); }
				else { float fv = (float)v; uint32_t u; memcpy(&u, &fv, 4); W32(dst, u); }
				assigned++;
			}
			else if (conv == 's')
			{
				std::string word;
				while (*f && !isspace((unsigned char)*f)) word += *f++;
				if (word.empty()) break;
				in += word.size();
				if (!store) continue;
				if (wide) PutW(dst, Widen(word)); else PutA(dst, word, (uint32_t)word.size() + 1);
				assigned++;
			}
			else if (conv == 'c')
			{
				size_t n = width ? width : 1;
				if (field.size() < n) break;
				in += n;
				if (!store) continue;
				for (size_t k = 0; k < n; k++)
					if (wide) W16(dst + 2 * (uint32_t)k, (uint8_t)field[k]); else M[dst + k] = (uint8_t)field[k];
				assigned++;
			}
			else break;
		}
		return assigned; };
	AddShim(C, "sscanf", 0, true, [scan](CPU* c, uint32_t) { return scan(c, GuestA(Arg(c, 0)), Arg(c, 1), false); });
	AddShim(C, "swscanf", 0, true, [scan](CPU* c, uint32_t) { return scan(c, Narrow(GuestW(Arg(c, 0))), Arg(c, 1), true); });
	AddShim(C, "printf", 0, true, [](CPU* c, uint32_t) {
		std::string s = Narrow(FormatGuest(Widen(GuestA(Arg(c, 0))), c->r[4].e + 8, false));
		fputs(s.c_str(), stderr); return (uint32_t)s.size(); });
	AddShim(C, "fprintf", 0, true, [](CPU* c, uint32_t) {
		std::string s = Narrow(FormatGuest(Widen(GuestA(Arg(c, 1))), c->r[4].e + 12, false));
		if (CrtIsStdStream(Arg(c, 0))) fputs(s.c_str(), stderr);
		return (uint32_t)s.size(); });
	AddShim(C, "fputs", 0, true, [](CPU* c, uint32_t) { if (CrtIsStdStream(Arg(c, 1))) fputs(GuestA(Arg(c, 0)).c_str(), stderr); return 0u; });
	AddShim(C, "fgetc", 0, true, [](CPU* c, uint32_t) -> uint32_t { auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0xFFFFFFFF; return (uint32_t)fgetc(it->second.f); });
	AddShim(C, "fgets", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Files.find(Arg(c, 2)); if (it == Files.end()) return 0;
		std::vector<char> buf(Arg(c, 1) + 1);
		if (!fgets(buf.data(), (int)Arg(c, 1), it->second.f)) return 0;
		PutA(Arg(c, 0), buf.data(), Arg(c, 1)); return Arg(c, 0); });
	AddShim(C, "ftell", 0, true, [](CPU* c, uint32_t) -> uint32_t { auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0xFFFFFFFF; return (uint32_t)ftell(it->second.f); });
	AddShim(C, "freopen", 0, true, [](CPU*, uint32_t) { return 0u; });
	// Low-level file handles (_open/_read/...) share the stdio file table.
	AddShim(C, "_open", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		if (Arg(c, 1) & 3) return 0xFFFFFFFF;  // writing is not supported
		FILE* f = fopen(HostPath(GuestA(Arg(c, 0))).c_str(), "rb");
		if (!f) return 0xFFFFFFFF; uint32_t h = NextHandle++; Files[h].f = f; return h; });
	AddShim(C, "_read", 0, true, [](CPU* c, uint32_t) -> uint32_t { auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0xFFFFFFFF; return (uint32_t)fread(M + Arg(c, 1), 1, Arg(c, 2), it->second.f); });
	AddShim(C, "_write", 0, true, [](CPU* c, uint32_t) { return Arg(c, 2); });
	AddShim(C, "_lseek", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0xFFFFFFFF;
		if (fseek(it->second.f, (int32_t)Arg(c, 1), (int)Arg(c, 2))) return 0xFFFFFFFF;
		return (uint32_t)ftell(it->second.f); });
	AddShim(C, "_close", 0, true, [](CPU* c, uint32_t) { auto it = Files.find(Arg(c, 0)); if (it != Files.end()) { fclose(it->second.f); Files.erase(it); } return 0u; });
	AddShim(C, "abort", 0, true, [](CPU* c, uint32_t) -> uint32_t { fatal("abort() from %08x", R32(c->r[4].e)); return 0; });
	AddShim(C, "exit", 0, true, [](CPU* c, uint32_t) -> uint32_t { fprintf(stderr, "recomp: exit(%d)\n", (int)Arg(c, 0)); fflush(stderr); _exit((int)Arg(c, 0)); });
	// setjmp/longjmp only appear on error paths (image decoders); a longjmp is reported, not taken.
	AddShim(C, "_setjmp3", 0, true, [](CPU*, uint32_t) { return 0u; });
	AddShim(C, "longjmp", 0, true, [](CPU* c, uint32_t) -> uint32_t { fatal("longjmp from %08x", R32(c->r[4].e)); return 0; });
	// std::exception: { vtable, what, doFree }.
	AddShim(C, "??0exception@@QAE@XZ", 0, false, [](CPU* c, uint32_t) { uint32_t t = c->r[1].e; W32(t, 0); W32(t + 4, 0); W32(t + 8, 0); return t; });
	AddShim(C, "??0exception@@QAE@ABV0@@Z", 4, false, [](CPU* c, uint32_t) { uint32_t t = c->r[1].e; W32(t + 4, R32(Arg(c, 0) + 4)); W32(t + 8, 0); return t; });
	AddShim(C, "??1exception@@UAE@XZ", 0, false, [](CPU*, uint32_t) { return 0u; });
}

// KERNEL32 queries the game DLLs make directly (the C runtime's own needs are host functions here).
static void RegisterKernelExtraShims()
{
	const char* K = "KERNEL32.dll";
	auto zero = [](CPU*, uint32_t) { return 0u; };
	AddShim(K, "IsProcessorFeaturePresent", 4, false, zero);
	AddShim(K, "IsBadReadPtr", 8, false, zero);
	AddShim(K, "IsBadWritePtr", 8, false, zero);
	AddShim(K, "IsBadCodePtr", 4, false, zero);
	AddShim(K, "OutputDebugStringA", 4, false, zero);
	AddShim(K, "Beep", 8, false, [](CPU*, uint32_t) { return 1u; });
	AddShim(K, "GetLogicalDrives", 0, false, [](CPU*, uint32_t) { return 0x4u | 0x2000000u; });  // C: and Z:
	AddShim(K, "GetDriveTypeA", 4, false, [](CPU*, uint32_t) { return 3u; });  // DRIVE_FIXED
	AddShim(K, "GetDriveTypeW", 4, false, [](CPU*, uint32_t) { return 3u; });
	AddShim(K, "GetDiskFreeSpaceA", 20, false, [](CPU* c, uint32_t) {
		uint32_t v[4] = { 8, 512, 0x100000, 0x200000 };  // 4 GB free of 8 GB
		for (int i = 0; i < 4; i++) if (Arg(c, 1 + i)) W32(Arg(c, 1 + i), v[i]);
		return 1u; });
	AddShim(K, "GetCurrentProcessId", 0, false, [](CPU*, uint32_t) { return 0x100u; });
	AddShim(K, "GetVersion", 0, false, [](CPU*, uint32_t) { return 0x0A280105u; });  // Windows XP, build 2600
	AddShim(K, "GetUserDefaultLCID", 0, false, [](CPU*, uint32_t) { return 0x409u; });
	AddShim(K, "GetSystemDefaultLangID", 0, false, [](CPU*, uint32_t) { return 0x409u; });
	AddShim(K, "GetACP", 0, false, [](CPU*, uint32_t) { return 1252u; });
	AddShim(K, "GetOEMCP", 0, false, [](CPU*, uint32_t) { return 437u; });
	AddShim(K, "GetSystemTimeAsFileTime", 4, false, [](CPU* c, uint32_t) {
		uint64_t ft = (uint64_t)time(nullptr) * 10000000ull + 116444736000000000ull;
		W64(Arg(c, 0), ft); return 0u; });
}

// What statically linked C runtimes (binkw32's) call while starting up.
static void RegisterStaticCrtShims()
{
	const char* K = "KERNEL32.dll";
	static uint32_t nextHeap = 0x00A10000;
	AddShim(K, "HeapCreate", 12, false, [](CPU*, uint32_t) { return nextHeap += 0x10; });
	AddShim(K, "HeapDestroy", 4, false, [](CPU*, uint32_t) { return 1u; });
	AddShim(K, "GetStartupInfoA", 4, false, [](CPU* c, uint32_t) { memset(M + Arg(c, 0), 0, 68); W32(Arg(c, 0), 68); return 0u; });
	AddShim(K, "GetFileType", 4, false, [](CPU* c, uint32_t) { return Files.count(Arg(c, 0)) ? 1u : 2u; });
	AddShim(K, "SetHandleCount", 4, false, [](CPU* c, uint32_t) { return Arg(c, 0); });
	AddShim(K, "SetErrorMode", 4, false, [](CPU*, uint32_t) { return 0u; });
	static uint32_t envBlock = 0;
	auto env = [](CPU*, uint32_t) { if (!envBlock) { envBlock = Heap.Alloc(8); memset(M + envBlock, 0, 8); } return envBlock; };
	AddShim(K, "GetEnvironmentStrings", 0, false, env);
	AddShim(K, "GetEnvironmentStringsW", 0, false, env);
	AddShim(K, "FreeEnvironmentStringsA", 4, false, [](CPU*, uint32_t) { return 1u; });
	AddShim(K, "FreeEnvironmentStringsW", 4, false, [](CPU*, uint32_t) { return 1u; });
	AddShim(K, "GetCPInfo", 8, false, [](CPU* c, uint32_t) { uint32_t p = Arg(c, 1); memset(M + p, 0, 20); W32(p, 1); M[p + 4] = '?'; return 1u; });
	AddShim(K, "GetLocaleInfoA", 16, false, [](CPU*, uint32_t) { return 0u; });
	// Character types (CT_CTYPE1) for each input character.
	auto stringType = [](uint32_t out, const std::vector<uint32_t>& chars) {
		for (size_t i = 0; i < chars.size(); i++)
		{
			uint32_t ch = chars[i]; uint16_t t = 0;
			if (ch < 128)
			{
				if (isupper((int)ch)) t |= 1; if (islower((int)ch)) t |= 2; if (isdigit((int)ch)) t |= 4; if (isspace((int)ch)) t |= 8;
				if (ispunct((int)ch)) t |= 0x10; if (iscntrl((int)ch)) t |= 0x20; if (ch == ' ' || ch == '\t') t |= 0x40; if (isxdigit((int)ch)) t |= 0x80; if (isalpha((int)ch)) t |= 0x100;
			}
			else t = 0x100;
			W16(out + 2 * (uint32_t)i, t);
		}
		return 1u; };
	AddShim(K, "GetStringTypeA", 20, false, [stringType](CPU* c, uint32_t) {
		int32_t n = (int32_t)Arg(c, 3); std::vector<uint32_t> chars;
		for (int32_t i = 0; n < 0 ? M[Arg(c, 2) + i] != 0 : i < n; i++) chars.push_back(M[Arg(c, 2) + i]);
		return stringType(Arg(c, 4), chars); });
	AddShim(K, "GetStringTypeW", 16, false, [stringType](CPU* c, uint32_t) {
		int32_t n = (int32_t)Arg(c, 2); std::vector<uint32_t> chars;
		for (int32_t i = 0; n < 0 ? R16(Arg(c, 1) + 2 * i) != 0 : i < n; i++) chars.push_back(R16(Arg(c, 1) + 2 * i));
		return stringType(Arg(c, 3), chars); });
	// LCMapString without a mapping: a copy (the C runtime uses it for case tables of plain ASCII).
	AddShim(K, "LCMapStringA", 24, false, [](CPU* c, uint32_t) -> uint32_t {
		int32_t n = (int32_t)Arg(c, 3); if (n < 0) n = (int32_t)strlen((const char*)M + Arg(c, 2)) + 1;
		if (!Arg(c, 5)) return (uint32_t)n;
		uint32_t copy = std::min<uint32_t>((uint32_t)n, Arg(c, 5)); memmove(M + Arg(c, 4), M + Arg(c, 2), copy); return copy; });
	AddShim(K, "LCMapStringW", 24, false, [](CPU* c, uint32_t) -> uint32_t {
		int32_t n = (int32_t)Arg(c, 3); if (n < 0) n = (int32_t)GuestW(Arg(c, 2)).size() + 1;
		if (!Arg(c, 5)) return (uint32_t)n;
		uint32_t copy = std::min<uint32_t>((uint32_t)n, Arg(c, 5)); memmove(M + Arg(c, 4), M + Arg(c, 2), 2 * copy); return copy; });
	AddShim(K, "GetModuleHandleA", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		if (!Arg(c, 0)) return 0x00400000;
		std::string name = GuestA(Arg(c, 0));
		if (Module* m = FindModule(name)) return m->base;
		return Lower(name).rfind("kernel32", 0) == 0 ? Kernel32Handle : 0u; });
	AddShim(K, "GetSystemDirectoryA", 8, false, [](CPU* c, uint32_t) { return PutA(Arg(c, 0), "C:\\WINDOWS\\system32", Arg(c, 1)); });
	AddShim(K, "GetWindowsDirectoryA", 8, false, [](CPU* c, uint32_t) { return PutA(Arg(c, 0), "C:\\WINDOWS", Arg(c, 1)); });
	AddShim(K, "ResumeThread", 4, false, [](CPU*, uint32_t) { return 1u; });
	AddShim(K, "TerminateProcess", 8, false, [](CPU* c, uint32_t) -> uint32_t { fprintf(stderr, "recomp: TerminateProcess(%u)\n", Arg(c, 1)); fflush(stderr); _exit((int)Arg(c, 1)); });
	AddShim(K, "RaiseException", 16, false, [](CPU* c, uint32_t) -> uint32_t { fatal("RaiseException(%08x) from %08x", Arg(c, 0), R32(c->r[4].e)); return 0; });
	AddShim(K, "RtlUnwind", 16, false, [](CPU* c, uint32_t) -> uint32_t { fatal("RtlUnwind from %08x", R32(c->r[4].e)); return 0; });
	// VirtualAlloc: page-aligned, zeroed blocks from the guest heap (a reserve and a later commit of
	// the same address are one allocation).
	static std::map<uint32_t, std::pair<uint32_t, uint32_t>> virtualBlocks;  // aligned -> (heap block, size)
	AddShim(K, "VirtualAlloc", 16, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t addr = Arg(c, 0), size = (Arg(c, 1) + 4095) & ~4095u;
		if (addr)
		{
			auto it = virtualBlocks.upper_bound(addr);
			if (it != virtualBlocks.begin() && addr < std::prev(it)->first + std::prev(it)->second.second) return addr;
		}
		uint32_t block = Heap.Alloc(size + 4096);
		uint32_t aligned = (block + 4095) & ~4095u;
		memset(M + aligned, 0, size);
		virtualBlocks[aligned] = { block, size };
		return aligned; });
	AddShim(K, "VirtualFree", 12, false, [](CPU* c, uint32_t) {
		auto it = virtualBlocks.find(Arg(c, 0));
		if (it != virtualBlocks.end() && (Arg(c, 2) & 0x8000)) { Heap.Free(it->second.first); virtualBlocks.erase(it); }
		return 1u; });
	AddShim(K, "VirtualQuery", 12, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t addr = Arg(c, 0), p = Arg(c, 1);
		memset(M + p, 0, 28);
		auto it = virtualBlocks.upper_bound(addr);
		uint32_t base = addr & ~4095u, size = 4096;
		if (it != virtualBlocks.begin() && addr < std::prev(it)->first + std::prev(it)->second.second) { base = std::prev(it)->first; size = std::prev(it)->second.second; }
		W32(p, base); W32(p + 4, base); W32(p + 8, 4); W32(p + 12, size); W32(p + 16, 0x1000); W32(p + 20, 4); W32(p + 24, 0x20000);
		return 28u; });
}

static void RegisterCrtData()
{
	uint32_t mbMax = Heap.Alloc(4);
	W32(mbMax, 1);
	ShimAddr["msvcrt.dll!__mb_cur_max"] = mbMax;
	// _pctype points one entry into a 257-entry table, so EOF (-1) indexes the first.
	uint32_t table = Heap.Alloc(257 * 2), ptr = Heap.Alloc(4);
	W16(table, 0);
	for (int v = 0; v < 256; v++)
	{
		uint16_t f = 0;
		if (v < 128)
		{
			if (isupper(v)) f |= 1; if (islower(v)) f |= 2; if (isdigit(v)) f |= 4; if (isspace(v)) f |= 8;
			if (ispunct(v)) f |= 0x10; if (iscntrl(v)) f |= 0x20; if (v == ' ' || v == '\t') f |= 0x40; if (isxdigit(v)) f |= 0x80; if (isalpha(v)) f |= 0x100;
		}
		W16(table + 2 + 2 * v, f);
	}
	W32(ptr, table + 2);
	ShimAddr["msvcrt.dll!_pctype"] = ptr;
	CrtIob = Heap.Alloc(3 * 32);
	memset(M + CrtIob, 0, 96);
	ShimAddr["msvcrt.dll!_iob"] = CrtIob;
}
