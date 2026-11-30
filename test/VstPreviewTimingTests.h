/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "../mptrack/plugins/VstEventQueue.h"

OPENMPT_NAMESPACE_BEGIN
namespace Test
{

template <typename Verify>
void RunVstPreviewTimingTests(Verify verify)
{
	auto event = [](std::byte status, int note)
	{
		Vst::VstMidiEvent midi{};
		midi.type = Vst::kVstMidiType;
		midi.byteSize = sizeof(midi);
		midi.midiData = {status, static_cast<std::byte>(note), std::byte{100}, std::byte{0}};
		return midi;
	};
	auto note = [](const Vst::VstEvent *ev)
	{
		return std::to_integer<int>(static_cast<const Vst::VstMidiEvent *>(ev)->midiData[1]);
	};
	const auto on = event(std::byte{0x90}, 60);
	const auto off = event(std::byte{0x80}, 60);
	const PluginMidiTime press{std::chrono::milliseconds(100)};
	const auto release = press + std::chrono::milliseconds(80);

	for(bool flush : {false, true})
	{
		VstEventQueue queue;
		verify(queue.EnqueueMidi(on));
		verify(queue.EnqueueMidi(event(std::byte{0x80}, 61)));
		verify(queue.EnqueueMidi(event(std::byte{0x80}, 62)));
		const auto count = flush ? queue.Finalise() : queue.Finalise(64, 48000);
		verify(count == 3);
		if(count == 3)
			verify(note(queue.events[0]) == 61 && note(queue.events[1]) == 62 && note(queue.events[2]) == 60);
	}

	for(uint32 sampleRate : {44100u, 48000u, 96000u})
	{
		VstEventQueue queue;
		verify(queue.EnqueueMidi(on, true, press));
		verify(queue.EnqueueMidi(off, true, release));
		const auto count = queue.Finalise(17, sampleRate);
		verify(count == 1);
		if(count == 1)
			verify(static_cast<const Vst::VstMidiEvent *>(queue.events[0])->midiData[0] == std::byte{0x90} && queue.events[0]->deltaFrames == 0);

		// New input is immediate even while an earlier release is still pending.
		verify(queue.EnqueueMidi(event(std::byte{0x90}, 63), true, release));
		const auto next = queue.Finalise(31, sampleRate);
		verify(next == 1);
		if(next == 1)
			verify(note(queue.events[0]) == 63 && queue.events[0]->deltaFrames == 0);

		uint32 frame = 48;
		const uint32 target = sampleRate * 80 / 1000;
		while(frame < target)
		{
			const uint32 block = std::min(target - frame, 93u);
			verify(queue.Finalise(block, sampleRate) == 0);
			frame += block;
		}
		const auto last = queue.Finalise(64, sampleRate);
		verify(last == 1);
		if(last == 1)
			verify(static_cast<const Vst::VstMidiEvent *>(queue.events[0])->midiData[0] == std::byte{0x80} && queue.events[0]->deltaFrames == 0);
		verify(queue.GetNumQueuedEvents() == 0);
	}
}

}
OPENMPT_NAMESPACE_END
