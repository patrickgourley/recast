// Libraries games link against that the ports run without, each answering as if its hardware were
// missing: Immersion's TouchSense force feedback (no device). Included into runtime.cpp with the
// other shims.

static void RegisterAbsentLibraryShims()
{
	auto fail = [](CPU*, uint32_t) { return 0u; };
	const char* I = "IFC23.dll";
	AddShim(I, "??0CImmProject@@QAE@XZ", 0, false, [](CPU* c, uint32_t) { return c->r[1].e; });
	AddShim(I, "??1CImmProject@@QAE@XZ", 0, false, fail);
	AddShim(I, "?CreateDevice@CImmDevice@@SAPAV1@PAUHINSTANCE__@@PAUHWND__@@@Z", 0, true, fail);
	AddShim(I, "?OpenFile@CImmProject@@QAEHPBDPAVCImmDevice@@@Z", 8, false, fail);
	AddShim(I, "?Start@CImmProject@@QAEHPBDKKPAVCImmDevice@@@Z", 16, false, fail);
	AddShim(I, "?Stop@CImmProject@@QAEHPBD@Z", 4, false, fail);
	AddShim(I, "?GetNumEffects@CImmProject@@QAEHXZ", 0, false, fail);
	AddShim(I, "?GetEffectName@CImmProject@@QAEPBDH@Z", 4, false, fail);
	AddShim(I, "?GetEffectType@CImmProject@@QAEKPBD@Z", 4, false, fail);
	AddShim(I, "?CreateEffectByIndex@CImmProject@@QAEPAVCImmCompoundEffect@@HPAVCImmDevice@@K@Z", 12, false, fail);
}
