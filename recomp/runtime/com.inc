// COM interfaces for emulated DirectX objects: a guest vtable whose slots call host functions.
// Included into runtime.cpp before the DirectX emulation.

// Slot -> (argument bytes after this, implementation). Missing slots stop the game with the
// interface and slot named, so a method the game needs shows up at once.
using ComMethods = std::map<int, std::pair<int, std::function<uint32_t(CPU*, uint32_t)>>>;

static uint32_t MakeComVTable(int slots, const char* iface, ComMethods methods)
{
	uint32_t vt = Heap.Alloc(4 * slots);
	for (int i = 0; i < slots; i++)
	{
		auto it = methods.find(i);
		std::string name = std::string(iface) + "::" + std::to_string(i);
		if (it != methods.end())
			W32(vt + 4 * i, HostFunction(strdup(name.c_str()), 4 + it->second.first, false, it->second.second));
		else
			W32(vt + 4 * i, HostFunction(strdup(name.c_str()), 0, true, [name](CPU* c, uint32_t) -> uint32_t {
				fatal("COM method %s not implemented (called from %08x)", name.c_str(), R32(c->r[4].e));
				return 0; }));
	}
	return vt;
}

static uint32_t NewComInstance(uint32_t vtable, uint32_t size = 16)
{
	uint32_t obj = Heap.Alloc(size);
	W32(obj, vtable);
	return obj;
}
