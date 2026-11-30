/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */
#pragma once
#include "openmpt/all/BuildSettings.hpp"
#include <VstDefinitions.h>
#include <atomic>

OPENMPT_NAMESPACE_BEGIN
class VstWorkerState
{
	static constexpr int Eligible = -1, Failure = -2, Overflow = -3;
	std::atomic<int> m_reason{Eligible};
public:
	bool CanProcess() const { return m_reason.load() == Eligible; }
	void Retire(int reason) { int expected = Eligible; m_reason.compare_exchange_strong(expected, reason); }
	void RetireFailure() { m_reason.store(Failure); }
	void RetireOverflow() { m_reason.store(Overflow); }
	void PlaybackStopped()
	{
		int reason = m_reason.load();
		if(reason >= 0 || reason == Overflow) m_reason.compare_exchange_strong(reason, Eligible);
	}
	static bool CanDeferWithoutRetiring(Vst::VstOpcodeToHost opcode, bool recordingAutomation = false)
	{
		return (opcode == Vst::audioMasterAutomate && !recordingAutomation)
			|| opcode == Vst::audioMasterNeedIdle || opcode == Vst::audioMasterUpdateDisplay
			|| opcode == Vst::audioMasterSizeWindow || opcode == Vst::audioMasterBeginEdit || opcode == Vst::audioMasterEndEdit;
	}
	const char *Reason() const
	{
		switch(m_reason.load())
		{
		case Eligible: return nullptr;
		case Failure: return "Plugin processing failure (until project reload)";
		case Overflow: return "Host callback queue full (retry after playback stop)";
		case Vst::audioMasterAutomate: return "Host callback: audioMasterAutomate (retry after playback stop)";
		case Vst::audioMasterVersion: return "Host callback: audioMasterVersion (retry after playback stop)";
		case Vst::audioMasterCurrentId: return "Host callback: audioMasterCurrentId (retry after playback stop)";
		case Vst::audioMasterIdle: return "Host callback: audioMasterIdle (retry after playback stop)";
		case Vst::audioMasterPinConnected: return "Host callback: audioMasterPinConnected (retry after playback stop)";
		case Vst::audioMasterWantMidi: return "Host callback: audioMasterWantMidi (retry after playback stop)";
		case Vst::audioMasterGetTime: return "Host callback: audioMasterGetTime (retry after playback stop)";
		case Vst::audioMasterProcessEvents: return "Host callback: audioMasterProcessEvents (retry after playback stop)";
		case Vst::audioMasterSetTime: return "Host callback: audioMasterSetTime (retry after playback stop)";
		case Vst::audioMasterTempoAt: return "Host callback: audioMasterTempoAt (retry after playback stop)";
		case Vst::audioMasterGetNumAutomatableParameters: return "Host callback: audioMasterGetNumAutomatableParameters (retry after playback stop)";
		case Vst::audioMasterGetParameterQuantization: return "Host callback: audioMasterGetParameterQuantization (retry after playback stop)";
		case Vst::audioMasterIOChanged: return "Host callback: audioMasterIOChanged (retry after playback stop)";
		case Vst::audioMasterNeedIdle: return "Host callback: audioMasterNeedIdle (retry after playback stop)";
		case Vst::audioMasterSizeWindow: return "Host callback: audioMasterSizeWindow (retry after playback stop)";
		case Vst::audioMasterGetSampleRate: return "Host callback: audioMasterGetSampleRate (retry after playback stop)";
		case Vst::audioMasterGetBlockSize: return "Host callback: audioMasterGetBlockSize (retry after playback stop)";
		case Vst::audioMasterGetInputLatency: return "Host callback: audioMasterGetInputLatency (retry after playback stop)";
		case Vst::audioMasterGetOutputLatency: return "Host callback: audioMasterGetOutputLatency (retry after playback stop)";
		case Vst::audioMasterGetPreviousPlug: return "Host callback: audioMasterGetPreviousPlug (retry after playback stop)";
		case Vst::audioMasterGetNextPlug: return "Host callback: audioMasterGetNextPlug (retry after playback stop)";
		case Vst::audioMasterWillReplaceOrAccumulate: return "Host callback: audioMasterWillReplaceOrAccumulate (retry after playback stop)";
		case Vst::audioMasterGetCurrentProcessLevel: return "Host callback: audioMasterGetCurrentProcessLevel (retry after playback stop)";
		case Vst::audioMasterGetAutomationState: return "Host callback: audioMasterGetAutomationState (retry after playback stop)";
		case Vst::audioMasterOfflineStart: return "Host callback: audioMasterOfflineStart (retry after playback stop)";
		case Vst::audioMasterOfflineRead: return "Host callback: audioMasterOfflineRead (retry after playback stop)";
		case Vst::audioMasterOfflineWrite: return "Host callback: audioMasterOfflineWrite (retry after playback stop)";
		case Vst::audioMasterOfflineGetCurrentPass: return "Host callback: audioMasterOfflineGetCurrentPass (retry after playback stop)";
		case Vst::audioMasterOfflineGetCurrentMetaPass: return "Host callback: audioMasterOfflineGetCurrentMetaPass (retry after playback stop)";
		case Vst::audioMasterSetOutputSampleRate: return "Host callback: audioMasterSetOutputSampleRate (retry after playback stop)";
		case Vst::audioMasterGetOutputSpeakerArrangement: return "Host callback: audioMasterGetOutputSpeakerArrangement (retry after playback stop)";
		case Vst::audioMasterGetVendorString: return "Host callback: audioMasterGetVendorString (retry after playback stop)";
		case Vst::audioMasterGetProductString: return "Host callback: audioMasterGetProductString (retry after playback stop)";
		case Vst::audioMasterGetVendorVersion: return "Host callback: audioMasterGetVendorVersion (retry after playback stop)";
		case Vst::audioMasterVendorSpecific: return "Host callback: audioMasterVendorSpecific (retry after playback stop)";
		case Vst::audioMasterSetIcon: return "Host callback: audioMasterSetIcon (retry after playback stop)";
		case Vst::audioMasterCanDo: return "Host callback: audioMasterCanDo (retry after playback stop)";
		case Vst::audioMasterGetLanguage: return "Host callback: audioMasterGetLanguage (retry after playback stop)";
		case Vst::audioMasterOpenWindow: return "Host callback: audioMasterOpenWindow (retry after playback stop)";
		case Vst::audioMasterCloseWindow: return "Host callback: audioMasterCloseWindow (retry after playback stop)";
		case Vst::audioMasterGetDirectory: return "Host callback: audioMasterGetDirectory (retry after playback stop)";
		case Vst::audioMasterUpdateDisplay: return "Host callback: audioMasterUpdateDisplay (retry after playback stop)";
		case Vst::audioMasterBeginEdit: return "Host callback: audioMasterBeginEdit (retry after playback stop)";
		case Vst::audioMasterEndEdit: return "Host callback: audioMasterEndEdit (retry after playback stop)";
		case Vst::audioMasterOpenFileSelector: return "Host callback: audioMasterOpenFileSelector (retry after playback stop)";
		case Vst::audioMasterCloseFileSelector: return "Host callback: audioMasterCloseFileSelector (retry after playback stop)";
		case Vst::audioMasterEditFile: return "Host callback: audioMasterEditFile (retry after playback stop)";
		case Vst::audioMasterGetChunkFile: return "Host callback: audioMasterGetChunkFile (retry after playback stop)";
		case Vst::audioMasterGetInputSpeakerArrangement: return "Host callback: audioMasterGetInputSpeakerArrangement (retry after playback stop)";
		default: return "Unknown host callback (retry after playback stop)";
		}
	}
};
OPENMPT_NAMESPACE_END
