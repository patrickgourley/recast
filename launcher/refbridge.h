// Reports game state the native runtime's touch and Pencil input needs: whether a menu is up,
// whether a cutscene is playing, and where the menu cursor is. Each frame it calls
// RecompBridge(state) in KERNEL32, which only the native runtime provides; under Wine the lookup
// fails and the bridge stays off.

struct BridgeState
{
	INT version;          // 3
	INT menu;             // a menu (UWindow or the game's book) is open
	INT cutscene;         // a cutscene is playing (the HUD's cutscene mode)
	float mouseX, mouseY; // menu cursor, in the console's 640x480 space
	INT found;            // bit mask of the properties found, for diagnostics
	INT yaw, pitch;       // the camera's rotation (65536 units per turn)
	float fov;            // the player's horizontal field of view, degrees
	INT gesture;          // a spell is being drawn (HP1's lessons); the wand is at gestureX, gestureY
	float gestureX, gestureY, gestureScale;  // -1..1 across the view, and the lesson's FOVRatio
};

typedef void (__stdcall* RecompBridgeFn)(BridgeState* state);
typedef void* (__fastcall* FindFunctionFn)(void* obj, void*, INT name, INT global);
typedef void (__fastcall* ProcessEventFn)(void* obj, void*, void* function, void* parms, void* result);

struct BridgeProp
{
	const TCHAR* name;
	void* prop;
	void* owner;  // class that declares it
};

struct RefBridge
{
	RecompBridgeFn bridge = 0;
	ExportTextFn exportText;
	IsAFn isA;
	GetNameFn getName;
	StaticFindObjectFn findObject;
	FArray* objects;
	void* classClass;
	void* propertyClass;
	void* consoleClass = 0;
	void* hudClass = 0;
	void* playerClass = 0;
	void* player = 0;
	void* cameraClass = 0;
	void* camera = 0;
	void* console = 0;
	void* hud = 0;
	INT scanFrame = -1000;
#ifdef GAME_UE2
	// UE2: menus are the GUIController's (active while a menu is open; MouseX/Y in screen pixels), and
	// KnowWonder's game flags cutscenes.
	BridgeProp consoleProps[5] = { { L"bActive" }, { L"" }, { L"" }, { L"MouseX" }, { L"MouseY" } };
	BridgeProp hudProps[1] = { { L"bInCutscene" } };
#else
	BridgeProp consoleProps[5] = { { L"bUWindowActive" }, { L"bMenuMode" }, { L"bInGameMenuUp" }, { L"MouseX" }, { L"MouseY" } };
	BridgeProp hudProps[1] = { { L"bCutSceneMode" } };
#endif
	// HP2 views the world through its own camera actor (BaseCam), not the player's ViewRotation.
	BridgeProp playerProps[2] = { { L"Rotation" }, { L"FovAngle" } };
	BridgeState state;
	TCHAR value[256];
#ifdef GAME_GESTURE_CLASS
	// The actor that runs spell drawing, and its state while the player draws.
	BridgeProp gestureProps[3] = { { L"WandX" }, { L"WandY" }, { L"FOVRatio" } };
	void* gestureClass = 0;
	void* gestureActor = 0;
	GetStateFrameFn getStateFrame;

	// Whether obj's current state is the drawing state (by its StateFrame's StateNode, as
	// execGetStateName reads it; IsInState isn't exported).
	bool Drawing(void* obj)
	{
		void* frame = getStateFrame(obj, 0);
		void* node = frame ? *(void**)((BYTE*)frame + StateFrameStateNode) : 0;
		return node && StrIEq(getName(node, 0), GAME_GESTURE_STATE);
	}
#endif

	// Debugging aid: REFLAUNCH_WATCH=Class.Property,... logs those properties of the class's live
	// object whenever they change.
	struct Watch { TCHAR cls[64]; BridgeProp prop; void* clsObj; void* obj; TCHAR last[256]; };
	Watch watches[8];
	INT watchCount = 0;

	void* FindClass(const TCHAR* name) { return findObject(classClass, (void*)-1, name, 0); }

	// Testing aid (REFLAUNCH_EXEC=frame:!trigger <Class>): fires the Trigger event of every actor of
	// a class, with the player as instigator, as a game event would.
	void TriggerAll(HMODULE core, const TCHAR* className)
	{
		void* cls = FindClass(className);
		if (!cls || !player) { LogLine(L"reflaunch: cannot trigger", className); return; }
		FindFunctionFn findFunction = (FindFunctionFn)Need(core, "?FindFunction@UObject@@QAEPAVUFunction@@VFName@@H@Z");
		ProcessEventFn processEvent = (ProcessEventFn)Need(core, "?ProcessEvent@UObject@@UAEXPAVUFunction@@PAX1@Z");
		INT name = 0;
		NameFromString(&name, 0, L"Trigger", 1);
		void** list = (void**)objects->Data;
		for (INT i = 0; i < objects->ArrayNum; i++)
		{
			if (!list[i] || !isA(list[i], 0, cls)) continue;
			void* function = findFunction(list[i], 0, name, 0);
			if (!function) continue;
			void* parms[2] = { player, player };
			processEvent(list[i], 0, function, parms, 0);
			LogLine(L"reflaunch: triggered", getName(list[i], 0));
		}
	}

	// Properties are found on the first class in the list that declares them, else on any class.
	void Resolve(BridgeProp* props, INT count, const TCHAR* const* classes, INT classCount)
	{
		for (INT i = 0; i < count; i++)
		{
			if (!props[i].name[0]) continue;
			for (INT c = 0; c < classCount && !props[i].prop; c++)
				if (void* cls = FindClass(classes[c]))
					if (void* p = findObject(propertyClass, cls, props[i].name, 0)) { props[i].prop = p; props[i].owner = cls; }
			void** list = (void**)objects->Data;
			for (INT k = 0; k < objects->ArrayNum && !props[i].prop; k++)
				if (list[k] && isA(list[k], 0, classClass))
					if (void* p = findObject(propertyClass, list[k], props[i].name, 0)) { props[i].prop = p; props[i].owner = list[k]; }
			if (props[i].prop) LogLine(props[i].name, getName(props[i].owner, 0));
		}
	}

	void Init(HMODULE core, HMODULE engine)
	{
		bridge = (RecompBridgeFn)GetProcAddress(GetModuleHandleW(L"KERNEL32.dll"), "RecompBridge");
		if (!bridge) return;
		exportText = (ExportTextFn)Need(core, "?ExportText@UProperty@@UBEHHPAGPAE1H@Z");
		isA = (IsAFn)Need(core, "?IsA@UObject@@QBEHPAVUClass@@@Z");
		getName = (GetNameFn)Need(core, "?GetName@UObject@@QBEPBGXZ");
		findObject = (StaticFindObjectFn)Need(core, "?StaticFindObject@UObject@@SAPAV1@PAVUClass@@PAV1@PBGH@Z");
		objects = (FArray*)Need(core, "?GObjObjects@UObject@@0V?$TArray@PAVUObject@@@@A");
		classClass = ((StaticClassFn)Need(core, "?StaticClass@UClass@@SAPAV1@XZ"))();
		propertyClass = ((StaticClassFn)Need(core, "?StaticClass@UProperty@@SAPAVUClass@@XZ"))();
		memset(&state, 0, sizeof state);
		state.version = 3;
#ifdef GAME_GESTURE_CLASS
		getStateFrame = (GetStateFrameFn)Need(core, "?GetStateFrame@UObject@@QAEPAUFStateFrame@@XZ");
#endif
		TCHAR list[512];
		if (EnvValue(L"REFLAUNCH_WATCH", list, 512))
			for (TCHAR* p = list; *p && watchCount < 8;)
			{
				Watch& w = watches[watchCount];
				memset(&w, 0, sizeof w);
				INT n = 0;
				while (*p && *p != '.' && n < 63) w.cls[n++] = *p++;
				if (*p == '.') p++;
				static TCHAR names[8][64];
				INT k = 0;
				while (*p && *p != ',' && k < 63) names[watchCount][k++] = *p++;
				names[watchCount][k] = 0;
				if (*p == ',') p++;
				w.prop.name = names[watchCount];
				watchCount++;
			}
	}

	void UpdateWatches(INT frame)
	{
		for (INT i = 0; i < watchCount; i++)
		{
			Watch& w = watches[i];
			if (!w.clsObj)
			{
				w.clsObj = FindClass(w.cls);
				const TCHAR* classes[] = { w.cls };
				if (w.clsObj) Resolve(&w.prop, 1, classes, 1);
			}
			if (!w.clsObj || !w.prop.prop) continue;
			if (frame % 30 == 0 || !Live(w.obj)) w.obj = FindInstance(w.clsObj);
			const TCHAR* v = w.obj ? Read(w.prop, w.obj) : L"(none)";
			if (!StrIEq(v, w.last))
			{
				StrCopyN(w.last, v, 256);
				TextBuf t; t.AddInt(frame).AddChar(' ').Add(w.cls).AddChar('.').Add(w.prop.name).AddChar('=').Add(v);
				LogLine(L"Watch", t.data);
				MemFree(t.data);
			}
		}
	}

	void* FindInstance(void* cls)
	{
		void** list = (void**)objects->Data;
		void* found = 0;
		for (INT i = 0; i < objects->ArrayNum; i++)
			if (list[i] && isA(list[i], 0, cls)) found = list[i];
		return found;
	}

	// Objects are destroyed on level changes; an object is live while the object table still holds
	// it at its own index (UObject::Index, +4).
	bool Live(void* obj)
	{
		if (!obj) return false;
		INT index = *(INT*)((BYTE*)obj + 4);
		return index >= 0 && index < objects->ArrayNum && ((void**)objects->Data)[index] == obj;
	}

	const TCHAR* Read(const BridgeProp& p, void* obj)
	{
		value[0] = 0;
		if (p.prop && obj && isA(obj, 0, p.owner)) exportText(p.prop, 0, 0, value, (BYTE*)obj, 0, 0);
		return value;
	}
	bool ReadBool(const BridgeProp& p, void* obj) { return Read(p, obj)[0] == 'T'; }

	// ExportText writes rotators as "(Pitch=..,Yaw=..,Roll=..)".
	void ParseRotator(const TCHAR* text)
	{
		for (const TCHAR* p = text; *p; p++)
		{
			if (p[0] == 'Y' && p[1] == 'a' && p[2] == 'w' && p[3] == '=') state.yaw = (INT)AtoF(p + 4);
			if (p[0] == 'P' && p[1] == 'i' && p[2] == 't' && p[3] == 'c' && p[4] == 'h' && p[5] == '=') state.pitch = (INT)AtoF(p + 6);
		}
	}

	void AfterTick(INT frame)
	{
		if (!bridge) return;
		// The console lives as long as the viewport; the HUD is respawned with each level, so both are
		// looked up again now and then (the object list is only walked every few seconds).
		if (frame - scanFrame >= 120)
		{
			scanFrame = frame;
			if (!consoleClass)
			{
#ifdef GAME_UE2
				const TCHAR* consoles[] = { L"GUIController", L"BaseGUIController" };
				const TCHAR* huds[] = { L"KWHeroController", L"KWGame" };
				const TCHAR* players[] = { L"Actor", L"PlayerController", L"Controller" };
				Resolve(consoleProps, 5, consoles, 2);
				Resolve(hudProps, 1, huds, 2);
				Resolve(playerProps, 2, players, 3);
				playerClass = FindClass(L"PlayerController");
				consoleClass = FindClass(L"GUIController");
#else
				const TCHAR* consoles[] = { L"HPConsole", L"baseConsole", L"WindowConsole", L"Console" };
				const TCHAR* huds[] = { L"baseHUD", L"HUD" };
				const TCHAR* players[] = { L"Actor", L"PlayerPawn" };
				Resolve(consoleProps, 5, consoles, 4);
				Resolve(hudProps, 1, huds, 2);
				Resolve(playerProps, 2, players, 1);
				playerClass = FindClass(L"PlayerPawn");
				consoleClass = FindClass(L"Console");
#endif
				cameraClass = FindClass(L"BaseCam");
				hudClass = hudProps[0].owner;
				state.found = 0;
				for (INT i = 0; i < 5; i++) if (consoleProps[i].prop) state.found |= 1 << i;
				if (hudProps[0].prop) state.found |= 1 << 8;
				if (playerProps[0].prop) state.found |= 1 << 9;
				if (playerProps[1].prop) state.found |= 1 << 10;
			}
			if (consoleClass) console = FindInstance(consoleClass);
			if (hudClass) hud = FindInstance(hudClass);
			if (playerClass) player = FindInstance(playerClass);
			if (cameraClass) camera = FindInstance(cameraClass);
#ifdef GAME_GESTURE_CLASS
			if (!gestureClass)
			{
				const TCHAR* classes[] = { GAME_GESTURE_CLASS };
				gestureClass = FindClass(GAME_GESTURE_CLASS);
				if (gestureClass) Resolve(gestureProps, 3, classes, 1);
			}
#endif
		}
		if (!Live(console)) console = 0;
		if (!Live(hud)) hud = 0;
		if (!Live(player)) player = 0;
		if (!Live(camera)) camera = 0;
		state.menu = ReadBool(consoleProps[0], console) || ReadBool(consoleProps[1], console) || ReadBool(consoleProps[2], console);
		state.cutscene = ReadBool(hudProps[0], hud);
		state.mouseX = AtoF(Read(consoleProps[3], console));
		state.mouseY = AtoF(Read(consoleProps[4], console));
		ParseRotator(Read(playerProps[0], camera));
		state.fov = AtoF(Read(playerProps[1], player));
#ifdef GAME_GESTURE_CLASS
		// A level can hold several lesson actors; the one in its drawing state counts. Looked for
		// twice a second while none is drawing.
		if (gestureActor && (!Live(gestureActor) || !Drawing(gestureActor))) gestureActor = 0;
		if (!gestureActor && gestureClass && frame % 15 == 0)
		{
			void** list = (void**)objects->Data;
			for (INT i = 0; i < objects->ArrayNum && !gestureActor; i++)
				if (list[i] && isA(list[i], 0, gestureClass) && Drawing(list[i])) gestureActor = list[i];
		}
		state.gesture = gestureActor != 0;
		state.gestureX = gestureActor ? AtoF(Read(gestureProps[0], gestureActor)) : 0;
		state.gestureY = gestureActor ? AtoF(Read(gestureProps[1], gestureActor)) : 0;
		state.gestureScale = gestureActor ? AtoF(Read(gestureProps[2], gestureActor)) : 1;
#endif
		UpdateWatches(frame);
		bridge(&state);
	}
};
