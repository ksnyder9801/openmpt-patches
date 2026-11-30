// Reject input-synchronous creation, as Battery 4's COM initialization does.
// Used only by bridge_initialization.cmd in disposable bridge processes.
#include <windows.h>
#include <VstDefinitions.h>

static intptr_t VSTCALLBACK Dispatch(Vst::AEffect *effect, Vst::VstOpcodeToPlugin opcode, int32_t, intptr_t, void *, float)
{
	if(opcode == Vst::effClose) delete effect;
	return 0;
}

extern "C" __declspec(dllexport) Vst::AEffect * VSTCALLBACK VSTPluginMain(Vst::AudioMasterCallbackFunc host)
{
	const auto mode = host(nullptr, Vst::audioMasterCurrentId, 0, 0, nullptr, 0.0f);
	if(mode == 2) ExitProcess(123);
	if(mode == 1 || (InSendMessageEx(nullptr) & ISMEX_SEND)) return nullptr;
	if(host(nullptr, Vst::audioMasterVersion, 0, 0, nullptr, 0.0f) != Vst::kVstVersion) return nullptr;
	auto *effect = new Vst::AEffect{};
	effect->magic = Vst::kEffectMagic;
	effect->dispatcher = Dispatch;
	effect->uniqueID = Vst::FourCC("BIni");
	return effect;
}
