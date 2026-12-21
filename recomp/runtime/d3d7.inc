// DirectDraw 7 / Direct3D 7 emulation for the recompiled D3DDrv.dll, rendered with SDL3's GPU API
// (Metal). Included into runtime.cpp after host_sdl.inc.
//
// COM objects live in guest memory as { vtable, id }; every method is a host function. D3DDrv
// draws pre-transformed (XYZRHW) or untransformed vertices from vertex buffers or user memory;
// each draw is converted to clip space on the CPU and recorded with a snapshot of the render and
// texture-stage state. The frame is replayed on the GPU when D3DDrv presents (Flip, or a Blt to
// the primary surface), through one shader that emulates the fixed-function texture stages.

// ---------------------------------------------------------------------------------------------
// Emulated objects

enum class ComKind { DirectDraw, Direct3D, Surface, Device, VertexBuffer, Clipper, Palette, Gamma };

struct DSurface
{
	uint32_t guest = 0;
	uint32_t w = 0, h = 0, pitch = 0, bpp = 32;
	uint32_t caps = 0, caps2 = 0;
	uint32_t pfFlags = 0x40, rMask = 0xFF0000, gMask = 0xFF00, bMask = 0xFF, aMask = 0xFF000000;
	uint32_t bits = 0;               // guest pixel memory
	uint32_t backBuffer = 0;         // attached back buffer surface (guest object)
	uint32_t zBuffer = 0;            // attached z buffer
	uint32_t nextMip = 0;            // next smaller mip level
	uint32_t root = 0;               // first level of the mip chain (self for the top level)
	int level = 0, levels = 1;
	uint32_t colorKey = 0; bool hasColorKey = false;
	uint32_t palette = 0;            // IDirectDrawPalette for 8-bit palettized textures
	uint32_t fourcc = 0;             // DXT1..DXT5 compressed surfaces
	bool dirty = true;
	bool renderTarget = false;       // drawn into on the GPU (render-to-texture), never uploaded
	SDL_GPUTexture* tex = nullptr;   // on the root only
	uint32_t texW = 0, texH = 0;
	int refs = 1;
};

struct DVertexBuffer { uint32_t guest = 0; uint32_t fvf = 0, count = 0, stride = 0, bits = 0; };

static std::unordered_map<uint32_t, ComKind> ComKinds;      // guest object -> kind
static std::unordered_map<uint32_t, DSurface> Surfaces;     // guest object -> surface
static std::unordered_map<uint32_t, DVertexBuffer> VBuffers;
static uint32_t DisplayW = 1280, DisplayH = 960, DisplayBpp = 32;
struct DPalette { uint32_t entries[256] = {}; bool alpha = false; };
static std::unordered_map<uint32_t, DPalette> Palettes;
static std::map<ComKind, uint32_t> ComVTables;
static uint32_t PrimarySurface = 0, RenderTarget = 0;
static uint32_t TheDevice = 0, TheD3D = 0, TheDDraw = 0;
static uint16_t GammaRamp[3][256];
static bool GammaSet = false;

static uint32_t NewComObject(ComKind kind)
{
	uint32_t obj = Heap.Alloc(16);
	W32(obj, ComVTables[kind]);
	ComKinds[obj] = kind;
	return obj;
}

// ---------------------------------------------------------------------------------------------
// Recorded frame

// Texture coordinates are (u, v, q): projected coordinates are divided per pixel, as D3D does.
struct HostVertex { float pos[4]; uint8_t diffuse[4]; uint8_t specular[4]; float uv0[3] = { 0, 0, 1 }; float uv1[3] = { 0, 0, 1 }; };

struct FragUniforms
{
	int32_t colorop[4], colorarg1[4], colorarg2[4];
	int32_t alphaop[4], alphaarg1[4], alphaarg2[4];
	int32_t border[4];               // per stage: 1 for U, 2 for V addressed D3DTADDRESS_BORDER
	int32_t misc[4];                 // texmask, alphafunc, fog enable, specular enable
	float alpharef[4];
	float fogColor[4];
	float tfactor[4];
};

struct PipelineKey
{
	uint8_t blend, src, dst, zenable, zwrite, zfunc, cull, zbias;
	bool operator<(const PipelineKey& o) const { return memcmp(this, &o, sizeof *this) < 0; }
};
struct SamplerKey
{
	uint8_t mag, min, mip, u, v;
	bool operator<(const SamplerKey& o) const { return memcmp(this, &o, sizeof *this) < 0; }
};

struct DrawCmd
{
	bool isClear = false;
	uint32_t clearFlags = 0, clearColor = 0; float clearZ = 1;
	uint32_t first = 0, count = 0;
	PipelineKey pipe{};
	uint32_t tex[2] = { 0, 0 };
	SamplerKey samp[2]{};
	FragUniforms u{};
};

static std::vector<HostVertex> FrameVerts;
static std::vector<DrawCmd> FrameCmds;
// Draws into textures (render-to-texture), in the order the game made them; each pass targets the
// top level of a texture.
struct TargetPass { uint32_t target; std::vector<DrawCmd> cmds; };
static std::vector<TargetPass> TargetPasses;
static uint32_t RS[256];
static uint32_t TSS[8][32];
static uint32_t StageTex[8];
static float Transforms[4][16]; // world, view, projection (D3DTRANSFORMSTATE 1, 2, 3 and world 256)
static struct { uint32_t x, y, w, h; float minz, maxz; } Viewport7 = { 0, 0, 640, 480, 0, 1 };

static void ResetDeviceState()
{
	memset(RS, 0, sizeof RS);
	RS[7] = 1; RS[14] = 1; RS[23] = 4; RS[22] = 3; RS[19] = 2; RS[20] = 1; RS[25] = 8; RS[60] = 0xFFFFFFFF;
	memset(TSS, 0, sizeof TSS);
	for (int s = 0; s < 8; s++)
	{
		TSS[s][1] = s == 0 ? 4 : 1; TSS[s][2] = 2; TSS[s][3] = 1;
		TSS[s][4] = s == 0 ? 2 : 1; TSS[s][5] = 2; TSS[s][6] = 1;
		TSS[s][11] = s; TSS[s][13] = 1; TSS[s][14] = 1; TSS[s][16] = 2; TSS[s][17] = 2; TSS[s][18] = 1;
	}
	memset(StageTex, 0, sizeof StageTex);
	for (auto& m : Transforms) { memset(m, 0, sizeof m); m[0] = m[5] = m[10] = m[15] = 1; }
}

static uint32_t FvfStride(uint32_t fvf)
{
	uint32_t s = 0;
	switch (fvf & 0xE)
	{
	case 0x2: s += 12; break; case 0x4: s += 16; break;
	case 0x6: s += 16; break; case 0x8: s += 20; break; case 0xA: s += 24; break; case 0xC: s += 28; break; case 0xE: s += 32; break;
	}
	if (fvf & 0x10) s += 12;
	if (fvf & 0x20) s += 4;
	if (fvf & 0x40) s += 4;
	if (fvf & 0x80) s += 4;
	uint32_t ntex = (fvf >> 8) & 0xF;
	for (uint32_t i = 0; i < ntex; i++)
	{
		uint32_t sz = (fvf >> (16 + 2 * i)) & 3;
		s += sz == 0 ? 8 : sz == 1 ? 12 : sz == 2 ? 16 : 4;
	}
	return s;
}

static void MatMul(const float* a, const float* b, float* out)
{
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] + a[r * 4 + 2] * b[2 * 4 + c] + a[r * 4 + 3] * b[3 * 4 + c];
}

static HostVertex ConvertVertex(uint32_t p, uint32_t fvf, const float* wvp)
{
	HostVertex v{};
	uint32_t o = 0;
	float x = RF32(p), y = RF32(p + 4), z = RF32(p + 8);
	if ((fvf & 0xE) == 0x4)
	{
		float rhw = RF32(p + 12);
		float w = rhw != 0 ? 1.0f / rhw : 1.0f;
		// D3D7 samples pixels at integer coordinates, Metal at +0.5.
		float nx = (x + 0.5f - (float)Viewport7.x) / (float)Viewport7.w * 2.0f - 1.0f;
		float ny = 1.0f - (y + 0.5f - (float)Viewport7.y) / (float)Viewport7.h * 2.0f;
		v.pos[0] = nx * w; v.pos[1] = ny * w; v.pos[2] = z * w; v.pos[3] = w;
		o = 16;
	}
	else
	{
		// Row vectors, D3D style: clip = (x y z 1) * World * View * Projection.
		float in[4] = { x, y, z, 1 };
		for (int c = 0; c < 4; c++) v.pos[c] = in[0] * wvp[c] + in[1] * wvp[4 + c] + in[2] * wvp[8 + c] + in[3] * wvp[12 + c];
		uint32_t blend = (fvf & 0xE) == 0x2 ? 0 : ((fvf & 0xE) - 4) / 2;
		o = 12 + 4 * blend;
	}
	if (fvf & 0x10) o += 12;
	if (fvf & 0x20) o += 4;
	uint32_t diffuse = 0xFFFFFFFF, specular = 0xFF000000;
	if (fvf & 0x40) { diffuse = R32(p + o); o += 4; }
	if (fvf & 0x80) { specular = R32(p + o); o += 4; }
	memcpy(v.diffuse, &diffuse, 4);   // BGRA in memory
	memcpy(v.specular, &specular, 4);
	uint32_t ntex = (fvf >> 8) & 0xF;
	float uv[4][2] = {};
	for (uint32_t i = 0; i < ntex; i++)
	{
		uint32_t sz = (fvf >> (16 + 2 * i)) & 3;
		if (i < 4) { uv[i][0] = RF32(p + o); uv[i][1] = sz == 3 ? 0 : RF32(p + o + 4); }
		o += sz == 0 ? 8 : sz == 1 ? 12 : sz == 2 ? 16 : 4;
	}
	uint32_t i0 = TSS[0][11] & 3, i1 = TSS[1][11] & 3;
	v.uv0[0] = uv[i0][0]; v.uv0[1] = uv[i0][1];
	v.uv1[0] = uv[i1][0]; v.uv1[1] = uv[i1][1];
	return v;
}

static uint32_t SurfaceRoot(uint32_t s) { auto it = Surfaces.find(s); return it == Surfaces.end() ? 0 : it->second.root; }

static void SnapshotDrawState(DrawCmd& cmd)
{
	cmd.pipe.blend = RS[27] ? 1 : 0;
	cmd.pipe.src = (uint8_t)RS[19]; cmd.pipe.dst = (uint8_t)RS[20];
	cmd.pipe.zenable = RS[7] ? 1 : 0; cmd.pipe.zwrite = RS[14] ? 1 : 0; cmd.pipe.zfunc = (uint8_t)RS[23];
	cmd.pipe.cull = (uint8_t)RS[22]; cmd.pipe.zbias = (uint8_t)std::min<uint32_t>(RS[47], 16);
	uint32_t texmask = 0;
	for (int s = 0; s < 2; s++)
	{
		cmd.tex[s] = SurfaceRoot(StageTex[s]);
		if (cmd.tex[s]) texmask |= 1u << s;
		cmd.samp[s] = { (uint8_t)TSS[s][16], (uint8_t)TSS[s][17], (uint8_t)TSS[s][18], (uint8_t)TSS[s][13], (uint8_t)TSS[s][14] };
	}
	FragUniforms& u = cmd.u;
	for (int s = 0; s < 4; s++)
	{
		u.colorop[s] = (int)TSS[s][1]; u.colorarg1[s] = (int)TSS[s][2]; u.colorarg2[s] = (int)TSS[s][3];
		u.alphaop[s] = (int)TSS[s][4]; u.alphaarg1[s] = (int)TSS[s][5]; u.alphaarg2[s] = (int)TSS[s][6];
		u.border[s] = (TSS[s][13] == 4 ? 1 : 0) | (TSS[s][14] == 4 ? 2 : 0);
	}
	u.misc[0] = (int)texmask;
	u.misc[1] = RS[15] ? (int)RS[25] : 8;
	u.misc[2] = RS[28] ? 1 : 0;
	u.misc[3] = RS[29] ? 1 : 0;
	u.alpharef[0] = (float)(RS[24] & 0xFF) / 255.0f;
	auto unpack = [](uint32_t c, float* out) { out[0] = ((c >> 16) & 0xFF) / 255.0f; out[1] = ((c >> 8) & 0xFF) / 255.0f; out[2] = (c & 0xFF) / 255.0f; out[3] = (c >> 24) / 255.0f; };
	unpack(RS[34], u.fogColor);
	unpack(RS[60], u.tfactor);
}

static std::map<std::string, int> DrawStats;
static void ConvertSurface(const struct DSurface& s, std::vector<uint32_t>& out);
static void GpuSubmitPart();
static void RecordDraw(uint32_t primType, uint32_t fvf, uint32_t verts, uint32_t nverts, const std::vector<uint32_t>* indices)
{
	if (getenv("RECOMP_D3D_TRACE"))
	{
		char key[160];
		uint32_t t0 = SurfaceRoot(StageTex[0]);
		const DSurface* ts = t0 && Surfaces.count(t0) ? &Surfaces[t0] : nullptr;
		snprintf(key, sizeof key, "prim=%u fvf=%x tex=%ux%u bpp=%u pf=%x a=%x ck=%d rsck=%u blend=%u/%u/%u at=%u/%u/%x aop0=%u/%u cop0=%u/%u", primType, fvf,
			ts ? ts->w : 0, ts ? ts->h : 0, ts ? ts->bpp : 0, ts ? ts->pfFlags : 0, ts ? ts->aMask : 0, ts ? (int)ts->hasColorKey : -1, RS[41],
			RS[27], RS[19], RS[20], RS[15], RS[25], RS[24], TSS[0][4], TSS[0][5], TSS[0][1], TSS[0][2]);
		DrawStats[key]++;
		if (DrawStats[key] == 1 && nverts)
		{
			float wv[16], wvp[16]; MatMul(Transforms[0], Transforms[1], wv); MatMul(wv, Transforms[2], wvp);
			HostVertex hv = ConvertVertex(verts, fvf, wvp);
			fprintf(stderr, "d3d: %s first vertex raw=(%g %g %g %g) clip=(%g %g %g %g) uv=(%g %g)\n", key, RF32(verts), RF32(verts + 4), RF32(verts + 8), RF32(verts + 12), hv.pos[0], hv.pos[1], hv.pos[2], hv.pos[3], hv.uv0[0], hv.uv0[1]);
		}
	}
	static const int dumpFrame = getenv("RECOMP_D3D_DUMPFRAME") ? atoi(getenv("RECOMP_D3D_DUMPFRAME")) : -1;
	if ((int)GuiFrameCount + 1 == dumpFrame)
	{
		uint32_t t0 = SurfaceRoot(StageTex[0]);
		const DSurface* ts = t0 && Surfaces.count(t0) ? &Surfaces[t0] : nullptr;
		uint32_t zeroAlpha = 0, total = 0;
		if (ts) { std::vector<uint32_t> px; ConvertSurface(*ts, px); for (uint32_t v : px) { total++; if ((v >> 24) < 0x80) zeroAlpha++; } }
		fprintf(stderr, "draw: fvf=%x n=%u bpp=%u pf=%x ck=%d pal=%x fourcc=%x tex=%x %ux%u transparent=%u/%u blend=%u/%u/%u at=%u/%u/%x cop0=%u/%u/%u aop0=%u/%u/%u cop1=%u diffuse0=%08x\n", fvf, nverts, ts ? ts->bpp : 0, ts ? ts->pfFlags : 0, ts ? (int)ts->hasColorKey : -1, ts ? ts->palette : 0, ts ? ts->fourcc : 0, t0, ts ? ts->w : 0, ts ? ts->h : 0, zeroAlpha, total,
			RS[27], RS[19], RS[20], RS[15], RS[25], RS[24], TSS[0][1], TSS[0][2], TSS[0][3], TSS[0][4], TSS[0][5], TSS[0][6], TSS[1][1], R32(verts + 16));
	}
	if (!nverts) return;
	float wv[16], wvp[16];
	MatMul(Transforms[0], Transforms[1], wv);
	MatMul(wv, Transforms[2], wvp);
	uint32_t stride = FvfStride(fvf);
	auto vertexAt = [&](uint32_t i) { return ConvertVertex(verts + i * stride, fvf, wvp); };
	std::vector<uint32_t> order;
	uint32_t n = indices ? (uint32_t)indices->size() : nverts;
	auto idx = [&](uint32_t i) { return indices ? (*indices)[i] : i; };
	switch (primType)
	{
	case 4: for (uint32_t i = 0; i + 2 < n; i += 3) { order.push_back(idx(i)); order.push_back(idx(i + 1)); order.push_back(idx(i + 2)); } break;
	case 5: for (uint32_t i = 0; i + 2 < n; i++) { if (i & 1) { order.push_back(idx(i + 1)); order.push_back(idx(i)); } else { order.push_back(idx(i)); order.push_back(idx(i + 1)); } order.push_back(idx(i + 2)); } break;
	case 6: for (uint32_t i = 1; i + 1 < n; i++) { order.push_back(idx(0)); order.push_back(idx(i)); order.push_back(idx(i + 1)); } break;
	default: return; // points and lines are not used for gameplay rendering
	}
	if (order.empty()) return;

	GpuSubmitPart();
	DrawCmd cmd;
	cmd.first = (uint32_t)FrameVerts.size();
	cmd.count = (uint32_t)order.size();
	std::vector<HostVertex> converted(nverts);
	std::vector<bool> done(nverts, false);
	for (uint32_t i : order)
	{
		if (i >= nverts) { FrameVerts.push_back(HostVertex{}); continue; }
		if (!done[i]) { converted[i] = vertexAt(i); done[i] = true; }
		FrameVerts.push_back(converted[i]);
	}
	SnapshotDrawState(cmd);
	FrameCmds.push_back(cmd);
}

// ---------------------------------------------------------------------------------------------
// GPU backend

static SDL_GPUDevice* Gpu;
static SDL_GPUShader* GpuVS;
static SDL_GPUShader* GpuFS;
static SDL_GPUTexture* GpuColor;
static SDL_GPUTexture* GpuDepth;
static uint32_t GpuTargetW, GpuTargetH;
static bool GpuMainContinued;  // part of this frame is already on GpuColor/GpuDepth (GpuSubmitPart)
static SDL_GPUBuffer* GpuVB;
static uint32_t GpuVBSize;
static SDL_GPUTexture* GpuWhite;
static std::map<PipelineKey, SDL_GPUGraphicsPipeline*> GpuPipelines;
static std::map<SamplerKey, SDL_GPUSampler*> GpuSamplers;
static bool GpuWindowClaimed;
static SDL_GPUShader* GpuPresentVS;
static SDL_GPUShader* GpuPresentFS;
static SDL_GPUGraphicsPipeline* GpuPresentPipe;
static SDL_GPUSampler* GpuPresentSampler;
static SDL_GPUTextureFormat GpuSwapFormat = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
static SDL_GPUTextureFormat GpuDepthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;

// The shaders are Metal source here and, on Android (Vulkan), SPIR-V compiled from shaders/ by
// platform/android/build_android.sh; the two sets must match.
#ifdef __ANDROID__
#include "spirv_shaders.h"
#define GPU_SHADER_FORMAT SDL_GPU_SHADERFORMAT_SPIRV
#define SPIRV(name) spirv_##name, sizeof(spirv_##name)
#else
#define GPU_SHADER_FORMAT SDL_GPU_SHADERFORMAT_MSL
#define SPIRV(name) nullptr, 0
#endif

static SDL_GPUShader* GpuShader(const char* msl, const char* mslEntry, const Uint8* spirv, size_t spirvSize,
	SDL_GPUShaderStage stage, Uint32 samplers, Uint32 uniformBuffers)
{
	SDL_GPUShaderCreateInfo si = {};
	if (spirv) { si.code = spirv; si.code_size = spirvSize; si.entrypoint = "main"; }
	else { si.code = (const Uint8*)msl; si.code_size = strlen(msl); si.entrypoint = mslEntry; }
	si.format = GPU_SHADER_FORMAT; si.stage = stage;
	si.num_samplers = samplers; si.num_uniform_buffers = uniformBuffers;
	return SDL_CreateGPUShader(Gpu, &si);
}

static const char* GpuShaderSource = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VIn { float4 pos [[attribute(0)]]; float4 diffuse [[attribute(1)]]; float4 specular [[attribute(2)]]; float3 uv0 [[attribute(3)]]; float3 uv1 [[attribute(4)]]; };
struct VOut { float4 pos [[position]]; float4 diffuse; float4 specular; float3 uv0; float3 uv1; };
vertex VOut vs_main(VIn in [[stage_in]]) {
	VOut o; o.pos = in.pos; o.diffuse = in.diffuse.bgra; o.specular = in.specular.bgra; o.uv0 = in.uv0; o.uv1 = in.uv1; return o;
}
struct FragU { int4 colorop, colorarg1, colorarg2, alphaop, alphaarg1, alphaarg2, border, misc; float4 alpharef, fogColor, tfactor; };
// D3DTADDRESS_BORDER, which Metal samplers can't express here: outside the texture is transparent black.
static float4 bordered(float4 texel, float2 uv, int border) {
	bool outside = ((border & 1) && (uv.x < 0.0 || uv.x > 1.0)) || ((border & 2) && (uv.y < 0.0 || uv.y > 1.0));
	return outside ? float4(0.0) : texel;
}
static float4 arg(int a, float4 diffuse, float4 current, float4 tex, float4 tfactor, float4 specular) {
	float4 r;
	switch (a & 0xF) { case 0: r = diffuse; break; case 1: r = current; break; case 2: r = tex; break; case 3: r = tfactor; break; case 4: r = specular; break; default: r = current; break; }
	if (a & 0x10) r = 1.0 - r;
	if (a & 0x20) r = float4(r.a);
	return r;
}
static float4 op(int o, float4 a1, float4 a2, float4 diffuse, float4 current, float4 tex, float4 tfactor) {
	switch (o) {
	case 2: return a1;
	case 3: return a2;
	case 4: return a1 * a2;
	case 5: return saturate(a1 * a2 * 2.0);
	case 6: return saturate(a1 * a2 * 4.0);
	case 7: return saturate(a1 + a2);
	case 8: return saturate(a1 + a2 - 0.5);
	case 9: return saturate((a1 + a2 - 0.5) * 2.0);
	case 10: return saturate(a1 - a2);
	case 11: return saturate(a1 + a2 - a1 * a2);
	case 12: return mix(a2, a1, diffuse.a);
	case 13: return mix(a2, a1, tex.a);
	case 14: return mix(a2, a1, tfactor.a);
	case 15: return saturate(a1 + a2 * (1.0 - tex.a));
	case 16: return mix(a2, a1, current.a);
	case 18: return saturate(float4(a1.rgb + a1.a * a2.rgb, a1.a));
	case 19: return saturate(float4(a1.rgb * a2.rgb + a1.a, a1.a));
	case 24: { float d = saturate(dot(a1.rgb - 0.5, a2.rgb - 0.5) * 4.0); return float4(d); }
	default: return a1;
	}
}
fragment float4 fs_main(VOut in [[stage_in]], texture2d<float> t0 [[texture(0)]], texture2d<float> t1 [[texture(1)]],
                        sampler s0 [[sampler(0)]], sampler s1 [[sampler(1)]], constant FragU& u [[buffer(0)]]) {
	float2 uv0 = in.uv0.xy / in.uv0.z, uv1 = in.uv1.xy / in.uv1.z;
	float4 tex0 = (u.misc.x & 1) ? bordered(t0.sample(s0, uv0), uv0, u.border.x) : float4(1.0);
	float4 tex1 = (u.misc.x & 2) ? bordered(t1.sample(s1, uv1), uv1, u.border.y) : float4(1.0);
	float4 current = in.diffuse;
	for (int s = 0; s < 2; s++) {
		int cop = u.colorop[s];
		if (cop <= 1) break;
		float4 tex = s == 0 ? tex0 : tex1;
		float4 c1 = arg(u.colorarg1[s], in.diffuse, current, tex, u.tfactor, in.specular);
		float4 c2 = arg(u.colorarg2[s], in.diffuse, current, tex, u.tfactor, in.specular);
		float3 rgb = op(cop, c1, c2, in.diffuse, current, tex, u.tfactor).rgb;
		float alpha = current.a;
		int aop = u.alphaop[s];
		if (aop > 1) {
			float4 a1 = arg(u.alphaarg1[s], in.diffuse, current, tex, u.tfactor, in.specular);
			float4 a2 = arg(u.alphaarg2[s], in.diffuse, current, tex, u.tfactor, in.specular);
			alpha = op(aop, a1, a2, in.diffuse, current, tex, u.tfactor).a;
		}
		current = float4(rgb, alpha);
	}
	if (u.misc.w != 0) current.rgb = saturate(current.rgb + in.specular.rgb);
	int func = u.misc.y;
	float a = current.a, ref = u.alpharef.x;
	bool pass = true;
	switch (func) { case 1: pass = false; break; case 2: pass = a < ref; break; case 3: pass = a == ref; break; case 4: pass = a <= ref; break;
	                case 5: pass = a > ref; break; case 6: pass = a != ref; break; case 7: pass = a >= ref; break; default: pass = true; break; }
	if (!pass) discard_fragment();
	if (u.misc.z != 0) current.rgb = mix(u.fogColor.rgb, current.rgb, in.specular.a);
	return current;
}
struct PVOut { float4 pos [[position]]; float2 uv; };
vertex PVOut present_vs(uint id [[vertex_id]]) {
	float2 p = float2((id << 1) & 2, id & 2);
	PVOut o; o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0); o.uv = float2(p.x, 1.0 - p.y); return o;
}
struct PresentU { float4 ramp[256]; };
fragment float4 present_fs(PVOut in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], constant PresentU& u [[buffer(0)]]) {
	float3 c = saturate(t.sample(s, in.uv).rgb) * 255.0;
	int3 i = int3(floor(c)); int3 j = min(i + 1, 255); float3 f = c - float3(i);
	float3 lo = float3(u.ramp[i.r].r, u.ramp[i.g].g, u.ramp[i.b].b);
	float3 hi = float3(u.ramp[j.r].r, u.ramp[j.g].g, u.ramp[j.b].b);
	return float4(mix(lo, hi, f), 1.0);
}
)MSL";

static SDL_GPUBlendFactor BlendFactor(uint32_t b)
{
	switch (b)
	{
	case 1: return SDL_GPU_BLENDFACTOR_ZERO; case 2: return SDL_GPU_BLENDFACTOR_ONE;
	case 3: return SDL_GPU_BLENDFACTOR_SRC_COLOR; case 4: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
	case 5: return SDL_GPU_BLENDFACTOR_SRC_ALPHA; case 6: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
	case 7: return SDL_GPU_BLENDFACTOR_DST_ALPHA; case 8: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
	case 9: return SDL_GPU_BLENDFACTOR_DST_COLOR; case 10: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
	case 11: return SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE;
	default: return SDL_GPU_BLENDFACTOR_ONE;
	}
}
static SDL_GPUCompareOp CompareOp(uint32_t f)
{
	switch (f)
	{
	case 1: return SDL_GPU_COMPAREOP_NEVER; case 2: return SDL_GPU_COMPAREOP_LESS; case 3: return SDL_GPU_COMPAREOP_EQUAL;
	case 4: return SDL_GPU_COMPAREOP_LESS_OR_EQUAL; case 5: return SDL_GPU_COMPAREOP_GREATER; case 6: return SDL_GPU_COMPAREOP_NOT_EQUAL;
	case 7: return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL; default: return SDL_GPU_COMPAREOP_ALWAYS;
	}
}

static bool GpuInit()
{
	if (Gpu) return true;
	static bool failed = false;
	if (failed) return false;
	SDL_InitSubSystem(SDL_INIT_VIDEO);
	// SDL requires these Vulkan features by default; the renderer uses none of them, and older phones'
	// drivers (the Mali-T830's) lack them.
	SDL_PropertiesID props = SDL_CreateProperties();
	SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, GPU_SHADER_FORMAT == SDL_GPU_SHADERFORMAT_SPIRV);
	SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, GPU_SHADER_FORMAT == SDL_GPU_SHADERFORMAT_MSL);
	SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, getenv("RECOMP_GPU_DEBUG") != nullptr);
	SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, false);
	SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, false);
	SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
	Gpu = SDL_CreateGPUDeviceWithProperties(props);
	SDL_DestroyProperties(props);
	if (!Gpu) { failed = true; fprintf(stderr, "recomp: SDL_CreateGPUDevice failed: %s\n", SDL_GetError()); return false; }
	GpuVS = GpuShader(GpuShaderSource, "vs_main", SPIRV(d3d_vert), SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
	GpuFS = GpuShader(GpuShaderSource, "fs_main", SPIRV(d3d_frag), SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
	GpuPresentVS = GpuShader(GpuShaderSource, "present_vs", SPIRV(present_vert), SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
	GpuPresentFS = GpuShader(GpuShaderSource, "present_fs", SPIRV(present_frag), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
	if (!GpuVS || !GpuFS || !GpuPresentVS || !GpuPresentFS)
	{
		fprintf(stderr, "recomp: shader creation failed: %s\n", SDL_GetError());
		for (SDL_GPUShader** s : { &GpuVS, &GpuFS, &GpuPresentVS, &GpuPresentFS })
			if (*s) { SDL_ReleaseGPUShader(Gpu, *s); *s = nullptr; }
		SDL_DestroyGPUDevice(Gpu);
		Gpu = nullptr;
		failed = true;
		return false;
	}
	// 32-bit float depth isn't guaranteed on Vulkan; 16-bit is.
	for (SDL_GPUTextureFormat f : { SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTUREFORMAT_D24_UNORM, SDL_GPU_TEXTUREFORMAT_D16_UNORM })
		if (SDL_GPUTextureSupportsFormat(Gpu, f, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) { GpuDepthFormat = f; break; }
	SDL_GPUSamplerCreateInfo psi = {};
	psi.min_filter = psi.mag_filter = SDL_GPU_FILTER_LINEAR;
	psi.address_mode_u = psi.address_mode_v = psi.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
	GpuPresentSampler = SDL_CreateGPUSampler(Gpu, &psi);
	SDL_GPUTextureCreateInfo ti = {};
	ti.type = SDL_GPU_TEXTURETYPE_2D; ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	ti.width = ti.height = 1; ti.layer_count_or_depth = 1; ti.num_levels = 1;
	GpuWhite = SDL_CreateGPUTexture(Gpu, &ti);
	uint32_t white = 0xFFFFFFFF;
	SDL_GPUTransferBufferCreateInfo tbi = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, 4, 0 };
	SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(Gpu, &tbi);
	memcpy(SDL_MapGPUTransferBuffer(Gpu, tb, false), &white, 4);
	SDL_UnmapGPUTransferBuffer(Gpu, tb);
	SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(Gpu);
	SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cb);
	SDL_GPUTextureTransferInfo src = { tb, 0, 1, 1 };
	SDL_GPUTextureRegion dst = {}; dst.texture = GpuWhite; dst.w = dst.h = dst.d = 1;
	SDL_UploadToGPUTexture(cp, &src, &dst, false);
	SDL_EndGPUCopyPass(cp);
	SDL_SubmitGPUCommandBuffer(cb);
	SDL_ReleaseGPUTransferBuffer(Gpu, tb);
	fprintf(stderr, "recomp: GPU device %s\n", SDL_GetGPUDeviceDriver(Gpu));
	return true;
}

static void GpuEnsureTargets(uint32_t w, uint32_t h)
{
	if (GpuColor && GpuTargetW == w && GpuTargetH == h) return;
	GpuMainContinued = false;
	if (GpuColor) SDL_ReleaseGPUTexture(Gpu, GpuColor);
	if (GpuDepth) SDL_ReleaseGPUTexture(Gpu, GpuDepth);
	SDL_GPUTextureCreateInfo ti = {};
	ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = w; ti.height = h; ti.layer_count_or_depth = 1; ti.num_levels = 1;
	ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	GpuColor = SDL_CreateGPUTexture(Gpu, &ti);
	ti.format = GpuDepthFormat; ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
	GpuDepth = SDL_CreateGPUTexture(Gpu, &ti);
	GpuTargetW = w; GpuTargetH = h;
}

static SDL_GPUGraphicsPipeline* GpuPipeline(const PipelineKey& k)
{
	auto it = GpuPipelines.find(k);
	if (it != GpuPipelines.end()) return it->second;
	SDL_GPUVertexBufferDescription vbd = { 0, sizeof(HostVertex), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0 };
	SDL_GPUVertexAttribute attrs[5] = {
		{ 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(HostVertex, pos) },
		{ 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(HostVertex, diffuse) },
		{ 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(HostVertex, specular) },
		{ 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(HostVertex, uv0) },
		{ 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(HostVertex, uv1) },
	};
	SDL_GPUColorTargetDescription ctd = {};
	ctd.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	ctd.blend_state.enable_blend = k.blend;
	// With blending off the factors should be ignored, but the Android emulator's Vulkan applies them
	// anyway; the game's leftover ZERO/ONE would then keep every pixel as it was.
	ctd.blend_state.src_color_blendfactor = ctd.blend_state.src_alpha_blendfactor = k.blend ? BlendFactor(k.src) : SDL_GPU_BLENDFACTOR_ONE;
	ctd.blend_state.dst_color_blendfactor = ctd.blend_state.dst_alpha_blendfactor = k.blend ? BlendFactor(k.dst) : SDL_GPU_BLENDFACTOR_ZERO;
	ctd.blend_state.color_blend_op = ctd.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
	SDL_GPUGraphicsPipelineCreateInfo pi = {};
	pi.vertex_shader = GpuVS; pi.fragment_shader = GpuFS;
	pi.vertex_input_state.vertex_buffer_descriptions = &vbd; pi.vertex_input_state.num_vertex_buffers = 1;
	pi.vertex_input_state.vertex_attributes = attrs; pi.vertex_input_state.num_vertex_attributes = 5;
	pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
	pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
	// SDL defaults to clamping depth; D3D clips at the near plane, without which triangles that pass
	// behind the camera smear across the screen.
	pi.rasterizer_state.enable_depth_clip = true;
	// Screen-space y is flipped into NDC, which reverses D3D's clockwise-front winding.
	static const bool noCull = getenv("RECOMP_NOCULL") != nullptr;
	pi.rasterizer_state.cull_mode = (k.cull == 1 || noCull) ? SDL_GPU_CULLMODE_NONE : SDL_GPU_CULLMODE_BACK;
	// D3DCULL_CCW (3) culls triangles that wind counter-clockwise on screen, keeping clockwise ones;
	// Metal's winding is in the same (y-down) window space.
	pi.rasterizer_state.front_face = k.cull == 3 ? SDL_GPU_FRONTFACE_CLOCKWISE : SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
	if (k.zbias)
	{
		// The constant bias counts the depth format's smallest steps, tuned on 32-bit float depth
		// (about 2^-23 near the far plane); 24-bit steps are 2^-24 and 16-bit ones 2^-16.
		float unit = GpuDepthFormat == SDL_GPU_TEXTUREFORMAT_D16_UNORM ? 1.0f / 128.0f : GpuDepthFormat == SDL_GPU_TEXTUREFORMAT_D24_UNORM ? 2.0f : 1.0f;
		pi.rasterizer_state.enable_depth_bias = true;
		pi.rasterizer_state.depth_bias_constant_factor = -(float)k.zbias * 4.0f * unit;
		pi.rasterizer_state.depth_bias_slope_factor = -(float)k.zbias * 0.5f;
	}
	static const bool noDepth = getenv("RECOMP_NODEPTH") != nullptr;
	pi.depth_stencil_state.enable_depth_test = k.zenable && !noDepth;
	pi.depth_stencil_state.enable_depth_write = k.zenable && k.zwrite;
	pi.depth_stencil_state.compare_op = CompareOp(k.zfunc);
	pi.target_info.color_target_descriptions = &ctd; pi.target_info.num_color_targets = 1;
	pi.target_info.has_depth_stencil_target = true; pi.target_info.depth_stencil_format = GpuDepthFormat;
	SDL_GPUGraphicsPipeline* p = SDL_CreateGPUGraphicsPipeline(Gpu, &pi);
	if (!p) fprintf(stderr, "recomp: pipeline creation failed: %s\n", SDL_GetError());
	GpuPipelines[k] = p;
	return p;
}

static SDL_GPUSampler* GpuSampler(const SamplerKey& k)
{
	auto it = GpuSamplers.find(k);
	if (it != GpuSamplers.end()) return it->second;
	auto addr = [](uint8_t a) { return a == 2 ? SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT : a == 3 || a == 4 ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT; };
	SDL_GPUSamplerCreateInfo si = {};
	si.mag_filter = k.mag == 1 ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
	si.min_filter = k.min == 1 ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
	si.mipmap_mode = k.mip == 3 ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
	si.address_mode_u = addr(k.u); si.address_mode_v = addr(k.v); si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
	si.max_lod = k.mip <= 1 ? 0.0f : 1000.0f;
	SDL_GPUSampler* s = SDL_CreateGPUSampler(Gpu, &si);
	GpuSamplers[k] = s;
	return s;
}

static uint32_t Rgb565ToRgba(uint16_t c)
{
	uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
	return ((r << 3) | (r >> 2)) | (((g << 2) | (g >> 4)) << 8) | (((b << 3) | (b >> 2)) << 16) | 0xFF000000u;
}

static void DecodeDxt(const DSurface& s, std::vector<uint32_t>& out)
{
	out.assign((size_t)s.w * s.h, 0);
	uint32_t bw = std::max<uint32_t>((s.w + 3) / 4, 1), bh = std::max<uint32_t>((s.h + 3) / 4, 1);
	bool dxt1 = s.fourcc == 0x31545844;
	uint32_t blockBytes = dxt1 ? 8 : 16;
	for (uint32_t by = 0; by < bh; by++)
		for (uint32_t bx = 0; bx < bw; bx++)
		{
			uint32_t blk = s.bits + (by * bw + bx) * blockBytes;
			uint32_t colorBlk = dxt1 ? blk : blk + 8;
			uint16_t c0 = R16(colorBlk), c1 = R16(colorBlk + 2);
			uint32_t idx = R32(colorBlk + 4);
			uint32_t pal[4] = { Rgb565ToRgba(c0), Rgb565ToRgba(c1), 0, 0 };
			auto mixc = [](uint32_t a, uint32_t b, int wa, int wb, int d) {
				uint32_t r = 0;
				for (int k = 0; k < 3; k++) r |= ((((a >> (8 * k)) & 0xFF) * wa + ((b >> (8 * k)) & 0xFF) * wb) / d) << (8 * k);
				return r | 0xFF000000u; };
			if (!dxt1 || c0 > c1) { pal[2] = mixc(pal[0], pal[1], 2, 1, 3); pal[3] = mixc(pal[0], pal[1], 1, 2, 3); }
			else { pal[2] = mixc(pal[0], pal[1], 1, 1, 2); pal[3] = 0; }
			uint8_t alpha[16];
			if (s.fourcc == 0x32545844 || s.fourcc == 0x33545844)
				for (int i = 0; i < 16; i++) { uint32_t a = (R8(blk + i / 2) >> ((i & 1) * 4)) & 15; alpha[i] = (uint8_t)(a * 17); }
			else if (!dxt1)
			{
				uint8_t a0 = R8(blk), a1 = R8(blk + 1);
				uint64_t bits = 0; for (int i = 0; i < 6; i++) bits |= (uint64_t)R8(blk + 2 + i) << (8 * i);
				uint8_t ap[8] = { a0, a1 };
				if (a0 > a1) for (int i = 1; i < 7; i++) ap[i + 1] = (uint8_t)(((7 - i) * a0 + i * a1) / 7);
				else { for (int i = 1; i < 5; i++) ap[i + 1] = (uint8_t)(((5 - i) * a0 + i * a1) / 5); ap[6] = 0; ap[7] = 255; }
				for (int i = 0; i < 16; i++) alpha[i] = ap[(bits >> (3 * i)) & 7];
			}
			for (int py = 0; py < 4; py++)
				for (int px = 0; px < 4; px++)
				{
					uint32_t x = bx * 4 + px, y = by * 4 + py;
					if (x >= s.w || y >= s.h) continue;
					int i = py * 4 + px;
					uint32_t c = pal[(idx >> (2 * i)) & 3];
					if (!dxt1) c = (c & 0xFFFFFF) | ((uint32_t)alpha[i] << 24);
					out[(size_t)y * s.w + x] = c;
				}
		}
}

static void ConvertSurface(const DSurface& s, std::vector<uint32_t>& out)
{
	if (s.fourcc) { DecodeDxt(s, out); return; }
	out.resize((size_t)s.w * s.h);
	const DPalette* pal = nullptr;
	if (s.bpp == 8)
	{
		uint32_t p = s.palette ? s.palette : (Surfaces.count(s.root) ? Surfaces[s.root].palette : 0);
		auto it = Palettes.find(p);
		if (it != Palettes.end()) pal = &it->second;
	}
	auto expand = [](uint32_t v, uint32_t mask) -> uint32_t {
		if (!mask) return 0xFF;
		int shift = __builtin_ctz(mask); uint32_t bits = mask >> shift; uint32_t x = (v & mask) >> shift;
		return bits ? x * 255 / bits : 0; };
	for (uint32_t y = 0; y < s.h; y++)
	{
		uint32_t row = s.bits + y * s.pitch;
		for (uint32_t x = 0; x < s.w; x++)
		{
			uint32_t v = s.bpp == 32 ? R32(row + 4 * x) : s.bpp == 16 ? R16(row + 2 * x) : R8(row + x);
			if (pal)
			{
				// PALETTEENTRY: red, green, blue, flags (alpha with DDPCAPS_ALPHA).
				uint32_t e = pal->entries[v & 0xFF];
				out[(size_t)y * s.w + x] = (e & 0xFFFFFF) | (pal->alpha ? (e & 0xFF000000u) : 0xFF000000u);
				continue;
			}
			uint32_t r = expand(v, s.rMask), g = expand(v, s.gMask), b = expand(v, s.bMask);
			uint32_t a = (s.pfFlags & 1) ? expand(v, s.aMask) : 0xFF;
			if (s.hasColorKey && (v & (s.rMask | s.gMask | s.bMask)) == (s.colorKey & (s.rMask | s.gMask | s.bMask))) a = 0;
			out[(size_t)y * s.w + x] = r | (g << 8) | (b << 16) | (a << 24);
		}
	}
}

static void GpuUploadTexture(SDL_GPUCopyPass* cp, std::vector<SDL_GPUTransferBuffer*>& temps, uint32_t rootObj)
{
	DSurface& root = Surfaces[rootObj];
	if (root.renderTarget) return;
	bool anyDirty = false;
	for (uint32_t s = rootObj; s; s = Surfaces[s].nextMip) anyDirty |= Surfaces[s].dirty;
	if (!anyDirty && root.tex) return;
	if (!root.tex || root.texW != root.w || root.texH != root.h)
	{
		if (root.tex) SDL_ReleaseGPUTexture(Gpu, root.tex);
		int levels = 0;
		for (uint32_t s = rootObj; s; s = Surfaces[s].nextMip) levels++;
		SDL_GPUTextureCreateInfo ti = {};
		ti.type = SDL_GPU_TEXTURETYPE_2D; ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
		ti.width = root.w; ti.height = root.h; ti.layer_count_or_depth = 1; ti.num_levels = (Uint32)levels;
		root.tex = SDL_CreateGPUTexture(Gpu, &ti);
		root.texW = root.w; root.texH = root.h;
		for (uint32_t s = rootObj; s; s = Surfaces[s].nextMip) Surfaces[s].dirty = true;
	}
	int level = 0;
	std::vector<uint32_t> pixels;
	for (uint32_t s = rootObj; s; s = Surfaces[s].nextMip, level++)
	{
		DSurface& surf = Surfaces[s];
		if (!surf.dirty) continue;
		surf.dirty = false;
		ConvertSurface(surf, pixels);
		if (getenv("RECOMP_D3D_TRACE") && level == 0)
		{
			static int shown = 0;
			if (shown++ < 25)
			{
				uint64_t sum[4] = {};
				for (uint32_t p : pixels) for (int k = 0; k < 4; k++) sum[k] += (p >> (8 * k)) & 0xFF;
				size_t n = std::max<size_t>(pixels.size(), 1);
				fprintf(stderr, "d3dtex: %ux%u bpp=%u flags=%x masks=%x/%x/%x/%x levels=%d avg rgba=%llu,%llu,%llu,%llu first=%08x\n", surf.w, surf.h, surf.bpp, surf.pfFlags, surf.rMask, surf.gMask, surf.bMask, surf.aMask, root.levels,
					sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n, R32(surf.bits));
			}
		}
		uint32_t bytes = (uint32_t)pixels.size() * 4;
		SDL_GPUTransferBufferCreateInfo tbi = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, bytes, 0 };
		SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(Gpu, &tbi);
		memcpy(SDL_MapGPUTransferBuffer(Gpu, tb, false), pixels.data(), bytes);
		SDL_UnmapGPUTransferBuffer(Gpu, tb);
		SDL_GPUTextureTransferInfo src = { tb, 0, surf.w, surf.h };
		SDL_GPUTextureRegion dst = {}; dst.texture = root.tex; dst.mip_level = (Uint32)level; dst.w = surf.w; dst.h = surf.h; dst.d = 1;
		SDL_UploadToGPUTexture(cp, &src, &dst, false);
		temps.push_back(tb);
	}
}

static bool GpuSaveShot(SDL_GPUCommandBuffer* cb);
static void TouchOverlayPrepare(SDL_GPUCommandBuffer* cb);
static void TouchOverlayDraw(SDL_GPUCommandBuffer* cb, SDL_GPURenderPass* rp, uint32_t sw, uint32_t sh);

// Replays recorded commands onto a colour and depth target: a render pass per run of draws, each
// started by the clears before it.
static void GpuRunCommands(SDL_GPUCommandBuffer* cb, SDL_GPUTexture* color, SDL_GPUTexture* depth, uint32_t w, uint32_t h, const std::vector<DrawCmd>& cmds)
{
	size_t i = 0;
	bool firstPass = true;
	// Render targets share depth buffers by size, so only the main target keeps its depth between parts.
	bool continued = GpuMainContinued && color == GpuColor;
	while (i < cmds.size() || firstPass)
	{
		SDL_GPUColorTargetInfo ct = {};
		ct.texture = color; ct.load_op = SDL_GPU_LOADOP_LOAD; ct.store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPUDepthStencilTargetInfo dt = {};
		dt.texture = depth; dt.load_op = SDL_GPU_LOADOP_LOAD; dt.store_op = SDL_GPU_STOREOP_STORE;
		dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE; dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		if (firstPass && !continued) { dt.load_op = SDL_GPU_LOADOP_CLEAR; dt.clear_depth = 1.0f; }
		while (i < cmds.size() && cmds[i].isClear)
		{
			const DrawCmd& c = cmds[i++];
			if (c.clearFlags & 1)
			{
				ct.load_op = SDL_GPU_LOADOP_CLEAR;
				ct.clear_color = { ((c.clearColor >> 16) & 0xFF) / 255.0f, ((c.clearColor >> 8) & 0xFF) / 255.0f, (c.clearColor & 0xFF) / 255.0f, 1.0f };
			}
			if (c.clearFlags & 2) { dt.load_op = SDL_GPU_LOADOP_CLEAR; dt.clear_depth = c.clearZ; }
		}
		firstPass = false;
		SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cb, &ct, 1, &dt);
		SDL_GPUViewport vp = { 0, 0, (float)w, (float)h, 0, 1 };
		SDL_SetGPUViewport(rp, &vp);
		if (GpuVB) { SDL_GPUBufferBinding vb = { GpuVB, 0 }; SDL_BindGPUVertexBuffers(rp, 0, &vb, 1); }
		while (i < cmds.size() && !cmds[i].isClear)
		{
			const DrawCmd& c = cmds[i++];
			SDL_GPUGraphicsPipeline* p = GpuPipeline(c.pipe);
			if (!p) continue;
			SDL_BindGPUGraphicsPipeline(rp, p);
			SDL_GPUTextureSamplerBinding tsb[2];
			for (int s = 0; s < 2; s++)
			{
				SDL_GPUTexture* t = (c.tex[s] && Surfaces.count(c.tex[s]) && Surfaces[c.tex[s]].tex) ? Surfaces[c.tex[s]].tex : GpuWhite;
				tsb[s] = { t, GpuSampler(c.samp[s]) };
			}
			SDL_BindGPUFragmentSamplers(rp, 0, tsb, 2);
			SDL_PushGPUFragmentUniformData(cb, 0, &c.u, sizeof c.u);
			SDL_DrawGPUPrimitives(rp, c.count, 1, c.first, 0);
		}
		SDL_EndGPURenderPass(rp);
	}
}

// Textures the game draws into (render-to-texture), rendered before the frame that samples them.
static void GpuRunTargetPasses(SDL_GPUCommandBuffer* cb)
{
	static std::map<std::pair<uint32_t, uint32_t>, SDL_GPUTexture*> depths;
	for (const TargetPass& pass : TargetPasses)
	{
		auto it = Surfaces.find(pass.target);
		if (it == Surfaces.end()) continue;
		DSurface& s = it->second;
		if (!s.tex || s.texW != s.w || s.texH != s.h)
		{
			if (s.tex) SDL_ReleaseGPUTexture(Gpu, s.tex);
			SDL_GPUTextureCreateInfo ti = {};
			ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = s.w; ti.height = s.h; ti.layer_count_or_depth = 1; ti.num_levels = 1;
			ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
			s.tex = SDL_CreateGPUTexture(Gpu, &ti);
			s.texW = s.w; s.texH = s.h;
		}
		SDL_GPUTexture*& depth = depths[{ s.w, s.h }];
		if (!depth)
		{
			SDL_GPUTextureCreateInfo ti = {};
			ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = s.w; ti.height = s.h; ti.layer_count_or_depth = 1; ti.num_levels = 1;
			ti.format = GpuDepthFormat; ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
			depth = SDL_CreateGPUTexture(Gpu, &ti);
		}
		if (s.tex && depth) GpuRunCommands(cb, s.tex, depth, s.w, s.h, pass.cmds);
	}
}

// Uploads what the recorded draws need and replays them onto their targets.
static void GpuRecordFrame(SDL_GPUCommandBuffer* cb, std::vector<SDL_GPUTransferBuffer*>& temps, uint32_t w, uint32_t h)
{
	SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cb);
	auto upload = [&](const std::vector<DrawCmd>& cmds) {
		for (auto& cmd : cmds)
			for (int s = 0; s < 2; s++)
				if (cmd.tex[s] && Surfaces.count(cmd.tex[s])) GpuUploadTexture(cp, temps, cmd.tex[s]); };
	for (const TargetPass& pass : TargetPasses) upload(pass.cmds);
	upload(FrameCmds);
	uint32_t vbytes = (uint32_t)(FrameVerts.size() * sizeof(HostVertex));
	if (vbytes)
	{
		if (vbytes > GpuVBSize)
		{
			if (GpuVB) SDL_ReleaseGPUBuffer(Gpu, GpuVB);
			GpuVBSize = std::max<uint32_t>(vbytes * 2, 1 << 20);
			SDL_GPUBufferCreateInfo bi = { SDL_GPU_BUFFERUSAGE_VERTEX, GpuVBSize, 0 };
			GpuVB = SDL_CreateGPUBuffer(Gpu, &bi);
		}
		SDL_GPUTransferBufferCreateInfo tbi = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, vbytes, 0 };
		SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(Gpu, &tbi);
		memcpy(SDL_MapGPUTransferBuffer(Gpu, tb, false), FrameVerts.data(), vbytes);
		SDL_UnmapGPUTransferBuffer(Gpu, tb);
		SDL_GPUTransferBufferLocation src = { tb, 0 };
		SDL_GPUBufferRegion dst = { GpuVB, 0, vbytes };
		SDL_UploadToGPUBuffer(cp, &src, &dst, false);
		temps.push_back(tb);
	}
	SDL_EndGPUCopyPass(cp);

	GpuRunTargetPasses(cb);
	GpuRunCommands(cb, GpuColor, GpuDepth, w, h, FrameCmds);
}

// UE2 draws every mesh and texture in a level once as it starts (precaching), all in one frame:
// recorded whole, that frame needs hundreds of MB at once, more than a 3 GB phone can spare. Past a
// limit the recorded draws go to the GPU now, and recording carries on onto the same main target once
// the GPU has finished with them (so their upload buffers are freed before the next part).
// Where each frame's time goes (RECOMP_FPS): recording the GPU commands, submitting them, and waiting
// for the display; the rest is the game itself.
static uint64_t FrameRecordNs, FrameSubmitNs, FrameWaitNs, FrameDraws;

static void GpuSubmitPart()
{
	size_t draws = FrameCmds.size();
	for (const TargetPass& pass : TargetPasses) draws += pass.cmds.size();
	if ((FrameVerts.size() * sizeof(HostVertex) < (32u << 20) && draws < 8192) || !GpuInit()) return;
	// The main target keeps its size: the render target set now may be a texture.
	if (!GpuColor)
	{
		DSurface* target = Surfaces.count(RenderTarget) ? &Surfaces[RenderTarget] : nullptr;
		GpuEnsureTargets(target ? target->w : 640, target ? target->h : 480);
	}
	uint64_t t0 = SDL_GetTicksNS();
	FrameDraws += draws;
	SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(Gpu);
	std::vector<SDL_GPUTransferBuffer*> temps;
	GpuRecordFrame(cb, temps, GpuTargetW, GpuTargetH);
	uint64_t t1 = SDL_GetTicksNS();
	FrameRecordNs += t1 - t0;
	SDL_SubmitGPUCommandBuffer(cb);
	for (auto* tb : temps) SDL_ReleaseGPUTransferBuffer(Gpu, tb);
	SDL_WaitForGPUIdle(Gpu);
	FrameSubmitNs += SDL_GetTicksNS() - t1;
	GpuMainContinued = true;
	FrameVerts.clear();
	FrameCmds.clear();
	TargetPasses.clear();
}

static void GpuPresentFrame()
{
	HostPumpEvents();
	if (!GpuInit()) { FrameVerts.clear(); FrameCmds.clear(); TargetPasses.clear(); return; }
	DSurface* target = Surfaces.count(RenderTarget) ? &Surfaces[RenderTarget] : nullptr;
	uint32_t w = target ? target->w : 640, h = target ? target->h : 480;
	GpuEnsureTargets(w, h);
	if (!HostHeadless)
	{
		HostInitWindow((int)w, (int)h);
		if (!GpuWindowClaimed && HostWindow)
		{
			GpuWindowClaimed = SDL_ClaimWindowForGPUDevice(Gpu, HostWindow);
			if (!GpuWindowClaimed) fprintf(stderr, "recomp: cannot draw to the window: %s\n", SDL_GetError());
			// One frame in flight: input shows up on screen a frame sooner.
			if (GpuWindowClaimed) SDL_SetGPUAllowedFramesInFlight(Gpu, 1);
			if (GpuWindowClaimed) GpuSwapFormat = SDL_GetGPUSwapchainTextureFormat(Gpu, HostWindow);
			HostActivate();
		}
	}

	uint64_t t0 = SDL_GetTicksNS();
	FrameDraws += FrameCmds.size();
	for (const TargetPass& pass : TargetPasses) FrameDraws += pass.cmds.size();
	SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(Gpu);
	std::vector<SDL_GPUTransferBuffer*> temps;
	GpuRecordFrame(cb, temps, w, h);
	uint64_t t1 = SDL_GetTicksNS();
	FrameRecordNs += t1 - t0;
	if (GpuWindowClaimed)
	{
		SDL_GPUTexture* swap = nullptr; Uint32 sw = 0, sh = 0;
		// Waiting for the display is host-only work: let the streaming thread run meanwhile.
		GuestGil.unlock();
		bool acquired = SDL_WaitAndAcquireGPUSwapchainTexture(cb, HostWindow, &swap, &sw, &sh);
		FrameWaitNs += SDL_GetTicksNS() - t1;
		GuestGil.lock();
		static int acquireFailures;
		if (!acquired && acquireFailures++ < 3) fprintf(stderr, "recomp: no swapchain image: %s\n", SDL_GetError());
		if (acquired && swap)
		{
			TouchOverlayPrepare(cb);
			if (!GpuPresentPipe)
			{
				SDL_GPUColorTargetDescription ctd = {};
				ctd.format = GpuSwapFormat;
				SDL_GPUGraphicsPipelineCreateInfo pi = {};
				pi.vertex_shader = GpuPresentVS; pi.fragment_shader = GpuPresentFS;
				pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
				pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL; pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
				pi.target_info.color_target_descriptions = &ctd; pi.target_info.num_color_targets = 1;
				GpuPresentPipe = SDL_CreateGPUGraphicsPipeline(Gpu, &pi);
			}
			// Letterbox the 4:3 frame into the window.
			float scale = std::min((float)sw / (float)w, (float)sh / (float)h);
			float dw = w * scale, dh = h * scale;
			SDL_GPUColorTargetInfo ct = {};
			ct.texture = swap; ct.load_op = SDL_GPU_LOADOP_CLEAR; ct.store_op = SDL_GPU_STOREOP_STORE; ct.clear_color = { 0, 0, 0, 1 };
			SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cb, &ct, 1, nullptr);
			SDL_GPUViewport vp = { (sw - dw) * 0.5f, (sh - dh) * 0.5f, dw, dh, 0, 1 };
			SDL_SetGPUViewport(rp, &vp);
			SDL_BindGPUGraphicsPipeline(rp, GpuPresentPipe);
			SDL_GPUTextureSamplerBinding tsb = { GpuColor, GpuPresentSampler };
			SDL_BindGPUFragmentSamplers(rp, 0, &tsb, 1);
			static float ramp[256][4];
			for (int i = 0; i < 256; i++)
				for (int ch = 0; ch < 3; ch++) ramp[i][ch] = GammaSet ? GammaRamp[ch][i] / 65535.0f : i / 255.0f;
			SDL_PushGPUFragmentUniformData(cb, 0, ramp, sizeof ramp);
			SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
			TouchOverlayDraw(cb, rp, sw, sh);
			SDL_EndGPURenderPass(rp);
		}
	}
	uint64_t t2 = SDL_GetTicksNS();
	if (!GpuSaveShot(cb)) SDL_SubmitGPUCommandBuffer(cb);
	for (auto* tb : temps) SDL_ReleaseGPUTransferBuffer(Gpu, tb);
	FrameSubmitNs += SDL_GetTicksNS() - t2;
	FrameVerts.clear();
	FrameCmds.clear();
	TargetPasses.clear();
	GpuMainContinued = false;
	GuiFrameCount++;
	HostScriptedInput();
	if (getenv("RECOMP_FPS") && GuiFrameCount % 300 == 0)
	{
		static double last = 0;
		struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
		double now = ts.tv_sec + ts.tv_nsec * 1e-9;
		if (last)
		{
			double frameMs = (now - last) * 1000.0 / 300.0, record = FrameRecordNs / 300e6, submit = FrameSubmitNs / 300e6, wait = FrameWaitNs / 300e6;
			fprintf(stderr, "recomp: %.1f fps (%ux%u, D3D); per frame %.1f ms: game %.1f, recording %.1f (%llu draws), submit %.1f, waiting for display %.1f\n",
				1000.0 / frameMs, w, h, frameMs, frameMs - record - submit - wait, record, (unsigned long long)(FrameDraws / 300), submit, wait);
		}
		last = now;
		FrameRecordNs = FrameSubmitNs = FrameWaitNs = FrameDraws = 0;
	}
}

// RECOMP_SHOT_DIR / RECOMP_SHOT_EVERY for the GPU path: downloads the frame and writes a BMP.
static bool GpuSaveShot(SDL_GPUCommandBuffer* cb)
{
	const char* dir = getenv("RECOMP_SHOT_DIR");
	if (!dir) return false;
	const char* everyText = getenv("RECOMP_SHOT_EVERY");
	uint32_t every = everyText ? (uint32_t)atoi(everyText) : 30;
	if (!every || (GuiFrameCount + 1) % every) return false;
	uint32_t w = GpuTargetW, h = GpuTargetH, bytes = w * h * 4;
	SDL_GPUTransferBufferCreateInfo tbi = { SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, bytes, 0 };
	SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(Gpu, &tbi);
	SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cb);
	SDL_GPUTextureRegion src = {}; src.texture = GpuColor; src.w = w; src.h = h; src.d = 1;
	SDL_GPUTextureTransferInfo dst = { tb, 0, w, h };
	SDL_DownloadFromGPUTexture(cp, &src, &dst);
	SDL_EndGPUCopyPass(cp);
	SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
	SDL_WaitForGPUFences(Gpu, true, &fence, 1);
	SDL_ReleaseGPUFence(Gpu, fence);
	const uint8_t* px = (const uint8_t*)SDL_MapGPUTransferBuffer(Gpu, tb, false);
	char path[1024];
	snprintf(path, sizeof path, "%s/d3d%05u.bmp", dir, GuiFrameCount + 1);
	if (FILE* f = fopen(path, "wb"))
	{
		uint32_t rowBytes = w * 3, imageSize = rowBytes * h;
		uint8_t hdr[54] = { 'B', 'M' };
		auto put32 = [&](int o, uint32_t v) { memcpy(hdr + o, &v, 4); };
		put32(2, 54 + imageSize); put32(10, 54); put32(14, 40); put32(18, w); put32(22, h); hdr[26] = 1; hdr[28] = 24; put32(34, imageSize);
		fwrite(hdr, 1, 54, f);
		std::vector<uint8_t> row(rowBytes);
		for (int32_t y = (int32_t)h - 1; y >= 0; y--)
		{
			for (uint32_t x = 0; x < w; x++) { const uint8_t* p = px + ((size_t)y * w + x) * 4; row[x * 3] = p[2]; row[x * 3 + 1] = p[1]; row[x * 3 + 2] = p[0]; }
			fwrite(row.data(), 1, rowBytes, f);
		}
		fclose(f);
		fprintf(stderr, "recomp: wrote %s\n", path);
	}
	SDL_UnmapGPUTransferBuffer(Gpu, tb);
	SDL_ReleaseGPUTransferBuffer(Gpu, tb);
	return true;
}

// ---------------------------------------------------------------------------------------------
// COM plumbing

static void FillPixelFormat(uint32_t p, const DSurface& s)
{
	memset(M + p, 0, 32);
	W32(p, 32); W32(p + 4, s.pfFlags); W32(p + 8, s.fourcc); W32(p + 12, s.bpp);
	W32(p + 16, s.rMask); W32(p + 20, s.gMask); W32(p + 24, s.bMask); W32(p + 28, s.aMask);
}

static void FillSurfaceDesc(uint32_t d, const DSurface& s)
{
	memset(M + d, 0, 124);
	W32(d, 124);
	W32(d + 4, 0x1 | 0x2 | 0x4 | 0x1000 | (s.fourcc ? 0x80000 : 0x8) | (s.levels > 1 ? 0x20000 : 0));
	W32(d + 8, s.h); W32(d + 12, s.w); W32(d + 16, s.pitch);
	W32(d + 24, (uint32_t)s.levels);
	W32(d + 36, s.bits);
	FillPixelFormat(d + 72, s);
	W32(d + 104, s.caps); W32(d + 108, s.caps2);
}

// Copies a rectangle between surfaces of the same pixel size (Blt / BltFast between textures).
static void SurfaceCopy(uint32_t dstObj, int32_t dx, int32_t dy, uint32_t srcObj, uint32_t srcRect)
{
	if (!Surfaces.count(dstObj) || !Surfaces.count(srcObj)) return;
	DSurface& d = Surfaces[dstObj];
	DSurface& s = Surfaces[srcObj];
	int32_t sx = 0, sy = 0, w = (int32_t)s.w, h = (int32_t)s.h;
	if (srcRect) { sx = (int32_t)R32(srcRect); sy = (int32_t)R32(srcRect + 4); w = (int32_t)R32(srcRect + 8) - sx; h = (int32_t)R32(srcRect + 12) - sy; }
	if (s.fourcc || d.fourcc)
	{
		if (s.fourcc == d.fourcc) memmove(M + d.bits, M + s.bits, std::min(d.pitch, s.pitch));
		d.dirty = true;
		return;
	}
	uint32_t bpp = s.bpp / 8;
	if (d.bpp != s.bpp) return;
	w = std::min<int32_t>(w, (int32_t)d.w - dx); h = std::min<int32_t>(h, (int32_t)d.h - dy);
	for (int32_t y = 0; y < h; y++)
		memmove(M + d.bits + (uint32_t)(dy + y) * d.pitch + (uint32_t)dx * bpp, M + s.bits + (uint32_t)(sy + y) * s.pitch + (uint32_t)sx * bpp, (size_t)std::max(w, 0) * bpp);
	if (s.hasColorKey) { d.hasColorKey = true; d.colorKey = s.colorKey; }
	d.dirty = true;
}

static uint32_t CreateSurfaceObject(uint32_t w, uint32_t h, uint32_t caps, uint32_t caps2, uint32_t pfDesc)
{
	uint32_t obj = NewComObject(ComKind::Surface);
	DSurface& s = Surfaces[obj];
	s.guest = obj; s.w = std::max<uint32_t>(w, 1); s.h = std::max<uint32_t>(h, 1); s.caps = caps; s.caps2 = caps2; s.root = obj;
	if (pfDesc && (R32(pfDesc + 4) & (0x40 | 0x400 | 0x20 | 0x4)))
	{
		s.pfFlags = R32(pfDesc + 4); s.bpp = R32(pfDesc + 12);
		s.rMask = R32(pfDesc + 16); s.gMask = R32(pfDesc + 20); s.bMask = R32(pfDesc + 24); s.aMask = R32(pfDesc + 28);
		if (s.pfFlags & 0x4) { s.fourcc = R32(pfDesc + 8); s.bpp = 0; }
		if (s.pfFlags & 0x20) s.bpp = 8;
	}
	if (caps & 0x20000) { s.bpp = 32; s.pfFlags = 0x400; s.rMask = s.gMask = s.bMask = s.aMask = 0; }
	if (s.fourcc)
	{
		uint32_t blocks = std::max<uint32_t>((s.w + 3) / 4, 1) * std::max<uint32_t>((s.h + 3) / 4, 1);
		uint32_t bytes = blocks * (s.fourcc == 0x31545844 ? 8 : 16);
		s.pitch = bytes; // DDSD_LINEARSIZE
		s.bits = Heap.Alloc(bytes + 16);
		return obj;
	}
	if (s.bpp == 0) s.bpp = 32;
	s.pitch = ((s.w * s.bpp / 8) + 3) & ~3u;
	s.bits = Heap.Alloc(s.pitch * s.h + 16);
	return obj;
}

static void InitD3D7()
{
	static bool done = false;
	if (done) return;
	done = true;
	ResetDeviceState();
	auto vtable = [](ComKind kind, int slots, const char* iface, ComMethods methods) { ComVTables[kind] = MakeComVTable(slots, iface, std::move(methods)); };
	auto self = [](CPU* c) { return Arg(c, 0); };
	auto addRef = std::make_pair(0, std::function<uint32_t(CPU*, uint32_t)>([](CPU*, uint32_t) { return 1u; }));
	auto release = std::make_pair(0, std::function<uint32_t(CPU*, uint32_t)>([](CPU*, uint32_t) { return 0u; }));
	auto queryInterface = std::make_pair(8, std::function<uint32_t(CPU*, uint32_t)>([](CPU* c, uint32_t) -> uint32_t {
		uint32_t iid = R32(Arg(c, 1)), out = Arg(c, 2);
		if (iid == 0xF5049E77u) { if (!TheD3D) TheD3D = NewComObject(ComKind::Direct3D); W32(out, TheD3D); return 0; }
		if (iid == 0x69C11C3Eu) { W32(out, NewComObject(ComKind::Gamma)); return 0; }
		W32(out, 0); return 0x80004002u; }));
	auto ok = [](int bytes) { return std::make_pair(bytes, std::function<uint32_t(CPU*, uint32_t)>([](CPU*, uint32_t) { return 0u; })); };

	vtable(ComKind::DirectDraw, 30, "IDirectDraw7", {
		{ 0, queryInterface }, { 1, addRef }, { 2, release },
		{ 4, { 12, [](CPU* c, uint32_t) { W32(Arg(c, 2), NewComObject(ComKind::Clipper)); return 0u; } } },
		{ 5, { 16, [](CPU* c, uint32_t) {
			uint32_t obj = NewComObject(ComKind::Palette);
			DPalette& p = Palettes[obj];
			p.alpha = (Arg(c, 1) & 0x400) != 0;
			if (Arg(c, 2)) for (int i = 0; i < 256; i++) p.entries[i] = R32(Arg(c, 2) + 4 * i);
			W32(Arg(c, 3), obj); return 0u; } } },
		{ 6, { 12, [](CPU* c, uint32_t) -> uint32_t {
			uint32_t d = Arg(c, 1), out = Arg(c, 2);
			uint32_t flags = R32(d + 4), caps = R32(d + 104), caps2 = R32(d + 108);
			uint32_t w = (flags & 4) ? R32(d + 12) : 640, h = (flags & 2) ? R32(d + 8) : 480;
			if (caps & 0x200) // primary
			{
				DSurface* rt = Surfaces.count(RenderTarget) ? &Surfaces[RenderTarget] : nullptr;
				uint32_t pw = 640, ph = 480;
				for (auto& [hw, wnd] : GuiWindows) if (wnd.className.find(u"viewport") != std::u16string::npos) { pw = (uint32_t)wnd.w; ph = (uint32_t)wnd.h; }
				if (GuiGameFullscreen) { pw = DisplayW; ph = DisplayH; }
				(void)rt;
				uint32_t obj = CreateSurfaceObject(pw, ph, caps | 0x2000, caps2, 0);
				PrimarySurface = obj;
				if ((flags & 0x20) && R32(d + 20) > 0)
				{
					uint32_t back = CreateSurfaceObject(pw, ph, 0x4 | 0x2000 | 0x4000, 0, 0);
					Surfaces[obj].backBuffer = back;
				}
				W32(out, obj);
				fprintf(stderr, "recomp: DirectDraw primary %ux%u%s\n", pw, ph, Surfaces[obj].backBuffer ? " with back buffer" : "");
				return 0;
			}
			uint32_t pf = (flags & 0x1000) ? d + 72 : 0;
			uint32_t levels = (flags & 0x20000) ? std::max<uint32_t>(R32(d + 24), 1) : 1;
			if ((caps & 0x400000) && !(flags & 0x20000)) { uint32_t m = std::max(w, h); levels = 1; while (m > 1) { m >>= 1; levels++; } }
			uint32_t first = CreateSurfaceObject(w, h, caps, caps2, pf), prev = first;
			Surfaces[first].levels = (int)levels;
			for (uint32_t l = 1; l < levels; l++)
			{
				uint32_t mw = std::max<uint32_t>(w >> l, 1), mh = std::max<uint32_t>(h >> l, 1);
				uint32_t mip = CreateSurfaceObject(mw, mh, caps, caps2 | 0x10000, pf);
				Surfaces[mip].root = first; Surfaces[mip].level = (int)l; Surfaces[mip].levels = (int)(levels - l);
				Surfaces[prev].nextMip = mip; prev = mip;
			}
			W32(out, first);
			return 0; } } },
		{ 8, { 16, [](CPU* c, uint32_t) -> uint32_t {
			uint32_t ctx = Arg(c, 3), cb = Arg(c, 4);
			uint32_t d = Heap.Alloc(124);
			static const uint32_t modes[][2] = { { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 960 }, { 1600, 1200 } };
			for (uint32_t bpp : { 16u, 32u })
				for (auto& m : modes)
				{
					DSurface s; s.w = m[0]; s.h = m[1]; s.bpp = bpp; s.pitch = m[0] * bpp / 8;
					if (bpp == 16) { s.rMask = 0xF800; s.gMask = 0x7E0; s.bMask = 0x1F; s.aMask = 0; }
					else s.aMask = 0;
					FillSurfaceDesc(d, s);
					W32(d + 24, 60);
					if (CallGuest(cb, { d, ctx }) == 0) { Heap.Free(d); return 0; }
				}
			Heap.Free(d);
			return 0; } } },
		{ 11, { 8, [](CPU* c, uint32_t) -> uint32_t {
			for (int i = 0; i < 2; i++)
			{
				uint32_t p = Arg(c, 1 + i); if (!p) continue;
				uint32_t size = R32(p); memset(M + p + 4, 0, size > 4 ? size - 4 : 0);
				W32(p + 4, 0x1 | 0x40 | 0x200 | 0x80000000u);
				W32(p + 8, 0x00080000u | 0x00020000u); // DDCAPS2_CANRENDERWINDOWED, DDCAPS2_WIDESURFACES
				W32(p + 60, 512u << 20); W32(p + 64, 512u << 20);
			}
			return 0; } } },
		{ 10, ok(0) },
		{ 12, { 4, [](CPU* c, uint32_t) {
			DSurface s; s.w = DisplayW; s.h = DisplayH; s.bpp = DisplayBpp; s.pitch = s.w * s.bpp / 8; s.aMask = 0;
			if (s.bpp == 16) { s.rMask = 0xF800; s.gMask = 0x7E0; s.bMask = 0x1F; }
			FillSurfaceDesc(Arg(c, 1), s); return 0u; } } },
		{ 19, { 0, [](CPU*, uint32_t) { GuiGameFullscreen = false; HostGrabMouse(false); DisplayW = 1280; DisplayH = 960; DisplayBpp = 32; return 0u; } } },
		{ 20, ok(8) },
		{ 21, { 20, [](CPU* c, uint32_t) {
			DisplayW = Arg(c, 1); DisplayH = Arg(c, 2); DisplayBpp = Arg(c, 3);
			GuiGameFullscreen = true; HostGrabMouse(true);
			return 0u; } } },
		{ 22, ok(8) },
		{ 23, { 12, [](CPU* c, uint32_t) { if (Arg(c, 2)) W32(Arg(c, 2), 512u << 20); if (Arg(c, 3)) W32(Arg(c, 3), 512u << 20); return 0u; } } },
		{ 25, ok(0) }, { 26, ok(0) },
		{ 27, { 8, [](CPU* c, uint32_t) {
			uint32_t p = Arg(c, 1); memset(M + p, 0, 1072);
			PutA(p, "metal.dll", 512); PutA(p + 512, "Apple Metal (recompiled HP2)", 512); return 0u; } } },
	});

	vtable(ComKind::Surface, 49, "IDirectDrawSurface7", {
		{ 0, queryInterface }, { 1, addRef }, { 2, release },
		{ 3, { 4, [](CPU* c, uint32_t) { auto& s = Surfaces[Arg(c, 0)]; s.zBuffer = Arg(c, 1); return 0u; } } },
		{ 5, { 20, [](CPU* c, uint32_t) -> uint32_t {
			uint32_t dst = Arg(c, 0), src = Arg(c, 2), flags = Arg(c, 4);
			if (flags & 0x400)
			{
				uint32_t color = Arg(c, 5) ? R32(Arg(c, 5) + 80) : 0;
				if (dst == RenderTarget) { DrawCmd cl; cl.isClear = true; cl.clearFlags = 1; cl.clearColor = color; FrameCmds.push_back(cl); }
				return 0;
			}
			if (dst == PrimarySurface && src) { GpuPresentFrame(); return 0; }
			if (src && Surfaces.count(dst))
			{
				int32_t dx = 0, dy = 0;
				if (Arg(c, 1)) { dx = (int32_t)R32(Arg(c, 1)); dy = (int32_t)R32(Arg(c, 1) + 4); }
				SurfaceCopy(dst, dx, dy, src, Arg(c, 3));
			}
			return 0; } } },
		{ 7, { 20, [](CPU* c, uint32_t) { SurfaceCopy(Arg(c, 0), (int32_t)Arg(c, 1), (int32_t)Arg(c, 2), Arg(c, 3), Arg(c, 4)); return 0u; } } },
		{ 11, { 8, [](CPU* c, uint32_t) { GpuPresentFrame(); return 0u; } } },
		{ 12, { 8, [](CPU* c, uint32_t) -> uint32_t {
			auto& s = Surfaces[Arg(c, 0)]; uint32_t caps = R32(Arg(c, 1));
			uint32_t r = 0;
			if (caps & 0x4) r = s.backBuffer;
			else if (caps & 0x20000) r = s.zBuffer;
			else if (caps & 0x400000 || caps & 0x1000) r = s.nextMip;
			W32(Arg(c, 2), r);
			return r ? 0u : 0x887601FFu; } } },
		{ 14, { 4, [](CPU* c, uint32_t) { auto& s = Surfaces[Arg(c, 0)]; uint32_t p = Arg(c, 1); W32(p, s.caps); W32(p + 4, s.caps2); W32(p + 8, 0); W32(p + 12, 0); return 0u; } } },
		{ 16, { 8, [](CPU* c, uint32_t) { auto& s = Surfaces[Arg(c, 0)]; W32(Arg(c, 2), s.colorKey); W32(Arg(c, 2) + 4, s.colorKey); return s.hasColorKey ? 0u : 0x887600DCu; } } },
		{ 17, { 4, [](CPU* c, uint32_t) { W32(Arg(c, 1), GuiNextHandle += 4); return 0u; } } },
		{ 21, { 4, [](CPU* c, uint32_t) { FillPixelFormat(Arg(c, 1), Surfaces[Arg(c, 0)]); return 0u; } } },
		{ 22, { 4, [](CPU* c, uint32_t) { FillSurfaceDesc(Arg(c, 1), Surfaces[Arg(c, 0)]); return 0u; } } },
		{ 24, ok(0) },
		{ 25, { 16, [](CPU* c, uint32_t) { auto& s = Surfaces[Arg(c, 0)]; FillSurfaceDesc(Arg(c, 2), s); return 0u; } } },
		{ 26, ok(4) }, { 27, ok(0) }, { 28, ok(4) },
		{ 29, { 8, [](CPU* c, uint32_t) { auto& s = Surfaces[Arg(c, 0)]; if (Arg(c, 2)) { s.colorKey = R32(Arg(c, 2)); s.hasColorKey = true; } else s.hasColorKey = false; s.dirty = true; return 0u; } } },
		{ 20, { 4, [](CPU* c, uint32_t) { uint32_t p = Surfaces[Arg(c, 0)].palette; W32(Arg(c, 1), p); return p ? 0u : 0x887600FFu; } } },
		{ 31, { 4, [](CPU* c, uint32_t) { DSurface& s = Surfaces[Arg(c, 0)]; s.palette = Arg(c, 1); s.dirty = true; return 0u; } } },
		{ 32, { 4, [](CPU* c, uint32_t) { Surfaces[Arg(c, 0)].dirty = true; return 0u; } } },
		{ 36, { 4, [](CPU* c, uint32_t) { W32(Arg(c, 1), TheDDraw); return 0u; } } },
		{ 37, ok(4) }, { 38, ok(4) }, { 43, { 4, [](CPU* c, uint32_t) { W32(Arg(c, 1), 1); return 0u; } } }, { 44, ok(0) },
		{ 45, ok(4) }, { 46, { 4, [](CPU* c, uint32_t) { W32(Arg(c, 1), 0); return 0u; } } }, { 47, ok(4) }, { 48, { 4, [](CPU* c, uint32_t) { W32(Arg(c, 1), 0); return 0u; } } },
	});

	auto fillDeviceDesc = [](uint32_t d) {
		memset(M + d, 0, 236);
		W32(d, 0x1 | 0x2 | 0x10 | 0x200 | 0x400 | 0x800 | 0x80000 | 0x200000);
		for (uint32_t pc : { d + 4u, d + 60u })
		{
			W32(pc, 56); W32(pc + 4, 0xFFFFFFFF); W32(pc + 8, 0x1 | 0x8 | 0x80 | 0x100 | 0x2000 | 0x4000 | 0x10000 | 0x80000 | 0x100000);
			W32(pc + 12, 0xFF); W32(pc + 16, 0x1FFF); W32(pc + 20, 0x1FFF); W32(pc + 24, 0xFF); W32(pc + 28, 0xFFFFFFFF);
			W32(pc + 32, 0x1 | 0x4 | 0x40 | 0x80 | 0x800); W32(pc + 36, 0x3FFFFFF); W32(pc + 40, 0xFF); W32(pc + 44, 0x1F);
		}
		W32(d + 116, 0x500); W32(d + 120, 0x500);
		W32(d + 124, 1); W32(d + 128, 1); W32(d + 132, 2048); W32(d + 136, 2048); W32(d + 140, 8192); W32(d + 144, 2048); W32(d + 148, 16);
		WF32(d + 152, -8192); WF32(d + 156, -8192); WF32(d + 160, 8192); WF32(d + 164, 8192);
		W32(d + 176, 0x80008); W32(d + 180, 0x3FFFFFF); W16(d + 184, 8); W16(d + 186, 8); W32(d + 188, 8); WF32(d + 192, 1e10f);
		static const uint8_t hal[16] = { 0xE0, 0x3D, 0xE6, 0x84, 0xAA, 0x46, 0xCF, 0x11, 0x81, 0x6F, 0x00, 0x00, 0xC0, 0x20, 0x15, 0x6E };
		memcpy(M + d + 196, hal, 16);
	};
	vtable(ComKind::Direct3D, 8, "IDirect3D7", {
		{ 0, queryInterface }, { 1, addRef }, { 2, release },
		{ 3, { 8, [fillDeviceDesc](CPU* c, uint32_t) -> uint32_t {
			uint32_t cb = Arg(c, 1), ctx = Arg(c, 2);
			uint32_t d = Heap.Alloc(236), desc = Heap.Alloc(64), name = Heap.Alloc(64);
			fillDeviceDesc(d);
			PutA(desc, "Metal HAL", 64); PutA(name, "Direct3D HAL", 64);
			CallGuest(cb, { desc, name, d, ctx });
			return 0; } } },
		{ 4, { 12, [](CPU* c, uint32_t) -> uint32_t {
			if (!TheDevice) TheDevice = NewComObject(ComKind::Device);
			RenderTarget = Arg(c, 2);
			ResetDeviceState();
			W32(Arg(c, 3), TheDevice);
			auto& rt = Surfaces[RenderTarget];
			Viewport7 = { 0, 0, rt.w, rt.h, 0, 1 };
			fprintf(stderr, "recomp: Direct3D device on %ux%u target\n", rt.w, rt.h);
			return 0; } } },
		{ 5, { 12, [](CPU* c, uint32_t) -> uint32_t {
			uint32_t d = Arg(c, 1);
			uint32_t obj = NewComObject(ComKind::VertexBuffer);
			DVertexBuffer& vb = VBuffers[obj];
			vb.guest = obj; vb.fvf = R32(d + 8); vb.count = R32(d + 12); vb.stride = FvfStride(vb.fvf);
			vb.bits = Heap.Alloc(vb.stride * vb.count + 16);
			W32(Arg(c, 2), obj);
			return 0; } } },
		{ 6, { 12, [](CPU* c, uint32_t) -> uint32_t {
			uint32_t cb = Arg(c, 2), ctx = Arg(c, 3);
			uint32_t pf = Heap.Alloc(32);
			for (uint32_t depth : { 16u, 24u, 32u })
			{
				memset(M + pf, 0, 32); W32(pf, 32); W32(pf + 4, 0x400); W32(pf + 12, depth);
				W32(pf + 16, depth == 16 ? 0xFFFF : depth == 24 ? 0xFFFFFF : 0xFFFFFFFF);
				if (CallGuest(cb, { pf, ctx }) == 0) break;
			}
			Heap.Free(pf);
			return 0; } } },
		{ 7, ok(0) },
	});

	vtable(ComKind::Device, 49, "IDirect3DDevice7", {
		{ 0, queryInterface }, { 1, addRef }, { 2, release },
		{ 3, { 4, [fillDeviceDesc](CPU* c, uint32_t) { fillDeviceDesc(Arg(c, 1)); return 0u; } } },
		{ 4, { 8, [](CPU* c, uint32_t) -> uint32_t {
			uint32_t cb = Arg(c, 1), ctx = Arg(c, 2);
			uint32_t pf = Heap.Alloc(32);
			struct Fmt { uint32_t flags, bpp, r, g, b, a, fourcc; };
			static const Fmt fmts[] = {
				{ 0x40, 16, 0xF800, 0x7E0, 0x1F, 0, 0 }, { 0x40, 16, 0x7C00, 0x3E0, 0x1F, 0, 0 },
				{ 0x41, 16, 0x7C00, 0x3E0, 0x1F, 0x8000, 0 }, { 0x41, 16, 0xF00, 0xF0, 0xF, 0xF000, 0 },
				{ 0x41, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000, 0 }, { 0x40, 32, 0xFF0000, 0xFF00, 0xFF, 0, 0 },
				{ 0x60, 8, 0, 0, 0, 0, 0 },
				{ 0x4, 0, 0, 0, 0, 0, 0x31545844 }, { 0x4, 0, 0, 0, 0, 0, 0x32545844 }, { 0x4, 0, 0, 0, 0, 0, 0x33545844 },
				{ 0x4, 0, 0, 0, 0, 0, 0x34545844 }, { 0x4, 0, 0, 0, 0, 0, 0x35545844 },
			};
			for (auto& f : fmts)
			{
				memset(M + pf, 0, 32); W32(pf, 32); W32(pf + 4, f.flags); W32(pf + 8, f.fourcc); W32(pf + 12, f.bpp);
				W32(pf + 16, f.r); W32(pf + 20, f.g); W32(pf + 24, f.b); W32(pf + 28, f.a);
				if (CallGuest(cb, { pf, ctx }) == 0) break;
			}
			Heap.Free(pf);
			return 0; } } },
		{ 5, ok(0) }, { 6, ok(0) },
		{ 7, { 4, [](CPU* c, uint32_t) { W32(Arg(c, 1), TheD3D); return 0u; } } },
		{ 8, { 8, [](CPU* c, uint32_t) { RenderTarget = Arg(c, 1); return 0u; } } },
		{ 9, { 4, [](CPU* c, uint32_t) { W32(Arg(c, 1), RenderTarget); return 0u; } } },
		{ 10, { 24, [](CPU* c, uint32_t) {
			DrawCmd cl; cl.isClear = true; cl.clearFlags = Arg(c, 3); cl.clearColor = Arg(c, 4);
			uint32_t z = Arg(c, 5); memcpy(&cl.clearZ, &z, 4);
			FrameCmds.push_back(cl); return 0u; } } },
		{ 11, { 8, [](CPU* c, uint32_t) {
			uint32_t which = Arg(c, 1); int slot = which == 2 ? 1 : which == 3 ? 2 : (which == 1 || which == 256) ? 0 : -1;
			if (slot >= 0) memcpy(Transforms[slot], M + Arg(c, 2), 64);
			return 0u; } } },
		{ 12, { 8, [](CPU* c, uint32_t) {
			uint32_t which = Arg(c, 1); int slot = which == 2 ? 1 : which == 3 ? 2 : 0;
			memcpy(M + Arg(c, 2), Transforms[slot], 64); return 0u; } } },
		{ 13, { 4, [](CPU* c, uint32_t) {
			uint32_t p = Arg(c, 1);
			Viewport7.x = R32(p); Viewport7.y = R32(p + 4); Viewport7.w = R32(p + 8); Viewport7.h = R32(p + 12);
			memcpy(&Viewport7.minz, M + p + 16, 4); memcpy(&Viewport7.maxz, M + p + 20, 4);
			if (!Viewport7.w) Viewport7.w = 1; if (!Viewport7.h) Viewport7.h = 1;
			return 0u; } } },
		{ 15, { 4, [](CPU* c, uint32_t) {
			uint32_t p = Arg(c, 1); W32(p, Viewport7.x); W32(p + 4, Viewport7.y); W32(p + 8, Viewport7.w); W32(p + 12, Viewport7.h);
			memcpy(M + p + 16, &Viewport7.minz, 4); memcpy(M + p + 20, &Viewport7.maxz, 4); return 0u; } } },
		{ 16, ok(4) }, { 17, ok(4) }, { 18, ok(8) },
		{ 20, { 8, [](CPU* c, uint32_t) { uint32_t s = Arg(c, 1); if (s < 256) RS[s] = Arg(c, 2); return 0u; } } },
		{ 21, { 8, [](CPU* c, uint32_t) { uint32_t s = Arg(c, 1); W32(Arg(c, 2), s < 256 ? RS[s] : 0); return 0u; } } },
		{ 24, ok(4) },
		{ 25, { 20, [](CPU* c, uint32_t) { RecordDraw(Arg(c, 1), Arg(c, 2), Arg(c, 3), Arg(c, 4), nullptr); return 0u; } } },
		{ 26, { 28, [](CPU* c, uint32_t) {
			std::vector<uint32_t> idx(Arg(c, 6)); for (uint32_t i = 0; i < idx.size(); i++) idx[i] = R16(Arg(c, 5) + 2 * i);
			RecordDraw(Arg(c, 1), Arg(c, 2), Arg(c, 3), Arg(c, 4), &idx); return 0u; } } },
		{ 31, { 20, [](CPU* c, uint32_t) {
			auto& vb = VBuffers[Arg(c, 2)]; RecordDraw(Arg(c, 1), vb.fvf, vb.bits + Arg(c, 3) * vb.stride, Arg(c, 4), nullptr); return 0u; } } },
		{ 32, { 28, [](CPU* c, uint32_t) {
			auto& vb = VBuffers[Arg(c, 2)];
			std::vector<uint32_t> idx(Arg(c, 6)); for (uint32_t i = 0; i < idx.size(); i++) idx[i] = R16(Arg(c, 5) + 2 * i);
			RecordDraw(Arg(c, 1), vb.fvf, vb.bits + Arg(c, 3) * vb.stride, Arg(c, 4), &idx); return 0u; } } },
		{ 34, { 8, [](CPU* c, uint32_t) { W32(Arg(c, 2), Arg(c, 1) < 8 ? StageTex[Arg(c, 1)] : 0); return 0u; } } },
		{ 35, { 8, [](CPU* c, uint32_t) { if (Arg(c, 1) < 8) StageTex[Arg(c, 1)] = Arg(c, 2); return 0u; } } },
		{ 36, { 12, [](CPU* c, uint32_t) { W32(Arg(c, 3), (Arg(c, 1) < 8 && Arg(c, 2) < 32) ? TSS[Arg(c, 1)][Arg(c, 2)] : 0); return 0u; } } },
		{ 37, { 12, [](CPU* c, uint32_t) { if (Arg(c, 1) < 8 && Arg(c, 2) < 32) TSS[Arg(c, 1)][Arg(c, 2)] = Arg(c, 3); return 0u; } } },
		{ 38, { 4, [](CPU* c, uint32_t) { if (Arg(c, 1)) W32(Arg(c, 1), 1); return 0u; } } },
		{ 43, { 20, [](CPU* c, uint32_t) -> uint32_t {
			// Load(dest, destPoint, src, srcRect, flags): copies a texture (all mip levels).
			uint32_t d = Arg(c, 1), s = Arg(c, 3);
			while (d && s && Surfaces.count(d) && Surfaces.count(s))
			{
				DSurface& ds = Surfaces[d]; DSurface& ss = Surfaces[s];
				if (ds.fourcc || ss.fourcc) memcpy(M + ds.bits, M + ss.bits, std::min(ds.pitch, ss.pitch));
				else
				{
					uint32_t rows = std::min(ds.h, ss.h), bytes = std::min(ds.pitch, ss.pitch);
					for (uint32_t y = 0; y < rows; y++) memcpy(M + ds.bits + y * ds.pitch, M + ss.bits + y * ss.pitch, bytes);
				}
				if (ss.palette && !ds.palette) ds.palette = ss.palette;
				ds.dirty = true;
				if (ss.hasColorKey) { ds.hasColorKey = true; ds.colorKey = ss.colorKey; }
				d = ds.nextMip; s = ss.nextMip;
			}
			return 0; } } },
		{ 44, ok(8) }, { 46, ok(8) },
		{ 48, ok(12) },
	});

	vtable(ComKind::VertexBuffer, 9, "IDirect3DVertexBuffer7", {
		{ 0, queryInterface }, { 1, addRef }, { 2, release },
		{ 3, { 12, [](CPU* c, uint32_t) { auto& vb = VBuffers[Arg(c, 0)]; W32(Arg(c, 2), vb.bits); if (Arg(c, 3)) W32(Arg(c, 3), vb.stride * vb.count); return 0u; } } },
		{ 4, ok(0) },
		{ 6, { 4, [](CPU* c, uint32_t) { auto& vb = VBuffers[Arg(c, 0)]; uint32_t p = Arg(c, 1); W32(p, 16); W32(p + 4, 0); W32(p + 8, vb.fvf); W32(p + 12, vb.count); return 0u; } } },
		{ 7, ok(8) },
	});

	vtable(ComKind::Clipper, 9, "IDirectDrawClipper", { { 0, queryInterface }, { 1, addRef }, { 2, release }, { 7, ok(8) }, { 8, ok(8) } });
	vtable(ComKind::Palette, 7, "IDirectDrawPalette", {
		{ 0, queryInterface }, { 1, addRef }, { 2, release },
		{ 3, { 4, [](CPU* c, uint32_t) { W32(Arg(c, 1), 0x4 | 0x40 | (Palettes[Arg(c, 0)].alpha ? 0x400 : 0)); return 0u; } } },
		{ 4, { 16, [](CPU* c, uint32_t) { DPalette& p = Palettes[Arg(c, 0)]; for (uint32_t i = 0; i < Arg(c, 3) && Arg(c, 2) + i < 256; i++) W32(Arg(c, 4) + 4 * i, p.entries[Arg(c, 2) + i]); return 0u; } } },
		{ 6, { 16, [](CPU* c, uint32_t) {
			uint32_t obj = Arg(c, 0); DPalette& p = Palettes[obj];
			for (uint32_t i = 0; i < Arg(c, 3) && Arg(c, 2) + i < 256; i++) p.entries[Arg(c, 2) + i] = R32(Arg(c, 4) + 4 * i);
			for (auto& [k, surf] : Surfaces) if (surf.palette == obj) surf.dirty = true;
			return 0u; } } },
	});
	vtable(ComKind::Gamma, 5, "IDirectDrawGammaControl", {
		{ 0, queryInterface }, { 1, addRef }, { 2, release },
		{ 3, { 8, [](CPU* c, uint32_t) { memcpy(M + Arg(c, 2), GammaRamp, sizeof GammaRamp); return 0u; } } },
		{ 4, { 8, [](CPU* c, uint32_t) { memcpy(GammaRamp, M + Arg(c, 2), sizeof GammaRamp); GammaSet = true; return 0u; } } },
	});
}

static void RegisterD3D7Shims()
{
	AddShim("ddraw.dll", "DirectDrawCreateEx", 16, false, [](CPU* c, uint32_t) -> uint32_t {
		InitD3D7();
		if (!TheDDraw) TheDDraw = NewComObject(ComKind::DirectDraw);
		W32(Arg(c, 1), TheDDraw);
		return 0; });
	AddShim("ddraw.dll", "DirectDrawEnumerateExA", 12, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t cb = Arg(c, 0), ctx = Arg(c, 1);
		uint32_t desc = Heap.Alloc(64), name = Heap.Alloc(64);
		PutA(desc, "Primary Display Driver", 64); PutA(name, "display", 64);
		CallGuest(cb, { 0, desc, name, ctx, 0 });
		return 0; });
	AddShim("ole32.dll", "CoInitialize", 4, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("ole32.dll", "CoUninitialize", 0, false, [](CPU*, uint32_t) { return 0u; });
}
