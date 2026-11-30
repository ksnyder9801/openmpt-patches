// Standalone regression tests for bridge transport scope and the worker barrier.
#define MPT_WITH_VST
#define MPT_NO_NAMESPACE
#define OPENMPT_NAMESPACE
#define OPENMPT_NAMESPACE_BEGIN
#define OPENMPT_NAMESPACE_END
#include "../../common/stdafx.h"
#include <windows.h>
#include <tchar.h>
#include "../../pluginBridge/BridgeWrapper.h"
#include "../PluginWorkerTests.h"
#include <iostream>

OPENMPT_NAMESPACE_BEGIN
thread_local bool BridgeCommon::m_isAudioThread = false;
struct BridgeThreadProbe : BridgeCommon
{
	static bool Audio() { return m_isAudioThread; }
};
OPENMPT_NAMESPACE_END

static void Verify(bool result)
{
	if(!result) throw std::runtime_error("bridge worker regression");
}

int main()
{
	Verify(!BridgeThreadProbe::Audio());
	{
		BridgeWrapper::AudioThreadScope block;
		Verify(BridgeThreadProbe::Audio()); // MIDI before DSP must use audio IPC
		{
			BridgeWrapper::AudioThreadScope dsp;
			Verify(BridgeThreadProbe::Audio());
		}
		Verify(BridgeThreadProbe::Audio()); // cleanup after DSP must retain audio IPC
		try
		{
			BridgeWrapper::AudioThreadScope nested;
			throw std::runtime_error("unwind");
		} catch(const std::runtime_error &) { }
		Verify(BridgeThreadProbe::Audio());
		std::thread gui([] { Verify(!BridgeThreadProbe::Audio()); });
		gui.join(); // another thread must still use GUI IPC
	}
	Verify(!BridgeThreadProbe::Audio());
	{
		BridgeWrapper::AudioThreadScope native{false};
		Verify(!BridgeThreadProbe::Audio());
	}
	Test::RunPluginWorkerTests(Verify);
	std::cout << "PASS bridge transport scope, thread isolation, callback policy, worker overlap, barriers and audio equality\n";
}
