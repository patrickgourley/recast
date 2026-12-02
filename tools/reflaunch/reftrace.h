// Per-frame actor state recorder for the reference engine.
//
// Output (UTF-8, tab separated), shared with SurrealEngine's UE1PAD_STATE_TRACE so
// tools/statediff.py can compare the two:
//   @<frame>\t<map>\t<TimeSeconds>               frame header, written only when something changed
//   <path>\t<class>\t<state>\t<Prop>=<value>...  actor whose recorded values changed
//   -<path>                                      actor that disappeared
// Values are the engine's own ExportText strings.

typedef const TCHAR* (__fastcall* GetNameFn)(void* self, void*);
typedef const TCHAR* (__fastcall* GetPathNameFn)(void* self, void*, void* stopOuter, TCHAR* str);
typedef UBOOL (__fastcall* IsAFn)(void* self, void*, void* cls);
typedef void* (__fastcall* GetStateFrameFn)(void* self, void*);
typedef UBOOL (__fastcall* ExportTextFn)(void* self, void*, INT index, TCHAR* value, BYTE* data, BYTE* delta, INT portFlags);
typedef void* (__cdecl* StaticFindObjectFn)(void* cls, void* outer, const TCHAR* name, UBOOL exact);

// Offsets recovered from Core.dll: IsA reads UObject::Class at +0x24, execGetStateName reads
// FStateFrame::StateNode at +0x1c.
static const INT ObjectClassOffset = 0x24;
static const INT StateFrameStateNode = 0x1c;

struct TracedProp
{
	TCHAR name[64];
	void* prop;
	void* ownerClass;
};

struct TraceEntry
{
	void* object;
	DWORD hash;
	INT seenFrame;
	TCHAR* path;
};

struct RefTrace
{
	Utf8File out;
	bool enabled = false;
	INT every = 1;
	TCHAR filter[256];

	GetNameFn getName;
	GetPathNameFn getPathName;
	IsAFn isA;
	GetStateFrameFn getStateFrame;
	ExportTextFn exportText;
	StaticFindObjectFn findObject;
	FArray* objects;
	void* actorClass;
	void* levelInfoClass;
	void* propertyClass;
	void* classClass;

	TracedProp props[64];
	INT propCount = 0;
	void* timeSecondsProp = 0;
	void* bStaticProp = 0;
	void* bDeleteMeProp = 0;

	TraceEntry* table = 0;
	INT tableSize = 0;
	TextBuf line, frameText;
	TCHAR value[4096];

	static DWORD Hash(const TCHAR* s, INT n)
	{
		DWORD h = 2166136261u;
		for (INT i = 0; i < n; i++) { h ^= s[i]; h *= 16777619u; }
		return h;
	}

	void* FindClass(const TCHAR* name) { return findObject(classClass, (void*)-1, name, 0); }
	void* FindProp(void* cls, const TCHAR* name) { return cls ? findObject(propertyClass, cls, name, 0) : 0; }

	// Entries are "Prop" (declared on Actor) or "Class.Prop" for subclass properties.
	void AddProp(const TCHAR* spec, INT len)
	{
		if (propCount >= 64 || len <= 0 || len >= 64) return;
		TCHAR buf[64];
		memcpy(buf, spec, len * 2); buf[len] = 0;
		TCHAR* dot = 0;
		for (INT i = 0; i < len; i++) if (buf[i] == '.') dot = buf + i;
		void* cls = actorClass;
		const TCHAR* propName = buf;
		if (dot) { *dot = 0; cls = FindClass(buf); propName = dot + 1; }
		void* prop = FindProp(cls, propName);
		if (!prop) { LogLine(L"RefTrace: unknown property", propName); return; }
		TracedProp& p = props[propCount++];
		StrCopyN(p.name, propName, 64);
		p.prop = prop;
		p.ownerClass = cls;
	}

	void Init(HMODULE core, HMODULE engine)
	{
		TCHAR path[512];
		if (!EnvValue(L"REFLAUNCH_TRACE", path, 512)) return;
		if (!out.Open(path)) { LogLine(L"RefTrace: cannot open", path); return; }
		enabled = true;
		TCHAR tmp[64];
		if (EnvValue(L"REFLAUNCH_TRACE_EVERY", tmp, 64)) every = AtoI(tmp) > 0 ? AtoI(tmp) : 1;
		filter[0] = 0;
		EnvValue(L"REFLAUNCH_TRACE_FILTER", filter, 256);

		getName = (GetNameFn)Need(core, "?GetName@UObject@@QBEPBGXZ");
		getPathName = (GetPathNameFn)Need(core, "?GetPathName@UObject@@QBEPBGPAV1@PAG@Z");
		isA = (IsAFn)Need(core, "?IsA@UObject@@QBEHPAVUClass@@@Z");
		getStateFrame = (GetStateFrameFn)Need(core, "?GetStateFrame@UObject@@QAEPAUFStateFrame@@XZ");
		exportText = (ExportTextFn)Need(core, "?ExportText@UProperty@@UBEHHPAGPAE1H@Z");
		findObject = (StaticFindObjectFn)Need(core, "?StaticFindObject@UObject@@SAPAV1@PAVUClass@@PAV1@PBGH@Z");
		objects = (FArray*)Need(core, "?GObjObjects@UObject@@0V?$TArray@PAVUObject@@@@A");
		actorClass = ((StaticClassFn)Need(engine, "?StaticClass@AActor@@SAPAVUClass@@XZ"))();
		levelInfoClass = ((StaticClassFn)Need(engine, "?StaticClass@ALevelInfo@@SAPAVUClass@@XZ"))();
		propertyClass = ((StaticClassFn)Need(core, "?StaticClass@UProperty@@SAPAVUClass@@XZ"))();
		classClass = ((StaticClassFn)Need(core, "?StaticClass@UClass@@SAPAV1@XZ"))();

		timeSecondsProp = FindProp(levelInfoClass, L"TimeSeconds");
		bStaticProp = FindProp(actorClass, L"bStatic");
		bDeleteMeProp = FindProp(actorClass, L"bDeleteMe");

		TCHAR list[2048];
		if (!EnvValue(L"REFLAUNCH_TRACE_PROPS", list, 2048))
			StrCopyN(list, L"Location,Rotation,Physics,AnimSequence,AnimFrame,AnimRate,TweenRate,bHidden,DrawType,Mesh,DrawScale,Base,Owner,Velocity", 2048);
		INT start = 0;
		for (INT i = 0;; i++)
		{
			if (list[i] == ',' || list[i] == 0) { AddProp(list + start, i - start); start = i + 1; }
			if (!list[i]) break;
		}

		tableSize = 1 << 15;
		table = (TraceEntry*)MemAlloc(tableSize * sizeof(TraceEntry));
		memset(table, 0, tableSize * sizeof(TraceEntry));
		LogLine(L"RefTrace", path);
	}

	TraceEntry* Lookup(void* object)
	{
		DWORD h = ((DWORD)object >> 2) * 2654435761u;
		for (INT i = 0; i < tableSize; i++)
		{
			TraceEntry* e = &table[(h + i) & (tableSize - 1)];
			if (!e->object || e->object == object) return e;
		}
		return 0;
	}

	bool PropTrue(void* prop, void* actor)
	{
		if (!prop) return false;
		value[0] = 0;
		exportText(prop, 0, 0, value, (BYTE*)actor, 0, 0);
		return value[0] == 'T';
	}

	bool MatchesFilter(const TCHAR* path, const TCHAR* cls)
	{
		if (!filter[0]) return true;
		INT start = 0;
		for (INT i = 0;; i++)
		{
			if (filter[i] == ',' || filter[i] == 0)
			{
				INT n = i - start;
				if (n > 0)
				{
					for (const TCHAR* p = path; *p; p++) if (StrIEqN(p, filter + start, n)) return true;
					if (StrLen(cls) == n && StrIEqN(cls, filter + start, n)) return true;
				}
				start = i + 1;
			}
			if (!filter[i]) break;
		}
		return false;
	}

	void Forget(TraceEntry* e)
	{
		frameText.Add(L"-").Add(e->path).Add(L"\n");
		MemFree(e->path); e->path = 0; e->hash = 0;
	}

	void AfterTick(INT frame, float)
	{
		if (!enabled || frame % every) return;
		frameText.Clear();
		TCHAR mapName[128]; mapName[0] = 0;
		TCHAR timeText[64]; timeText[0] = 0;

		void** objs = (void**)objects->Data;
		for (INT i = 0; i < objects->ArrayNum; i++)
		{
			void* obj = objs[i];
			if (!obj || !isA(obj, 0, actorClass)) continue;
			const TCHAR* path = getPathName(obj, 0, 0, 0);
			if (StrIEqN(path, L"Entry.", 6)) continue;
			if (PropTrue(bDeleteMeProp, obj)) continue;

			if (timeSecondsProp && isA(obj, 0, levelInfoClass))
			{
				INT d = 0; while (path[d] && path[d] != '.') d++;
				StrCopyN(mapName, path, d + 1 < 128 ? d + 1 : 128);
				exportText(timeSecondsProp, 0, 0, timeText, (BYTE*)obj, 0, 0);
			}

			TraceEntry* e = Lookup(obj);
			if (!e) continue;
			if (e->object && e->path && !StrIEq(e->path, path)) Forget(e);
			e->object = obj;
			e->seenFrame = frame + 1;
			if (!e->path) e->path = StrDup(path);

			if (e->hash && PropTrue(bStaticProp, obj)) continue;

			void* classObj = *(void**)((BYTE*)obj + ObjectClassOffset);
			const TCHAR* className = classObj ? getName(classObj, 0) : L"?";
			if (!MatchesFilter(path, className)) { e->hash = 1; continue; }

			line.Clear();
			line.Add(path).AddChar('\t').Add(className).AddChar('\t');
			void* sf = getStateFrame(obj, 0);
			void* stateNode = sf ? *(void**)((BYTE*)sf + StateFrameStateNode) : 0;
			line.Add(stateNode ? getName(stateNode, 0) : L"None");
			for (INT p = 0; p < propCount; p++)
			{
				if (props[p].ownerClass != actorClass && !isA(obj, 0, props[p].ownerClass)) continue;
				value[0] = 0;
				exportText(props[p].prop, 0, 0, value, (BYTE*)obj, 0, 0);
				line.AddChar('\t').Add(props[p].name).AddChar('=').Add(value);
			}
			DWORD h = Hash(line.data, line.len) | 2;
			if (h != e->hash)
			{
				e->hash = h;
				frameText.Add(line.data, line.len).AddChar('\n');
			}
		}

		for (INT i = 0; i < tableSize; i++)
		{
			TraceEntry* e = &table[i];
			if (e->object && e->path && e->seenFrame != frame + 1) Forget(e);
		}

		if (frameText.len)
		{
			TextBuf header;
			header.Add(L"@").AddInt(frame).AddChar('\t').Add(mapName).AddChar('\t').Add(timeText).AddChar('\n');
			out.Write(header.data, header.len);
			out.Write(frameText.data, frameText.len);
			MemFree(header.data);
		}
	}

	void Finish() {}
};
