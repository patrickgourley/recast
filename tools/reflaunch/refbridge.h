// Reports game state the native runtime's touch and Pencil input needs: whether a menu is up,
// whether a cutscene is playing, and where the menu cursor is. Each frame it calls
// RecompBridge(state) in KERNEL32, which only the native runtime provides; under Wine the lookup
// fails and the bridge stays off.

struct BridgeState
{
	INT version;          // 2
	INT menu;             // a menu (UWindow or the game's book) is open
	INT cutscene;         // a cutscene is playing (the HUD's cutscene mode)
	float mouseX, mouseY; // menu cursor, in the console's 640x480 space
	INT found;            // bit mask of the properties found, for diagnostics
	INT yaw, pitch;       // the camera's rotation (65536 units per turn)
	float fov;            // the player's horizontal field of view, degrees
};

typedef void (__stdcall* RecompBridgeFn)(BridgeState* state);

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
	BridgeProp consoleProps[5] = { { L"bUWindowActive" }, { L"bMenuMode" }, { L"bInGameMenuUp" }, { L"MouseX" }, { L"MouseY" } };
	BridgeProp hudProps[1] = { { L"bCutSceneMode" } };
	// HP2 views the world through its own camera actor (BaseCam), not the player's ViewRotation.
	BridgeProp playerProps[2] = { { L"Rotation" }, { L"FovAngle" } };
	BridgeState state;
	TCHAR value[256];

	void* FindClass(const TCHAR* name) { return findObject(classClass, (void*)-1, name, 0); }

	// Properties are found on the first class in the list that declares them, else on any class.
	void Resolve(BridgeProp* props, INT count, const TCHAR* const* classes, INT classCount)
	{
		for (INT i = 0; i < count; i++)
		{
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
		state.version = 2;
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
				const TCHAR* consoles[] = { L"HPConsole", L"baseConsole", L"WindowConsole", L"Console" };
				const TCHAR* huds[] = { L"baseHUD", L"HUD" };
				const TCHAR* players[] = { L"Actor", L"PlayerPawn" };
				Resolve(consoleProps, 5, consoles, 4);
				Resolve(hudProps, 1, huds, 2);
				Resolve(playerProps, 2, players, 1);
				playerClass = FindClass(L"PlayerPawn");
				cameraClass = FindClass(L"BaseCam");
				consoleClass = FindClass(L"Console");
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
		bridge(&state);
	}
};
