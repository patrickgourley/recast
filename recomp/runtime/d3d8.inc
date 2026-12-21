// Direct3D 8 emulation for UE2's D3DDrv.dll, sharing the Direct3D 7 layer's GPU backend: textures
// are DSurface mip chains, and each draw is transformed (and lit) on the CPU, recorded with the
// render and texture-stage state, and replayed by GpuPresentFrame at Present.
//
// The device reports a fixed-function card without pixel or vertex shaders and with two texture
// stages, like the GeForce2-class hardware D3DDrv supports, so the game only uses features the
// shared fixed-function shader emulates. Included into runtime.cpp after d3d7.inc.

struct D8Texture { std::vector<uint32_t> levels; uint32_t format = 0; bool cube = false; };
struct D8Buffer { uint32_t bits = 0, size = 0, fvf = 0, format = 0; };
struct D8Element { uint32_t stream, offset, type, reg; };
struct D8Light { uint32_t type = 3; float diffuse[4] = { 1, 1, 1, 0 }, ambient[4] = {}, pos[3] = {}, dir[3] = { 0, 0, 1 }, range = 0, att[3] = { 1, 0, 0 }; bool enabled = false; };

static std::unordered_map<uint32_t, D8Texture> D8Textures;     // texture object -> levels
static std::unordered_map<uint32_t, D8Buffer> D8Buffers;       // vertex or index buffer -> memory
static std::map<uint32_t, std::vector<D8Element>> D8Decls;     // vertex shader handle -> declaration
static uint32_t D8VTSurface, D8VTTexture, D8VTVertexBuffer, D8VTIndexBuffer, D8VTDevice, D8VTDirect3D;
static uint32_t D8BackBuffer, D8DepthBuffer, D8CurrentTarget, D8Device, D8Direct3D;
static uint32_t D8Shader;                    // current FVF or declaration handle
static uint32_t D8Streams[16], D8Strides[16];
static uint32_t D8Indices, D8BaseVertex;
static uint32_t D8StageTextures[8];          // the texture objects bound (StageTex holds their top levels)
static float D8Material[17];                 // diffuse, ambient, specular, emissive (rgba), power
static std::map<uint32_t, D8Light> D8Lights;
static float D8TexTransform[8][16];
static uint32_t D8NextDecl = 1;
static uint32_t D8ScreenW = 1024, D8ScreenH = 768;

// The surface draws go to: the back buffer, or a texture the game renders into (its shadows).
static uint32_t D8TargetW() { auto it = Surfaces.find(D8CurrentTarget); return D8CurrentTarget != D8BackBuffer && it != Surfaces.end() ? it->second.w : D8ScreenW; }
static uint32_t D8TargetH() { auto it = Surfaces.find(D8CurrentTarget); return D8CurrentTarget != D8BackBuffer && it != Surfaces.end() ? it->second.h : D8ScreenH; }
static std::vector<DrawCmd>& D8Commands()
{
	if (D8CurrentTarget == D8BackBuffer) return FrameCmds;
	if (TargetPasses.empty() || TargetPasses.back().target != D8CurrentTarget) TargetPasses.push_back({ D8CurrentTarget, {} });
	return TargetPasses.back().cmds;
}

enum : uint32_t
{
	D3DFMT_R8G8B8 = 20, D3DFMT_A8R8G8B8 = 21, D3DFMT_X8R8G8B8 = 22, D3DFMT_R5G6B5 = 23, D3DFMT_X1R5G5B5 = 24,
	D3DFMT_A1R5G5B5 = 25, D3DFMT_A4R4G4B4 = 26, D3DFMT_A8 = 28, D3DFMT_P8 = 41, D3DFMT_L8 = 50, D3DFMT_A8L8 = 51,
	D3DFMT_D16 = 80, D3DFMT_D24X8 = 77, D3DFMT_D24S8 = 75, D3DFMT_D32 = 71, D3DFMT_INDEX16 = 101, D3DFMT_INDEX32 = 102,
	D3DFMT_DXT1 = 0x31545844, D3DFMT_DXT3 = 0x33545844, D3DFMT_DXT5 = 0x35545844,
};
static const uint32_t D3DERR_NOTAVAILABLE = 0x8876086A, D3DERR_INVALIDCALL = 0x8876086C;

static bool D8IsDepth(uint32_t f) { return f == D3DFMT_D16 || f == D3DFMT_D24X8 || f == D3DFMT_D24S8 || f == D3DFMT_D32; }
static bool D8TextureFormat(uint32_t f)
{
	switch (f)
	{
	case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5:
	case D3DFMT_A4R4G4B4: case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_A8L8: case D3DFMT_DXT1: case D3DFMT_DXT3: case D3DFMT_DXT5:
		return true;
	default: return false;
	}
}

static void D8InitSurface(DSurface& s, uint32_t w, uint32_t h, uint32_t format)
{
	s.w = std::max<uint32_t>(w, 1); s.h = std::max<uint32_t>(h, 1);
	s.fourcc = 0; s.pfFlags = 0x40; s.aMask = 0;
	auto rgb = [&](uint32_t bpp, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
		s.bpp = bpp; s.rMask = r; s.gMask = g; s.bMask = b; s.aMask = a; if (a) s.pfFlags |= 1; };
	switch (format)
	{
	case D3DFMT_A8R8G8B8: rgb(32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000); break;
	case D3DFMT_R5G6B5: rgb(16, 0xF800, 0x7E0, 0x1F, 0); break;
	case D3DFMT_X1R5G5B5: rgb(16, 0x7C00, 0x3E0, 0x1F, 0); break;
	case D3DFMT_A1R5G5B5: rgb(16, 0x7C00, 0x3E0, 0x1F, 0x8000); break;
	case D3DFMT_A4R4G4B4: rgb(16, 0xF00, 0xF0, 0xF, 0xF000); break;
	case D3DFMT_A8: rgb(8, 0, 0, 0, 0xFF); break;
	case D3DFMT_L8: case D3DFMT_P8: rgb(8, 0xFF, 0xFF, 0xFF, 0); break;
	case D3DFMT_A8L8: rgb(16, 0xFF, 0xFF, 0xFF, 0xFF00); break;
	case D3DFMT_D16: rgb(16, 0, 0, 0, 0); break;
	case D3DFMT_DXT1: case D3DFMT_DXT3: case D3DFMT_DXT5: s.fourcc = format; s.bpp = 0; s.pfFlags = 0x4 | 1; break;
	default: rgb(32, 0xFF0000, 0xFF00, 0xFF, 0); break;
	}
	uint32_t rows = s.h;
	if (s.fourcc)
	{
		s.pitch = std::max<uint32_t>((s.w + 3) / 4, 1) * (format == D3DFMT_DXT1 ? 8 : 16);
		rows = std::max<uint32_t>((s.h + 3) / 4, 1);
	}
	else s.pitch = s.w * (s.bpp / 8);
	s.bits = Heap.Alloc(s.pitch * rows);
	memset(M + s.bits, 0, s.pitch * rows);
}

// Resources are reference counted as in D3D8: creation, AddRef, binding (textures, streams, indices,
// the render target) and Get* calls each hold a reference. A texture's levels share its count. One
// released to zero is freed after the next Present, as that frame's recorded draws may still use it.
static std::unordered_map<uint32_t, uint32_t> D8Refs;          // object -> references beyond the first
static std::unordered_map<uint32_t, uint32_t> D8LevelOwner;    // texture level surface -> texture
static std::vector<uint32_t> D8Released;

static uint32_t D8Owner(uint32_t obj) { auto it = D8LevelOwner.find(obj); return it != D8LevelOwner.end() ? it->second : obj; }
static uint32_t D8AddRef(uint32_t obj) { return obj ? ++D8Refs[D8Owner(obj)] + 1 : 0; }
static uint32_t D8Release(uint32_t obj)
{
	if (!obj) return 0;
	obj = D8Owner(obj);
	auto it = D8Refs.find(obj);
	if (it != D8Refs.end() && it->second) return it->second--;
	D8Refs.erase(obj);
	if (obj != D8BackBuffer && obj != D8DepthBuffer) D8Released.push_back(obj);
	return 0;
}
static void D8Bind(uint32_t& slot, uint32_t obj)
{
	if (slot == obj) return;
	D8AddRef(obj);
	D8Release(slot);
	slot = obj;
}

static void D8FreeSurface(uint32_t obj)
{
	auto it = Surfaces.find(obj);
	if (it == Surfaces.end()) return;
	if (it->second.tex) SDL_ReleaseGPUTexture(Gpu, it->second.tex);
	Heap.Free(it->second.bits);
	Surfaces.erase(it);
	D8LevelOwner.erase(obj);
	Heap.Free(obj);
}

static void D8FreeReleased()
{
	for (uint32_t obj : D8Released)
	{
		if (D8Refs.count(obj)) continue;
		if (auto t = D8Textures.find(obj); t != D8Textures.end())
		{
			for (uint32_t level : t->second.levels) D8FreeSurface(level);
			D8Textures.erase(t);
			Heap.Free(obj);
		}
		else if (auto b = D8Buffers.find(obj); b != D8Buffers.end())
		{
			Heap.Free(b->second.bits);
			D8Buffers.erase(b);
			Heap.Free(obj);
		}
		else D8FreeSurface(obj);
	}
	D8Released.clear();
}

static uint32_t D8NewSurface(uint32_t w, uint32_t h, uint32_t format)
{
	uint32_t obj = NewComInstance(D8VTSurface, 32);
	DSurface& s = Surfaces[obj];
	s.guest = obj; s.root = obj;
	D8InitSurface(s, w, h, format);
	W32(obj + 8, format);
	return obj;
}

// Copies a rectangle between surfaces of the same format; compressed (DXT) surfaces copy whole 4x4
// blocks, so their rectangles must be block-aligned.
static bool D8CopyRect(const DSurface& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h, DSurface& dst, uint32_t dx, uint32_t dy)
{
	if (src.fourcc != dst.fourcc || src.bpp != dst.bpp) return false;
	if (x + w > src.w || y + h > src.h || dx + w > dst.w || dy + h > dst.h) return false;
	uint32_t unit = 1, unitBytes = src.bpp / 8;
	if (src.fourcc)
	{
		unit = 4; unitBytes = src.fourcc == D3DFMT_DXT1 ? 8 : 16;
		if ((x | y | dx | dy) % 4) return false;
		w = (w + 3) & ~3u; h = (h + 3) & ~3u;
	}
	for (uint32_t row = 0; row < (h + unit - 1) / unit; row++)
		memmove(M + dst.bits + (dy / unit + row) * dst.pitch + dx / unit * unitBytes,
			M + src.bits + (y / unit + row) * src.pitch + x / unit * unitBytes, (w + unit - 1) / unit * unitBytes);
	dst.dirty = true;
	return true;
}

static void D8SurfaceDesc(uint32_t obj, uint32_t d)
{
	DSurface& s = Surfaces[obj];
	uint32_t format = R32(obj + 8);
	W32(d, format); W32(d + 4, 1); W32(d + 8, 0); W32(d + 12, 0);
	W32(d + 16, s.pitch * (s.fourcc ? std::max<uint32_t>((s.h + 3) / 4, 1) : s.h)); W32(d + 20, 0);
	W32(d + 24, s.w); W32(d + 28, s.h);
}

static uint32_t D8LockSurface(uint32_t obj, uint32_t lockedRect, uint32_t rect)
{
	auto it = Surfaces.find(obj);
	if (it == Surfaces.end()) return D3DERR_INVALIDCALL;
	DSurface& s = it->second;
	uint32_t offset = 0;
	if (rect)
	{
		uint32_t x = R32(rect), y = R32(rect + 4);
		offset = s.fourcc ? (y / 4) * s.pitch + (x / 4) * (s.fourcc == D3DFMT_DXT1 ? 8 : 16) : y * s.pitch + x * (s.bpp / 8);
	}
	W32(lockedRect, s.pitch); W32(lockedRect + 4, s.bits + offset);
	s.dirty = true;
	return 0;
}

// The fixed-function equivalent of an FVF: the elements of stream 0.
static std::vector<D8Element> D8FvfElements(uint32_t fvf)
{
	std::vector<D8Element> e;
	uint32_t o = 0;
	switch (fvf & 0xE)
	{
	case 0x2: e.push_back({ 0, 0, 2, 0 }); o = 12; break;
	case 0x4: e.push_back({ 0, 0, 3, 17 }); o = 16; break;   // register 17: pre-transformed position
	default: e.push_back({ 0, 0, 2, 0 }); o = 12 + 4 * (((fvf & 0xE) - 4) / 2); break;
	}
	if (fvf & 0x10) { e.push_back({ 0, o, 2, 3 }); o += 12; }
	if (fvf & 0x20) o += 4;
	if (fvf & 0x40) { e.push_back({ 0, o, 4, 5 }); o += 4; }
	if (fvf & 0x80) { e.push_back({ 0, o, 4, 6 }); o += 4; }
	uint32_t ntex = (fvf >> 8) & 0xF;
	for (uint32_t i = 0; i < ntex; i++)
	{
		uint32_t sz = (fvf >> (16 + 2 * i)) & 3;
		uint32_t type = sz == 0 ? 1 : sz == 1 ? 2 : sz == 2 ? 3 : 0;
		e.push_back({ 0, o, type, 7 + i });
		o += sz == 0 ? 8 : sz == 1 ? 12 : sz == 2 ? 16 : 4;
	}
	return e;
}

static void D8ReadElement(const D8Element& el, uint32_t p, float out[4])
{
	out[0] = out[1] = out[2] = 0; out[3] = 1;
	switch (el.type)
	{
	case 0: out[0] = RF32(p); break;
	case 1: out[0] = RF32(p); out[1] = RF32(p + 4); break;
	case 2: out[0] = RF32(p); out[1] = RF32(p + 4); out[2] = RF32(p + 8); break;
	case 3: out[0] = RF32(p); out[1] = RF32(p + 4); out[2] = RF32(p + 8); out[3] = RF32(p + 12); break;
	case 4: { uint32_t c = R32(p); out[0] = ((c >> 16) & 0xFF) / 255.0f; out[1] = ((c >> 8) & 0xFF) / 255.0f; out[2] = (c & 0xFF) / 255.0f; out[3] = (c >> 24) / 255.0f; break; }
	case 5: for (int k = 0; k < 4; k++) out[k] = M[p + k]; break;
	case 6: out[0] = (int16_t)R16(p); out[1] = (int16_t)R16(p + 2); break;
	case 7: for (int k = 0; k < 4; k++) out[k] = (int16_t)R16(p + 2 * k); break;
	}
}

static void D8Transform(const float* m, const float in[4], float out[4])
{
	for (int c = 0; c < 4; c++) out[c] = in[0] * m[c] + in[1] * m[4 + c] + in[2] * m[8 + c] + in[3] * m[12 + c];
}

static uint32_t D8PackColor(const float c[4])
{
	auto b = [](float v) { return (uint32_t)(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
	return b(c[2]) | (b(c[1]) << 8) | (b(c[0]) << 16) | (b(c[3]) << 24);  // BGRA in memory
}

// Per-draw constants for converting vertices.
struct D8DrawSetup
{
	const std::vector<D8Element>* elements;
	uint32_t streamBits[16];  // where each stream the elements read is, looked up once per draw
	float world[16], view[16], wv[16], wvp[16];
	bool lighting, fog;
	float vpScale[2], vpOffset[2];
};

static void D8SetupDraw(D8DrawSetup& d, const std::vector<D8Element>& elements)
{
	d.elements = &elements;
	for (const D8Element& el : elements)
	{
		uint32_t stream = el.stream & 15;
		d.streamBits[stream] = D8Streams[stream] ? D8Buffers[D8Streams[stream]].bits : 0;
	}
	memcpy(d.world, Transforms[0], sizeof d.world);
	memcpy(d.view, Transforms[1], sizeof d.view);
	MatMul(Transforms[0], Transforms[1], d.wv);
	MatMul(d.wv, Transforms[2], d.wvp);
	d.lighting = RS[137] != 0;
	d.fog = RS[28] != 0 && (RS[35] != 0 || RS[140] != 0);
	// The viewport as a part of the render target, in clip space.
	float tw = (float)D8TargetW(), th = (float)D8TargetH();
	d.vpScale[0] = Viewport7.w / tw; d.vpScale[1] = Viewport7.h / th;
	d.vpOffset[0] = (2.0f * Viewport7.x + Viewport7.w) / tw - 1.0f;
	d.vpOffset[1] = 1.0f - (2.0f * Viewport7.y + Viewport7.h) / th;
}

static void D8LightVertex(const D8DrawSetup& d, const float worldPos[3], const float worldNormal[3], const float vdiffuse[4], bool hasDiffuse, const float vspecular[4], bool hasSpecular, float outColor[4])
{
	const float* mDiffuse = D8Material, *mAmbient = D8Material + 4, *mEmissive = D8Material + 12;
	bool colorVertex = RS[141] != 0;
	auto source = [&](uint32_t state, const float* material) -> const float* {
		uint32_t src = RS[state];
		if (colorVertex && src == 1 && hasDiffuse) return vdiffuse;
		if (colorVertex && src == 2 && hasSpecular) return vspecular;
		return material; };
	const float* diffuse = source(145, mDiffuse);
	const float* ambient = source(147, mAmbient);
	const float* emissive = source(148, mEmissive);
	uint32_t ga = RS[139];
	float globalAmbient[3] = { ((ga >> 16) & 0xFF) / 255.0f, ((ga >> 8) & 0xFF) / 255.0f, (ga & 0xFF) / 255.0f };
	float c[3];
	for (int k = 0; k < 3; k++) c[k] = emissive[k] + globalAmbient[k] * ambient[k];
	for (auto& [index, l] : D8Lights)
	{
		if (!l.enabled) continue;
		float L[3], atten = 1;
		if (l.type == 3) { for (int k = 0; k < 3; k++) L[k] = -l.dir[k]; }
		else
		{
			float dist2 = 0;
			for (int k = 0; k < 3; k++) { L[k] = l.pos[k] - worldPos[k]; dist2 += L[k] * L[k]; }
			float dist = sqrtf(dist2);
			if (l.range > 0 && dist > l.range) continue;
			float a = l.att[0] + l.att[1] * dist + l.att[2] * dist2;
			atten = a > 0 ? 1.0f / a : 1.0f;
			if (dist > 0) for (float& v : L) v /= dist;
		}
		float len = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
		if (len > 0) for (float& v : L) v /= len;
		float ndl = std::max(0.0f, worldNormal[0] * L[0] + worldNormal[1] * L[1] + worldNormal[2] * L[2]);
		for (int k = 0; k < 3; k++) c[k] += atten * (l.ambient[k] * ambient[k] + ndl * l.diffuse[k] * diffuse[k]);
	}
	for (int k = 0; k < 3; k++) outColor[k] = c[k];
	outColor[3] = diffuse[3];
}

static HostVertex D8ConvertVertex(const D8DrawSetup& d, uint32_t index)
{
	HostVertex v{};
	float pos[4] = { 0, 0, 0, 1 }, normal[4] = {}, diffuse[4] = { 1, 1, 1, 1 }, specular[4] = { 0, 0, 0, 0 };
	float tex[8][4] = { { 0, 0, 1, 0 }, { 0, 0, 1, 0 }, { 0, 0, 1, 0 }, { 0, 0, 1, 0 }, { 0, 0, 1, 0 }, { 0, 0, 1, 0 }, { 0, 0, 1, 0 }, { 0, 0, 1, 0 } };
	bool pretransformed = false, hasNormal = false, hasDiffuse = false, hasSpecular = false;
	for (const D8Element& el : *d.elements)
	{
		uint32_t stream = el.stream & 15;
		uint32_t p = D8Streams[stream] ? d.streamBits[stream] + index * D8Strides[stream] + el.offset : 0;
		if (!p) continue;
		float val[4];
		D8ReadElement(el, p, val);
		switch (el.reg)
		{
		case 0: memcpy(pos, val, 12); break;
		case 17: memcpy(pos, val, 16); pretransformed = true; break;
		case 3: memcpy(normal, val, 12); hasNormal = true; break;
		case 5: memcpy(diffuse, val, 16); hasDiffuse = true; break;
		case 6: memcpy(specular, val, 16); hasSpecular = true; break;
		default:
			if (el.reg >= 7 && el.reg <= 14)
			{
				// D3D pads a texture coordinate set with 1 after its last component and 0 beyond.
				static const int comps[] = { 1, 2, 3, 4, 4, 4, 2, 4 };
				int n = el.type < 8 ? comps[el.type] : 2;
				float* t = tex[el.reg - 7];
				for (int k = 0; k < 4; k++) t[k] = k < n ? val[k] : k == n ? 1.0f : 0.0f;
			}
			break;
		}
	}
	float viewPos[4] = { pos[0], pos[1], pos[2], 1 };
	if (pretransformed)
	{
		float w = pos[3] != 0 ? 1.0f / pos[3] : 1.0f;
		float nx = (pos[0] + 0.5f) / (float)D8TargetW() * 2.0f - 1.0f;
		float ny = 1.0f - (pos[1] + 0.5f) / (float)D8TargetH() * 2.0f;
		v.pos[0] = nx * w; v.pos[1] = ny * w; v.pos[2] = pos[2] * w; v.pos[3] = w;
	}
	else
	{
		float in[4] = { pos[0], pos[1], pos[2], 1 };
		D8Transform(d.wvp, in, v.pos);
		v.pos[0] = v.pos[0] * d.vpScale[0] + v.pos[3] * d.vpOffset[0];
		v.pos[1] = v.pos[1] * d.vpScale[1] + v.pos[3] * d.vpOffset[1];
		D8Transform(d.wv, in, viewPos);
	}

	float color[4];
	memcpy(color, diffuse, sizeof color);
	if (!pretransformed && d.lighting)
	{
		float in[4] = { pos[0], pos[1], pos[2], 1 }, worldPos[4];
		D8Transform(d.world, in, worldPos);
		float n[4] = { normal[0], normal[1], normal[2], 0 }, wn[4];
		D8Transform(d.world, n, wn);
		float len = sqrtf(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
		if (len > 0) for (int k = 0; k < 3; k++) wn[k] /= len;
		if (!hasNormal) wn[0] = wn[1] = wn[2] = 0;
		D8LightVertex(d, worldPos, wn, diffuse, hasDiffuse, specular, hasSpecular, color);
	}
	uint32_t dc = D8PackColor(color);
	memcpy(v.diffuse, &dc, 4);
	float spec[4] = { specular[0], specular[1], specular[2], 1 };
	if (pretransformed || !d.fog) spec[3] = hasSpecular ? specular[3] : 1;
	else
	{
		float start = *(const float*)&RS[36], end = *(const float*)&RS[37];
		float dist = fabsf(viewPos[2]);
		spec[3] = end != start ? std::clamp((end - dist) / (end - start), 0.0f, 1.0f) : 1.0f;
	}
	uint32_t sc = D8PackColor(spec);
	memcpy(v.specular, &sc, 4);

	for (int s = 0; s < 2; s++)
	{
		uint32_t tci = TSS[s][11];
		float t[4] = { 0, 0, 1, 0 };
		uint32_t gen = tci & 0xFFFF0000u;
		if (gen == 0x20000) { t[0] = viewPos[0]; t[1] = viewPos[1]; t[2] = viewPos[2]; t[3] = 1; }
		else if (gen == 0x10000 || gen == 0x30000)
		{
			float n[4] = { normal[0], normal[1], normal[2], 0 }, vn[4];
			D8Transform(d.wv, n, vn);
			float len = sqrtf(vn[0] * vn[0] + vn[1] * vn[1] + vn[2] * vn[2]);
			if (len > 0) for (int k = 0; k < 3; k++) vn[k] /= len;
			if (gen == 0x10000) { t[0] = vn[0]; t[1] = vn[1]; t[2] = vn[2]; }
			else
			{
				float e[3] = { viewPos[0], viewPos[1], viewPos[2] };
				float el = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
				if (el > 0) for (float& x : e) x /= el;
				float dn = e[0] * vn[0] + e[1] * vn[1] + e[2] * vn[2];
				for (int k = 0; k < 3; k++) t[k] = e[k] - 2 * dn * vn[k];
			}
			t[3] = 1;
		}
		else memcpy(t, tex[tci & 7], sizeof t);
		uint32_t ttf = TSS[s][24];
		float q = 1;
		if (ttf & 0xFF)
		{
			float r[4];
			D8Transform(D8TexTransform[s], t, r);
			if (ttf & 0x100) q = r[std::clamp<int>((int)(ttf & 0xFF) - 1, 0, 3)];
			t[0] = r[0]; t[1] = r[1];
		}
		float* uv = s == 0 ? v.uv0 : v.uv1;
		uv[0] = t[0]; uv[1] = t[1]; uv[2] = q;
	}
	return v;
}

static const std::vector<D8Element>& D8CurrentElements()
{
	static std::vector<D8Element> fvfElements;
	static uint32_t fvfFor = ~0u;
	if (D8Shader & 1)
	{
		auto it = D8Decls.find(D8Shader);
		if (it != D8Decls.end()) return it->second;
	}
	if (fvfFor != D8Shader) { fvfElements = D8FvfElements(D8Shader); fvfFor = D8Shader; }
	return fvfElements;
}

// Appends the draw's vertices to FrameVerts, converting each distinct one once: indexed meshes share
// most vertices between triangles. Indices usually span a small range, so a table indexed by
// vertex number finds the repeats; a draw with widely spread indices uses a hash map instead.
static void D8ConvertVertices(const D8DrawSetup& setup, const std::vector<uint32_t>& order, const std::function<uint32_t(uint32_t)>& index)
{
	static std::vector<uint32_t> vertexNumbers, slots;
	vertexNumbers.resize(order.size());
	uint32_t lo = ~0u, hi = 0;
	for (size_t k = 0; k < order.size(); k++)
	{
		uint32_t vi = vertexNumbers[k] = index(order[k]);
		lo = std::min(lo, vi); hi = std::max(hi, vi);
	}
	if (hi - lo < 4 * order.size() + 64)
	{
		slots.assign(hi - lo + 1, 0);  // 1 + where in FrameVerts the vertex went, or 0
		for (uint32_t vi : vertexNumbers)
		{
			uint32_t& slot = slots[vi - lo];
			if (slot) { HostVertex repeat = FrameVerts[slot - 1]; FrameVerts.push_back(repeat); }
			else { FrameVerts.push_back(D8ConvertVertex(setup, vi)); slot = (uint32_t)FrameVerts.size(); }
		}
		return;
	}
	std::unordered_map<uint32_t, uint32_t> converted;
	for (uint32_t vi : vertexNumbers)
	{
		auto [it, added] = converted.emplace(vi, (uint32_t)FrameVerts.size());
		if (added) FrameVerts.push_back(D8ConvertVertex(setup, vi));
		else { HostVertex repeat = FrameVerts[it->second]; FrameVerts.push_back(repeat); }
	}
}

static uint32_t D8VertexCount(uint32_t type, uint32_t prims)
{
	switch (type) { case 4: return prims * 3; case 5: case 6: return prims + 2; case 2: return prims * 2; case 3: return prims + 1; default: return prims; }
}

// Records a draw: vertex i of the primitive stream is vertex index(i) of the bound streams.
static void D8RecordDraw(uint32_t type, uint32_t n, const std::function<uint32_t(uint32_t)>& index)
{
	if (!n) return;
	static std::vector<uint32_t> order;
	order.clear();
	switch (type)
	{
	case 4: for (uint32_t i = 0; i + 2 < n; i += 3) { order.push_back(i); order.push_back(i + 1); order.push_back(i + 2); } break;
	case 5: for (uint32_t i = 0; i + 2 < n; i++) { if (i & 1) { order.push_back(i + 1); order.push_back(i); } else { order.push_back(i); order.push_back(i + 1); } order.push_back(i + 2); } break;
	case 6: for (uint32_t i = 1; i + 1 < n; i++) { order.push_back(0); order.push_back(i); order.push_back(i + 1); } break;
	default: return;
	}
	// RECOMP_D3D_SKIPDRAWS=<first>-<last>[,...]: drops those draws (numbered from 0 in each frame).
	static uint32_t drawFrame = ~0u, drawIndex = 0;
	if (drawFrame != GuiFrameCount) { drawFrame = GuiFrameCount; drawIndex = 0; }
	uint32_t thisDraw = drawIndex++;
	static const std::vector<std::pair<int, int>> skipRanges = [] {
		std::vector<std::pair<int, int>> r;
		const char* p = getenv("RECOMP_D3D_SKIPDRAWS");
		int a, b, n;
		while (p && sscanf(p, "%d-%d%n", &a, &b, &n) == 2) { r.push_back({ a, b }); p += n; if (*p == ',') p++; else break; }
		return r; }();
	for (auto& [a, b] : skipRanges) if ((int)thisDraw >= a && (int)thisDraw <= b) return;
	D8DrawSetup setup;
	D8SetupDraw(setup, D8CurrentElements());
	// RECOMP_D3D_TRACE prints each distinct draw setup once; RECOMP_D3D_SKIP=<text> drops the draws
	// whose setup line contains the text (for finding which draws cause an artefact).
	static const bool trace = getenv("RECOMP_D3D_TRACE") != nullptr;
	static const char* skip = getenv("RECOMP_D3D_SKIP");
	if (trace || skip)
	{
		std::string key;
		char buf[160];
		for (const D8Element& e : *setup.elements) { snprintf(buf, sizeof buf, "s%u+%u:t%u:r%u ", e.stream, e.offset, e.type, e.reg); key += buf; }
		for (int st = 0; st < 2; st++)
		{
			uint32_t t = StageTex[st];
			const DSurface* ts = t && Surfaces.count(t) ? &Surfaces[t] : nullptr;
			snprintf(buf, sizeof buf, "| st%d tex=%ux%u fmt=%x cop=%u(%x,%x) aop=%u(%x,%x) tci=%x ttf=%x addr=%u/%u ", st, ts ? ts->w : 0, ts ? ts->h : 0,
				ts ? (ts->fourcc ? ts->fourcc : ts->bpp) : 0, TSS[st][1], TSS[st][2], TSS[st][3], TSS[st][4], TSS[st][5], TSS[st][6], TSS[st][11], TSS[st][24], TSS[st][13], TSS[st][14]);
			key += buf;
		}
		snprintf(buf, sizeof buf, "| light=%u blend=%u %u/%u atest=%u f%u ref%u z=%u/%u cull=%u fog=%u", RS[137], RS[27], RS[19], RS[20], RS[15], RS[25], RS[24], RS[7], RS[14], RS[22], RS[28]);
		key += buf;
		static std::set<std::string> seen;
		if (trace && seen.insert(key).second)
		{
			fprintf(stderr, "d3d8: f%u type=%u n=%u %s\n", GuiFrameCount, type, n, key.c_str());
			// RECOMP_D3D_DUMPTEX=<dir>: each new setup's stage textures, as tex<stage>_<setup>.ppm (colour) and .pgm (alpha).
			static const char* dumpDir = getenv("RECOMP_D3D_DUMPTEX");
			for (int st = 0; dumpDir && st < 2; st++)
			{
				uint32_t t = StageTex[st];
				if (!t || !Surfaces.count(t)) continue;
				std::vector<uint32_t> px;
				ConvertSurface(Surfaces[t], px);
				const DSurface& ts = Surfaces[t];
				char path[512];
				snprintf(path, sizeof path, "%s/tex%d_%03zu.ppm", dumpDir, st, seen.size());
				if (FILE* f = fopen(path, "wb")) { fprintf(f, "P6 %u %u 255\n", ts.w, ts.h); for (uint32_t v : px) { uint8_t rgb[3] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16) }; fwrite(rgb, 1, 3, f); } fclose(f); }
				snprintf(path, sizeof path, "%s/tex%d_%03zu.pgm", dumpDir, st, seen.size());
				if (FILE* f = fopen(path, "wb")) { fprintf(f, "P5 %u %u 255\n", ts.w, ts.h); for (uint32_t v : px) { uint8_t a = (uint8_t)(v >> 24); fwrite(&a, 1, 1, f); } fclose(f); }
			}
		}
		if (skip && key.find(skip) != std::string::npos) return;
	}
	GpuSubmitPart();
	DrawCmd cmd;
	cmd.first = (uint32_t)FrameVerts.size();
	cmd.count = (uint32_t)order.size();
	D8ConvertVertices(setup, order, index);
	SnapshotDrawState(cmd);
	D8Commands().push_back(cmd);
	// RECOMP_D3D_DRAWLIST=<frame>: every draw of that frame with its screen bounds, to find the draw
	// behind something on screen.
	static const int listFrame = getenv("RECOMP_D3D_DRAWLIST") ? atoi(getenv("RECOMP_D3D_DRAWLIST")) : -1;
	if ((int)GuiFrameCount == listFrame)
	{
		float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
		for (uint32_t i = cmd.first; i < cmd.first + cmd.count; i++)
		{
			const HostVertex& v = FrameVerts[i];
			if (v.pos[3] <= 0) continue;
			float x = (v.pos[0] / v.pos[3] + 1) * 0.5f * D8ScreenW, y = (1 - v.pos[1] / v.pos[3]) * 0.5f * D8ScreenH;
			x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
		}
		static int ordinal = 0;
		static const int dumpDraw = getenv("RECOMP_D3D_DUMPDRAW") ? atoi(getenv("RECOMP_D3D_DUMPDRAW")) : -1;
		if (ordinal == dumpDraw)
			for (uint32_t i = cmd.first; i < cmd.first + std::min<uint32_t>(cmd.count, 24); i++)
			{
				const HostVertex& v = FrameVerts[i];
				fprintf(stderr, "  v%u clip=(%.2f %.2f %.2f %.2f) uv=(%.2f %.2f %.2f)\n", i - cmd.first, v.pos[0], v.pos[1], v.pos[2], v.pos[3], v.uv0[0], v.uv0[1], v.uv0[2]);
			}
		uint32_t t0 = StageTex[0];
		const DSurface* ts = t0 && Surfaces.count(t0) ? &Surfaces[t0] : nullptr;
		fprintf(stderr, "draw %d: n=%u bounds=%.0f,%.0f-%.0f,%.0f tex=%ux%u tci=%x ttf=%x light=%u fog=%u z=%u/%u zfunc=%u zbias=%u vpz=%.2f-%.2f blend=%u z0=%.4f\n", ordinal++, n, x0, y0, x1, y1,
			ts ? ts->w : 0, ts ? ts->h : 0, TSS[0][11], TSS[0][24], RS[137], RS[28], RS[7], RS[14], RS[23], RS[47], Viewport7.minz, Viewport7.maxz, RS[27],
			FrameVerts[cmd.first].pos[3] != 0 ? FrameVerts[cmd.first].pos[2] / FrameVerts[cmd.first].pos[3] : 0);
	}
}

// The game wrote into the back buffer's memory (Bink copies movie frames straight into it), but the
// frame is drawn on the GPU: show those pixels as a full-screen picture at this point in the frame.
static bool D8BackBufferWritten;
static uint32_t D8MovieFrame;  // the last frame that showed such pixels; touch.inc treats it as a cutscene
static void D8DrawBackBufferPixels()
{
	D8MovieFrame = GuiFrameCount + 1;
	uint32_t rs[256], tss[8][32], tex[8];
	memcpy(rs, RS, sizeof rs); memcpy(tss, TSS, sizeof tss); memcpy(tex, StageTex, sizeof tex);
	RS[7] = RS[14] = RS[15] = RS[27] = RS[28] = RS[29] = 0;
	RS[22] = 1;  // D3DCULL_NONE
	StageTex[0] = D8BackBuffer; StageTex[1] = 0;
	TSS[0][1] = TSS[0][4] = 2; TSS[0][2] = TSS[0][5] = 2;  // select the texture's colour and alpha
	TSS[1][1] = TSS[1][4] = 1;  // stage 1 off
	TSS[0][13] = TSS[0][14] = 3; TSS[0][16] = TSS[0][17] = 1; TSS[0][18] = 0;  // clamped, point-sampled
	GpuSubmitPart();
	DrawCmd cmd;
	cmd.first = (uint32_t)FrameVerts.size();
	cmd.count = 6;
	static const float corners[6][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 0, 1 } };
	for (const auto& c : corners)
	{
		HostVertex v{};
		v.pos[0] = c[0] * 2 - 1; v.pos[1] = 1 - c[1] * 2; v.pos[2] = 0; v.pos[3] = 1;
		memset(v.diffuse, 0xFF, 4);
		v.uv0[0] = c[0]; v.uv0[1] = c[1];
		FrameVerts.push_back(v);
	}
	SnapshotDrawState(cmd);
	D8Commands().push_back(cmd);
	Surfaces[D8BackBuffer].dirty = true;
	memcpy(RS, rs, sizeof rs); memcpy(TSS, tss, sizeof tss); memcpy(StageTex, tex, sizeof tex);
}

static void D8Present()
{
	RenderTarget = D8BackBuffer;
	GpuPresentFrame();
	D8FreeReleased();
}

static std::vector<D8Element> D8ParseDecl(uint32_t p)
{
	std::vector<D8Element> e;
	uint32_t stream = 0, offset = 0;
	static const uint32_t sizes[] = { 4, 8, 12, 16, 4, 4, 4, 8 };
	for (int guard = 0; guard < 256; guard++, p += 4)
	{
		uint32_t t = R32(p);
		if (t == 0xFFFFFFFF) break;
		uint32_t kind = t >> 29;
		if (kind == 1) { stream = t & 0xF; offset = 0; }
		else if (kind == 2)
		{
			if (t & 0x10000000) offset += 4 * ((t >> 16) & 0xF);  // D3DVSD_SKIP
			else
			{
				uint32_t type = (t >> 16) & 0xF;
				e.push_back({ stream, offset, type, t & 0x1F });
				offset += type < 8 ? sizes[type] : 4;
			}
		}
		else if (kind == 4) p += 4 * ((t >> 25) & 0xF) * 4;  // D3DVSD_CONST: skip its data
	}
	return e;
}

static void D8FillCaps(uint32_t p)
{
	memset(M + p, 0, 212);
	auto f = [](float v) { uint32_t u; memcpy(&u, &v, 4); return u; };
	W32(p + 0, 1);                       // D3DDEVTYPE_HAL
	W32(p + 8, 0x20000);                 // Caps: read scanline
	W32(p + 12, 0x20000);                // Caps2: full-screen gamma
	W32(p + 16, 0x20);                   // Caps3
	W32(p + 20, 0x80000001u);            // presentation intervals: immediate, one
	W32(p + 28, 0x10000 | 0x80000 | 0x400 | 0x200 | 0x10);  // DevCaps: HW T&L, HW raster, TL vertices
	W32(p + 32, 0x2 | 0x10 | 0x20 | 0x40 | 0x80);           // PrimitiveMiscCaps: mask z, culling
	W32(p + 36, 0x1 | 0x10 | 0x80 | 0x100 | 0x4000);        // RasterCaps: dither, z test, fog, z bias
	W32(p + 40, 0xFF); W32(p + 44, 0x1FFF); W32(p + 48, 0x1FFF); W32(p + 52, 0xFF);
	W32(p + 56, 0x84208);                // ShadeCaps
	W32(p + 60, 0x1 | 0x4 | 0x4000 | 0x400);  // TextureCaps: perspective, alpha, mipmap, projected
	W32(p + 64, 0x03030300); W32(p + 76, 0x7);
	W32(p + 88, 2048); W32(p + 92, 2048); W32(p + 100, 8192); W32(p + 104, 2048); W32(p + 108, 1);
	W32(p + 112, f(1e10f));
	W32(p + 116, f(-8192)); W32(p + 120, f(-8192)); W32(p + 124, f(8192)); W32(p + 128, f(8192));
	W32(p + 140, 8);                     // FVFCaps: 8 texture coordinate sets
	W32(p + 144, 0x0086FFFF);            // TextureOpCaps: the ops the shared shader implements
	W32(p + 148, 2); W32(p + 152, 2);    // two texture stages
	W32(p + 156, 0x1 | 0x2 | 0x8 | 0x10);  // VertexProcessingCaps: texgen, material source, lights
	W32(p + 160, 8);
	W32(p + 176, f(1));
	W32(p + 180, 0xFFFFF); W32(p + 184, 0xFFFFF); W32(p + 188, 16); W32(p + 192, 255);
	W32(p + 196, 0xFFFE0000u);           // no vertex shaders
	W32(p + 204, 0xFFFF0000u);           // no pixel shaders
	W32(p + 208, f(1));
}

static const uint32_t D8Modes[][2] = { { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 960 }, { 1600, 1200 } };

static void D8ResetDevice(uint32_t params)
{
	uint32_t w = R32(params), h = R32(params + 4);
	if (!w || !h) { w = 1024; h = 768; }
	D8ScreenW = w; D8ScreenH = h;
	if (!D8BackBuffer) D8BackBuffer = D8NewSurface(w, h, D3DFMT_X8R8G8B8);
	else { DSurface& s = Surfaces[D8BackBuffer]; Heap.Free(s.bits); D8InitSurface(s, w, h, D3DFMT_X8R8G8B8); }
	if (!D8DepthBuffer) D8DepthBuffer = D8NewSurface(w, h, D3DFMT_D16);
	D8Bind(D8CurrentTarget, D8BackBuffer);
	RenderTarget = D8BackBuffer;
	Viewport7 = { 0, 0, w, h, 0, 1 };
	ResetDeviceState();
	RS[137] = 1;  // D3DRS_LIGHTING defaults on in Direct3D 8
	RS[141] = 1; RS[145] = 1; RS[146] = 2; RS[147] = 0; RS[148] = 0;
	for (auto& m : D8TexTransform) { memset(m, 0, sizeof m); m[0] = m[5] = m[10] = m[15] = 1; }
	memset(D8Material, 0, sizeof D8Material);
}

static void InitD3D8()
{
	static bool done = false;
	if (done) return;
	done = true;
	using F = std::function<uint32_t(CPU*, uint32_t)>;
	auto m = [](int bytes, F f) { return std::make_pair(bytes, std::move(f)); };
	auto ok = [m](int bytes) { return m(bytes, [](CPU*, uint32_t) { return 0u; }); };
	auto one = m(0, [](CPU*, uint32_t) { return 1u; });
	auto noInterface = m(8, [](CPU* c, uint32_t) { W32(Arg(c, 2), 0); return 0x80004002u; });
	auto getDevice = m(4, [](CPU* c, uint32_t) { W32(Arg(c, 1), D8Device); return 0u; });
	auto addRef = m(0, [](CPU* c, uint32_t) { return D8AddRef(Arg(c, 0)); });
	auto release = m(0, [](CPU* c, uint32_t) { return D8Release(Arg(c, 0)); });
	auto resource = [&](ComMethods extra) {
		ComMethods r = { { 0, noInterface }, { 1, addRef }, { 2, release }, { 3, getDevice }, { 4, ok(16) }, { 5, ok(12) }, { 6, ok(4) },
			{ 7, m(4, [](CPU*, uint32_t) { return 0u; }) }, { 8, m(0, [](CPU*, uint32_t) { return 0u; }) }, { 9, ok(0) } };
		for (auto& [k, v] : extra) r[k] = v;
		return r; };

	D8VTSurface = MakeComVTable(11, "IDirect3DSurface8", {
		{ 0, noInterface }, { 1, addRef }, { 2, release }, { 3, getDevice }, { 4, ok(16) }, { 5, ok(12) }, { 6, ok(4) },
		{ 7, m(8, [](CPU* c, uint32_t) { W32(Arg(c, 2), 0); return 0x80004002u; }) },
		{ 8, m(4, [](CPU* c, uint32_t) { D8SurfaceDesc(Arg(c, 0), Arg(c, 1)); return 0u; }) },
		{ 9, m(12, [](CPU* c, uint32_t) {
			if (Arg(c, 0) == D8BackBuffer && !(Arg(c, 3) & 0x10)) D8BackBufferWritten = true;  // not D3DLOCK_READONLY
			return D8LockSurface(Arg(c, 0), Arg(c, 1), Arg(c, 2)); }) },
		{ 10, m(0, [](CPU* c, uint32_t) {
			if (Arg(c, 0) == D8BackBuffer && D8BackBufferWritten) { D8BackBufferWritten = false; D8DrawBackBufferPixels(); }
			return 0u; }) },
	});

	auto texLevel = [](CPU* c, uint32_t level) -> uint32_t {
		auto it = D8Textures.find(Arg(c, 0));
		if (it == D8Textures.end() || level >= it->second.levels.size()) return 0;
		return it->second.levels[level]; };
	D8VTTexture = MakeComVTable(19, "IDirect3DTexture8", resource({
		{ 10, m(0, [](CPU*, uint32_t) { return 3u; }) },  // D3DRTYPE_TEXTURE
		{ 11, m(4, [](CPU*, uint32_t) { return 0u; }) }, { 12, m(0, [](CPU*, uint32_t) { return 0u; }) },
		{ 13, m(0, [](CPU* c, uint32_t) { return (uint32_t)D8Textures[Arg(c, 0)].levels.size(); }) },
		{ 14, m(8, [texLevel](CPU* c, uint32_t) -> uint32_t { uint32_t s = texLevel(c, Arg(c, 1)); if (!s) return D3DERR_INVALIDCALL; D8SurfaceDesc(s, Arg(c, 2)); return 0; }) },
		{ 15, m(8, [texLevel](CPU* c, uint32_t) -> uint32_t { uint32_t s = texLevel(c, Arg(c, 1)); W32(Arg(c, 2), s); D8AddRef(s); return s ? 0 : D3DERR_INVALIDCALL; }) },
		{ 16, m(16, [texLevel](CPU* c, uint32_t) -> uint32_t { uint32_t s = texLevel(c, Arg(c, 1)); return s ? D8LockSurface(s, Arg(c, 2), Arg(c, 3)) : D3DERR_INVALIDCALL; }) },
		{ 17, ok(4) }, { 18, ok(4) },
	}));

	auto bufferLock = m(16, [](CPU* c, uint32_t) {
		D8Buffer& b = D8Buffers[Arg(c, 0)];
		W32(Arg(c, 3), b.bits + Arg(c, 1));
		return 0u; });
	D8VTVertexBuffer = MakeComVTable(14, "IDirect3DVertexBuffer8", resource({
		{ 10, m(0, [](CPU*, uint32_t) { return 6u; }) }, { 11, bufferLock }, { 12, ok(0) },
		{ 13, m(4, [](CPU* c, uint32_t) { D8Buffer& b = D8Buffers[Arg(c, 0)]; uint32_t d = Arg(c, 1);
			W32(d, 100); W32(d + 4, 6); W32(d + 8, 0); W32(d + 12, 0); W32(d + 16, b.size); W32(d + 20, b.fvf); return 0u; }) },
	}));
	D8VTIndexBuffer = MakeComVTable(14, "IDirect3DIndexBuffer8", resource({
		{ 10, m(0, [](CPU*, uint32_t) { return 7u; }) }, { 11, bufferLock }, { 12, ok(0) },
		{ 13, m(4, [](CPU* c, uint32_t) { D8Buffer& b = D8Buffers[Arg(c, 0)]; uint32_t d = Arg(c, 1);
			W32(d, b.format); W32(d + 4, 7); W32(d + 8, 0); W32(d + 12, 0); W32(d + 16, b.size); return 0u; }) },
	}));

	auto newBuffer = [](uint32_t vtable, uint32_t size) {
		uint32_t obj = NewComInstance(vtable);
		D8Buffer& b = D8Buffers[obj];
		b.size = size; b.bits = Heap.Alloc(std::max<uint32_t>(size, 16));
		return obj; };

	D8VTDevice = MakeComVTable(97, "IDirect3DDevice8", {
		{ 0, noInterface }, { 1, one }, { 2, one },
		{ 3, ok(0) },                                                           // TestCooperativeLevel
		{ 4, m(0, [](CPU*, uint32_t) { return 128u << 20; }) },                 // GetAvailableTextureMem
		{ 5, ok(4) },
		{ 6, m(4, [](CPU* c, uint32_t) { W32(Arg(c, 1), D8Direct3D); return 0u; }) },
		{ 7, m(4, [](CPU* c, uint32_t) { D8FillCaps(Arg(c, 1)); return 0u; }) },
		{ 8, m(4, [](CPU* c, uint32_t) { uint32_t p = Arg(c, 1); W32(p, D8ScreenW); W32(p + 4, D8ScreenH); W32(p + 8, 60); W32(p + 12, D3DFMT_X8R8G8B8); return 0u; }) },
		{ 9, m(4, [](CPU* c, uint32_t) { uint32_t p = Arg(c, 1); W32(p, 0); W32(p + 4, 1); W32(p + 8, 0); W32(p + 12, 0x40); return 0u; }) },
		{ 10, ok(12) }, { 11, ok(12) }, { 12, m(4, [](CPU*, uint32_t) { return 0u; }) },  // cursor
		{ 14, m(4, [](CPU* c, uint32_t) { D8ResetDevice(Arg(c, 1)); return 0u; }) },
		{ 15, m(16, [](CPU*, uint32_t) { D8Present(); return 0u; }) },
		{ 16, m(12, [](CPU* c, uint32_t) { W32(Arg(c, 3), D8BackBuffer); D8AddRef(D8BackBuffer); return 0u; }) },
		{ 17, m(4, [](CPU* c, uint32_t) { W32(Arg(c, 1), 1); W32(Arg(c, 1) + 4, 0); return 0u; }) },
		{ 18, m(8, [](CPU* c, uint32_t) { memcpy(GammaRamp, M + Arg(c, 2), sizeof GammaRamp); GammaSet = true; return 0u; }) },
		{ 19, m(4, [](CPU* c, uint32_t) { memcpy(M + Arg(c, 1), GammaRamp, sizeof GammaRamp); return 0u; }) },
		{ 20, m(28, [](CPU* c, uint32_t) -> uint32_t {                         // CreateTexture
			uint32_t w = Arg(c, 1), h = Arg(c, 2), levels = Arg(c, 3), format = Arg(c, 5);
			if (!D8TextureFormat(format)) { W32(Arg(c, 7), 0); return D3DERR_INVALIDCALL; }
			uint32_t maxLevels = 1;
			for (uint32_t x = std::max(w, h); x > 1; x >>= 1) maxLevels++;
			if (!levels || levels > maxLevels) levels = maxLevels;
			uint32_t obj = NewComInstance(D8VTTexture);
			D8Texture& t = D8Textures[obj];
			t.format = format;
			for (uint32_t l = 0; l < levels; l++) t.levels.push_back(D8NewSurface(std::max<uint32_t>(w >> l, 1), std::max<uint32_t>(h >> l, 1), format));
			for (uint32_t l = 0; l < levels; l++)
			{
				DSurface& s = Surfaces[t.levels[l]];
				s.root = t.levels[0]; s.level = (int)l; s.levels = (int)levels;
				s.nextMip = l + 1 < levels ? t.levels[l + 1] : 0;
				D8LevelOwner[t.levels[l]] = obj;
			}
			if (Arg(c, 4) & 1) Surfaces[t.levels[0]].renderTarget = true;  // D3DUSAGE_RENDERTARGET
			W32(Arg(c, 7), obj);
			return 0; }) },
		{ 21, m(32, [](CPU* c, uint32_t) { W32(Arg(c, 8), 0); return D3DERR_NOTAVAILABLE; }) },
		{ 22, m(24, [](CPU* c, uint32_t) { W32(Arg(c, 6), 0); return D3DERR_NOTAVAILABLE; }) },
		{ 23, m(20, [newBuffer](CPU* c, uint32_t) {                             // CreateVertexBuffer
			uint32_t obj = newBuffer(D8VTVertexBuffer, Arg(c, 1));
			D8Buffers[obj].fvf = Arg(c, 3);
			W32(Arg(c, 5), obj); return 0u; }) },
		{ 24, m(20, [newBuffer](CPU* c, uint32_t) {                             // CreateIndexBuffer
			uint32_t obj = newBuffer(D8VTIndexBuffer, Arg(c, 1));
			D8Buffers[obj].format = Arg(c, 3);
			W32(Arg(c, 5), obj); return 0u; }) },
		{ 25, m(24, [](CPU* c, uint32_t) { W32(Arg(c, 6), D8NewSurface(Arg(c, 1), Arg(c, 2), Arg(c, 3))); return 0u; }) },
		{ 26, m(20, [](CPU* c, uint32_t) { W32(Arg(c, 5), D8NewSurface(Arg(c, 1), Arg(c, 2), Arg(c, 3))); return 0u; }) },
		{ 27, m(16, [](CPU* c, uint32_t) { W32(Arg(c, 4), D8NewSurface(Arg(c, 1), Arg(c, 2), Arg(c, 3))); return 0u; }) },
		{ 28, m(20, [](CPU* c, uint32_t) -> uint32_t {                          // CopyRects
			auto si = Surfaces.find(Arg(c, 1)), di = Surfaces.find(Arg(c, 4));
			if (si == Surfaces.end() || di == Surfaces.end()) return D3DERR_INVALIDCALL;
			const DSurface& src = si->second; DSurface& dst = di->second;
			uint32_t rects = Arg(c, 2), count = rects ? Arg(c, 3) : 1, points = Arg(c, 5);
			for (uint32_t i = 0; i < count; i++)
			{
				uint32_t l = 0, t = 0, r = src.w, b = src.h;
				if (rects) { l = R32(rects + 16 * i); t = R32(rects + 16 * i + 4); r = R32(rects + 16 * i + 8); b = R32(rects + 16 * i + 12); }
				uint32_t dx = points ? R32(points + 8 * i) : l, dy = points ? R32(points + 8 * i + 4) : t;
				if (r <= l || b <= t || !D8CopyRect(src, l, t, r - l, b - t, dst, dx, dy)) return D3DERR_INVALIDCALL;
			}
			return 0; }) },
		{ 29, m(8, [](CPU* c, uint32_t) -> uint32_t {                           // UpdateTexture
			auto si = D8Textures.find(Arg(c, 1)), di = D8Textures.find(Arg(c, 2));
			if (si == D8Textures.end() || di == D8Textures.end()) return D3DERR_INVALIDCALL;
			const std::vector<uint32_t>& from = si->second.levels;
			const std::vector<uint32_t>& to = di->second.levels;
			size_t skip = 0;
			while (skip < from.size() && Surfaces[from[skip]].w > Surfaces[to[0]].w) skip++;
			for (size_t l = 0; l + skip < from.size() && l < to.size(); l++)
			{
				const DSurface& src = Surfaces[from[l + skip]]; DSurface& dst = Surfaces[to[l]];
				if (!D8CopyRect(src, 0, 0, src.w, src.h, dst, 0, 0)) return D3DERR_INVALIDCALL;
			}
			return 0; }) },
		{ 30, ok(4) },
		{ 31, m(8, [](CPU* c, uint32_t) {                                        // SetRenderTarget
			if (!Arg(c, 1) || !Surfaces.count(Arg(c, 1))) return 0u;
			D8Bind(D8CurrentTarget, Arg(c, 1));
			if (D8CurrentTarget != D8BackBuffer) Surfaces[D8CurrentTarget].renderTarget = true;
			static const bool trace = getenv("RECOMP_D3D_TRACE") != nullptr;
			static std::set<uint32_t> seen;
			if (trace && seen.insert(D8CurrentTarget).second) fprintf(stderr, "d3d8: f%u render target %x %ux%u\n", GuiFrameCount, D8CurrentTarget, D8TargetW(), D8TargetH());
			Viewport7 = { 0, 0, D8TargetW(), D8TargetH(), 0, 1 };  // as D3D8 does
			return 0u; }) },
		{ 32, m(4, [](CPU* c, uint32_t) { W32(Arg(c, 1), D8CurrentTarget); D8AddRef(D8CurrentTarget); return 0u; }) },
		{ 33, m(4, [](CPU* c, uint32_t) { W32(Arg(c, 1), D8DepthBuffer); D8AddRef(D8DepthBuffer); return 0u; }) },
		{ 34, ok(0) }, { 35, ok(0) },                                            // BeginScene, EndScene
		{ 36, m(24, [](CPU* c, uint32_t) {                                       // Clear
			DrawCmd cmd; cmd.isClear = true; cmd.clearFlags = Arg(c, 3); cmd.clearColor = Arg(c, 4); cmd.clearZ = ArgF32(c, 5);
			if (getenv("RECOMP_D3D_DRAWLIST") && (int)GuiFrameCount == atoi(getenv("RECOMP_D3D_DRAWLIST")))
				fprintf(stderr, "clear: flags=%x rects=%u z=%.3f after %zu draws\n", Arg(c, 3), Arg(c, 1), cmd.clearZ, FrameCmds.size());
			D8Commands().push_back(cmd); return 0u; }) },
		{ 37, m(8, [](CPU* c, uint32_t) {                                        // SetTransform
			uint32_t state = Arg(c, 1), p = Arg(c, 2);
			float* dst = state == 256 ? Transforms[0] : state == 2 ? Transforms[1] : state == 3 ? Transforms[2] : (state >= 16 && state < 24) ? D8TexTransform[state - 16] : nullptr;
			if (dst) for (int i = 0; i < 16; i++) dst[i] = (float)RF32(p + 4 * i);
			return 0u; }) },
		{ 38, m(8, [](CPU* c, uint32_t) {
			uint32_t state = Arg(c, 1), p = Arg(c, 2);
			const float* src = state == 256 ? Transforms[0] : state == 2 ? Transforms[1] : state == 3 ? Transforms[2] : (state >= 16 && state < 24) ? D8TexTransform[state - 16] : nullptr;
			if (src) memcpy(M + p, src, 64);
			return 0u; }) },
		{ 40, m(4, [](CPU* c, uint32_t) {                                        // SetViewport
			uint32_t p = Arg(c, 1);
			Viewport7 = { R32(p), R32(p + 4), R32(p + 8), R32(p + 12), (float)RF32(p + 16), (float)RF32(p + 20) };
			return 0u; }) },
		{ 41, m(4, [](CPU* c, uint32_t) {
			uint32_t p = Arg(c, 1);
			W32(p, Viewport7.x); W32(p + 4, Viewport7.y); W32(p + 8, Viewport7.w); W32(p + 12, Viewport7.h);
			memcpy(M + p + 16, &Viewport7.minz, 4); memcpy(M + p + 20, &Viewport7.maxz, 4);
			return 0u; }) },
		{ 42, m(4, [](CPU* c, uint32_t) { for (int i = 0; i < 17; i++) D8Material[i] = (float)RF32(Arg(c, 1) + 4 * i); return 0u; }) },
		{ 43, m(4, [](CPU* c, uint32_t) { memcpy(M + Arg(c, 1), D8Material, sizeof D8Material); return 0u; }) },
		{ 44, m(8, [](CPU* c, uint32_t) {                                        // SetLight
			uint32_t p = Arg(c, 2);
			D8Light& l = D8Lights[Arg(c, 1)];
			l.type = R32(p);
			for (int k = 0; k < 4; k++) { l.diffuse[k] = (float)RF32(p + 4 + 4 * k); l.ambient[k] = (float)RF32(p + 36 + 4 * k); }
			for (int k = 0; k < 3; k++) { l.pos[k] = (float)RF32(p + 52 + 4 * k); l.dir[k] = (float)RF32(p + 64 + 4 * k); l.att[k] = (float)RF32(p + 84 + 4 * k); }
			l.range = (float)RF32(p + 76);
			return 0u; }) },
		{ 46, m(8, [](CPU* c, uint32_t) { D8Lights[Arg(c, 1)].enabled = Arg(c, 2) != 0; return 0u; }) },
		{ 47, m(8, [](CPU* c, uint32_t) { W32(Arg(c, 2), D8Lights.count(Arg(c, 1)) && D8Lights[Arg(c, 1)].enabled); return 0u; }) },
		{ 48, ok(8) },
		{ 50, m(8, [](CPU* c, uint32_t) { if (Arg(c, 1) < 256) RS[Arg(c, 1)] = Arg(c, 2); return 0u; }) },
		{ 51, m(8, [](CPU* c, uint32_t) { W32(Arg(c, 2), Arg(c, 1) < 256 ? RS[Arg(c, 1)] : 0); return 0u; }) },
		{ 58, ok(4) }, { 59, ok(4) },
		{ 60, m(8, [](CPU* c, uint32_t) {                                        // GetTexture
			uint32_t root = Arg(c, 1) < 8 ? StageTex[Arg(c, 1)] : 0, tex = 0;
			for (auto& [obj, t] : D8Textures) if (!t.levels.empty() && t.levels[0] == root) { tex = obj; break; }
			W32(Arg(c, 2), tex); D8AddRef(tex); return 0u; }) },
		{ 61, m(8, [](CPU* c, uint32_t) {                                        // SetTexture
			uint32_t stage = Arg(c, 1), tex = Arg(c, 2);
			if (stage >= 8) return 0u;
			auto it = D8Textures.find(tex);
			if (it == D8Textures.end() || it->second.levels.empty()) tex = 0;
			D8Bind(D8StageTextures[stage], tex);
			StageTex[stage] = tex ? it->second.levels[0] : 0;
			return 0u; }) },
		{ 62, m(12, [](CPU* c, uint32_t) { W32(Arg(c, 3), Arg(c, 1) < 8 && Arg(c, 2) < 32 ? TSS[Arg(c, 1)][Arg(c, 2)] : 0); return 0u; }) },
		{ 63, m(12, [](CPU* c, uint32_t) { if (Arg(c, 1) < 8 && Arg(c, 2) < 32) TSS[Arg(c, 1)][Arg(c, 2)] = Arg(c, 3); return 0u; }) },
		{ 64, m(4, [](CPU* c, uint32_t) { if (Arg(c, 1)) W32(Arg(c, 1), 1); return 0u; }) },
		{ 65, m(12, [](CPU*, uint32_t) { return 1u; }) },                        // GetInfo: S_FALSE
		{ 66, ok(8) }, { 68, ok(4) },
		{ 70, m(12, [](CPU* c, uint32_t) {                                       // DrawPrimitive
			uint32_t type = Arg(c, 1), start = Arg(c, 2);
			D8RecordDraw(type, D8VertexCount(type, Arg(c, 3)), [start](uint32_t i) { return start + i; });
			return 0u; }) },
		{ 71, m(20, [](CPU* c, uint32_t) {                                       // DrawIndexedPrimitive
			uint32_t type = Arg(c, 1), startIndex = Arg(c, 4);
			D8Buffer& ib = D8Buffers[D8Indices];
			bool wide = ib.format == D3DFMT_INDEX32;
			uint32_t base = D8BaseVertex, bits = ib.bits;
			D8RecordDraw(type, D8VertexCount(type, Arg(c, 5)), [=](uint32_t i) {
				uint32_t at = startIndex + i;
				return base + (wide ? R32(bits + 4 * at) : R16(bits + 2 * at)); });
			return 0u; }) },
		{ 72, m(16, [](CPU* c, uint32_t) {                                       // DrawPrimitiveUP
			uint32_t type = Arg(c, 1);
			static uint32_t upBuffer = 0;
			if (!upBuffer) upBuffer = NewComInstance(D8VTVertexBuffer);
			D8Buffers[upBuffer].bits = Arg(c, 3);
			D8Bind(D8Streams[0], upBuffer); D8Strides[0] = Arg(c, 4);
			D8RecordDraw(type, D8VertexCount(type, Arg(c, 2)), [](uint32_t i) { return i; });
			D8Bind(D8Streams[0], 0); D8Strides[0] = 0;  // D3D8 unbinds stream 0 after a UP draw
			return 0u; }) },
		{ 73, m(32, [](CPU* c, uint32_t) {                                       // DrawIndexedPrimitiveUP
			uint32_t type = Arg(c, 1), indices = Arg(c, 5);
			bool wide = Arg(c, 6) == D3DFMT_INDEX32;
			static uint32_t upBuffer = 0;
			if (!upBuffer) upBuffer = NewComInstance(D8VTVertexBuffer);
			D8Buffers[upBuffer].bits = Arg(c, 7);
			D8Bind(D8Streams[0], upBuffer); D8Strides[0] = Arg(c, 8);
			D8RecordDraw(type, D8VertexCount(type, Arg(c, 4)), [=](uint32_t i) { return wide ? R32(indices + 4 * i) : R16(indices + 2 * i); });
			D8Bind(D8Streams[0], 0); D8Strides[0] = 0;
			return 0u; }) },
		{ 75, m(16, [](CPU* c, uint32_t) -> uint32_t {                          // CreateVertexShader
			if (Arg(c, 2)) { fprintf(stderr, "d3d8: programmable vertex shader refused\n"); return D3DERR_INVALIDCALL; }
			uint32_t handle = (D8NextDecl++ << 1) | 1;
			D8Decls[handle] = D8ParseDecl(Arg(c, 1));
			W32(Arg(c, 3), handle);
			return 0; }) },
		{ 76, m(4, [](CPU* c, uint32_t) { D8Shader = Arg(c, 1); return 0u; }) },
		{ 77, m(4, [](CPU* c, uint32_t) { W32(Arg(c, 1), D8Shader); return 0u; }) },
		{ 78, m(4, [](CPU* c, uint32_t) { D8Decls.erase(Arg(c, 1)); return 0u; }) },
		{ 79, ok(12) },
		{ 83, m(12, [](CPU* c, uint32_t) { if (Arg(c, 1) < 16) { D8Bind(D8Streams[Arg(c, 1)], Arg(c, 2)); D8Strides[Arg(c, 1)] = Arg(c, 3); } return 0u; }) },
		{ 84, m(12, [](CPU* c, uint32_t) { uint32_t s = Arg(c, 1) & 15; W32(Arg(c, 2), D8Streams[s]); D8AddRef(D8Streams[s]); W32(Arg(c, 3), D8Strides[s]); return 0u; }) },
		{ 85, m(8, [](CPU* c, uint32_t) { D8Bind(D8Indices, Arg(c, 1)); D8BaseVertex = Arg(c, 2); return 0u; }) },
		{ 86, m(8, [](CPU* c, uint32_t) { W32(Arg(c, 1), D8Indices); D8AddRef(D8Indices); W32(Arg(c, 2), D8BaseVertex); return 0u; }) },
		{ 87, m(8, [](CPU* c, uint32_t) { W32(Arg(c, 2), 0); return D3DERR_INVALIDCALL; }) },
		{ 88, ok(4) }, { 90, ok(4) }, { 91, ok(12) },
	});

	D8VTDirect3D = MakeComVTable(16, "IDirect3D8", {
		{ 0, noInterface }, { 1, one }, { 2, one },
		{ 4, m(0, [](CPU*, uint32_t) { return 1u; }) },                          // GetAdapterCount
		{ 5, m(12, [](CPU* c, uint32_t) {                                        // GetAdapterIdentifier
			uint32_t p = Arg(c, 3);
			memset(M + p, 0, 1068);
			PutA(p, "nv4_disp.dll", 512); PutA(p + 512, "NVIDIA GeForce2 MX", 512);
			W32(p + 1024, 0x0000000Eu); W32(p + 1028, 0x00060000u);
			W32(p + 1032, 0x10DE); W32(p + 1036, 0x0110);
			return 0u; }) },
		{ 6, m(4, [](CPU*, uint32_t) { return (uint32_t)(sizeof D8Modes / sizeof D8Modes[0]); }) },
		{ 7, m(12, [](CPU* c, uint32_t) -> uint32_t {                           // EnumAdapterModes
			uint32_t i = Arg(c, 2), p = Arg(c, 3);
			if (i >= sizeof D8Modes / sizeof D8Modes[0]) return D3DERR_INVALIDCALL;
			W32(p, D8Modes[i][0]); W32(p + 4, D8Modes[i][1]); W32(p + 8, 60); W32(p + 12, D3DFMT_X8R8G8B8);
			return 0; }) },
		{ 8, m(8, [](CPU* c, uint32_t) { uint32_t p = Arg(c, 2); W32(p, 1024); W32(p + 4, 768); W32(p + 8, 60); W32(p + 12, D3DFMT_X8R8G8B8); return 0u; }) },
		{ 9, m(20, [](CPU* c, uint32_t) { return Arg(c, 3) == D3DFMT_X8R8G8B8 || Arg(c, 3) == D3DFMT_R5G6B5 ? 0u : D3DERR_NOTAVAILABLE; }) },
		{ 10, m(24, [](CPU* c, uint32_t) -> uint32_t {                          // CheckDeviceFormat
			uint32_t usage = Arg(c, 4), rtype = Arg(c, 5), format = Arg(c, 6);
			if (usage & 2) return format == D3DFMT_D16 || format == D3DFMT_D24X8 ? 0 : D3DERR_NOTAVAILABLE;  // depth-stencil
			if (usage & 1)  // render targets, and textures drawn into
				return format == D3DFMT_X8R8G8B8 || format == D3DFMT_A8R8G8B8 || (rtype != 3 && format == D3DFMT_R5G6B5) ? 0 : D3DERR_NOTAVAILABLE;
			if (getenv("RECOMP_D3D_TRACE")) fprintf(stderr, "d3d8: CheckDeviceFormat usage=%x rtype=%u format=%x\n", usage, rtype, format);
			if (rtype == 3 || rtype == 1) return D8TextureFormat(format) ? 0 : D3DERR_NOTAVAILABLE;
			return D3DERR_NOTAVAILABLE; }) },
		{ 11, m(20, [](CPU* c, uint32_t) { return Arg(c, 5) == 0 ? 0u : D3DERR_NOTAVAILABLE; }) },
		{ 12, m(20, [](CPU* c, uint32_t) { return Arg(c, 5) == D3DFMT_D16 || Arg(c, 5) == D3DFMT_D24X8 ? 0u : D3DERR_NOTAVAILABLE; }) },
		{ 13, m(12, [](CPU* c, uint32_t) { D8FillCaps(Arg(c, 3)); return 0u; }) },
		{ 14, m(4, [](CPU*, uint32_t) { return 0x10001u; }) },
		{ 15, m(24, [](CPU* c, uint32_t) {                                       // CreateDevice
			if (!D8Device) D8Device = NewComInstance(D8VTDevice);
			D8ResetDevice(Arg(c, 5));
			W32(Arg(c, 6), D8Device);
			return 0u; }) },
	});
}

static void RegisterD3D8Shims()
{
	AddShim("d3d8.dll", "Direct3DCreate8", 4, false, [](CPU*, uint32_t) {
		InitD3D8();
		if (!D8Direct3D) D8Direct3D = NewComInstance(D8VTDirect3D);
		return D8Direct3D; });
}
