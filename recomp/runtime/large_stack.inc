// Guest recursion runs on the host stack (garbage collection needs more than 256 KB on Willow), and
// iOS fixes the main thread's stack at 1 MB. UIKit needs the main thread, so instead of moving the game
// to another thread this switches the main thread onto a larger stack for the game's lifetime (arm64).
// Android gives SDL's thread a large stack from the start instead (platform/android/build_deps.sh).
static int LargeStackArgc, LargeStackResult;
static char** LargeStackArgv;
static int GuestMain(int argc, char** argv);
static void LargeStackEntry() { LargeStackResult = GuestMain(LargeStackArgc, LargeStackArgv); }

static int RunOnLargeStack(int argc, char** argv)
{
	const size_t size = 256u << 20;
	void* stack = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (stack == MAP_FAILED) return GuestMain(argc, argv);
	LargeStackArgc = argc; LargeStackArgv = argv;
	uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)15;
	void (*entry)() = LargeStackEntry;
	asm volatile(
		"mov x19, sp\n"
		"mov sp, %0\n"
		"blr %1\n"
		"mov sp, x19\n"
		:
		: "r"(top), "r"(entry)
		: "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17",
		  "x19", "x30", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
		  "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31", "memory", "cc");
	return LargeStackResult;
}
