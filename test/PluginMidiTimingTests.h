/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "../mptrack/plugins/VstEventQueue.h"
#include "../soundlib/plugins/PluginRenderer.h"
#include <thread>

OPENMPT_NAMESPACE_BEGIN
namespace Test
{

template <typename Verify>
void RunPluginMidiTimingTests(Verify verify)
{
	auto midi = [](int32 frame, std::byte note)
	{
		Vst::VstMidiEvent event{};
		event.type = Vst::kVstMidiType;
		event.byteSize = sizeof(event);
		event.deltaFrames = frame;
		event.midiData[0] = std::byte{0x90};
		event.midiData[1] = note;
		return event;
	};
	VstEventQueue queue;
	auto event = midi(3, std::byte{60});
	verify(queue.Enqueue(&event));
	verify(queue.Finalise(4, 9) == 0);
	queue.Clear();
	verify(queue.Finalise(7, 9) == 0);
	queue.Clear();
	verify(queue.Finalise(2, 9) == 1);
	verify(queue.events[0]->deltaFrames == 1);  // 9 + 3 - 4 - 7.
	verify(static_cast<const Vst::VstMidiEvent *>(queue.events[0])->midiData[1] == std::byte{60});
	queue.Clear();
	verify(queue.GetNumQueuedEvents() == 0);

	// Generated events receive only the incremental source-to-receiver delay.
	event = midi(2, std::byte{61});
	verify(queue.Enqueue(&event, false, uint64{5}));
	verify(queue.Finalise(4, 100) == 0);
	queue.Clear();
	verify(queue.Finalise(4, 100) == 1);
	verify(queue.events[0]->deltaFrames == 3);
	queue.Clear();

	// An exact boundary is delivered at frame zero of the following block.
	event = midi(0, std::byte{62});
	verify(queue.Enqueue(&event));
	verify(queue.Finalise(8, 8) == 0);
	queue.Clear();
	verify(queue.Finalise(3, 8) == 1);
	verify(queue.events[0]->deltaFrames == 0);
	queue.Clear();

	// Priority applies at equal times; a later note-off cannot precede an
	// earlier note-on just because it was inserted at the front of the queue.
	auto early = midi(1, std::byte{63});
	auto late = midi(5, std::byte{64});
	auto priority = midi(1, std::byte{65});
	verify(queue.Enqueue(&early));
	verify(queue.Enqueue(&late, true));
	verify(queue.Enqueue(&priority, true));
	verify(queue.Finalise(8, 0) == 3);
	verify(static_cast<const Vst::VstMidiEvent *>(queue.events[0])->midiData[1] == std::byte{65});
	verify(static_cast<const Vst::VstMidiEvent *>(queue.events[1])->midiData[1] == std::byte{63});
	verify(static_cast<const Vst::VstMidiEvent *>(queue.events[2])->midiData[1] == std::byte{64});

	// Producers can enqueue priority events while published event pointers
	// are being read; Clear must remove only the published batch.
	auto *published = queue.events[0];
	std::thread producer([&]() { queue.Enqueue(&early, true); });
	producer.join();
	verify(queue.events[0] == published);
	verify(static_cast<const Vst::VstMidiEvent *>(published)->midiData[1] == std::byte{65});
	queue.Clear();
	verify(queue.GetNumQueuedEvents() == 1);
	verify(queue.Finalise() == 1);
	queue.Clear();

	// Retained old-timeline events disappear on seek, while fresh tracker
	// events queued before the new graph's first block are preserved.
	verify(queue.Enqueue(&early));
	verify(queue.Finalise(4, 100) == 0);
	queue.Clear();
	verify(queue.Enqueue(&late));
	queue.ResetScheduled();
	verify(queue.GetNumQueuedEvents() == 1);
	verify(queue.Finalise(8, 0) == 1);
	verify(queue.events[0]->deltaFrames == 5);
	queue.Clear();

	// Uncompensated / panic dispatch flushes immediately with original offsets.
	verify(queue.Enqueue(&late));
	verify(queue.Finalise() == 1);
	verify(queue.events[0]->deltaFrames == 5);
	queue.ClearAll();
	verify(queue.GetNumQueuedEvents() == 0);

	// SysEx payloads remain owned across delayed blocks and publication.
	std::array<std::byte, 3> bytes{{std::byte{0xF0}, std::byte{7}, std::byte{0xF7}}};
	Vst::VstMidiSysexEvent sysex{};
	sysex.type = Vst::kVstSysExType;
	sysex.byteSize = sizeof(sysex);
	sysex.dumpBytes = static_cast<int32>(bytes.size());
	sysex.sysexDump = bytes.data();
	verify(queue.Enqueue(&sysex));
	bytes[1] = std::byte{9};
	verify(queue.Finalise(4, 5) == 0);
	queue.Clear();
	verify(queue.Finalise(4, 5) == 1);
	const auto *copy = static_cast<Vst::VstMidiSysexEvent *>(queue.events[0]);
	verify(static_cast<const std::byte *>(copy->sysexDump)[1] == std::byte{7});
	verify(copy->deltaFrames == 1);
	queue.Clear();
	sysex.dumpBytes = -1;
	verify(!queue.Enqueue(&sysex));

	// More than one published batch: earliest deadlines win even if priority
	// insertion placed later events first. Overflow survives for the next block.
	for(std::size_t index = 0; index < VstEventQueue::MAX_EVENTS + 1; index++)
	{
		event = midi(static_cast<int32>(index), std::byte{66});
		verify(queue.Enqueue(&event, true, uint64{0}));
	}
	verify(queue.Finalise(1000, 0) == static_cast<int32>(VstEventQueue::MAX_EVENTS));
	verify(queue.events[0]->deltaFrames == 0);
	verify(queue.events[VstEventQueue::MAX_EVENTS - 1]->deltaFrames == static_cast<int32>(VstEventQueue::MAX_EVENTS - 1));
	queue.Clear();
	verify(queue.GetNumQueuedEvents() == 1);
	verify(queue.Finalise(8, 0) == 1);
	verify(queue.events[0]->deltaFrames == 0);
	queue.Clear();

	// Render a delayed audio branch plus tracker and generated MIDI into an
	// instrument. All three impulses must reach the final output at frame 14.
	using Renderer = PluginRenderer<2, 32>;
	Renderer::Configuration configuration;
	configuration.slots[0].active = configuration.slots[1].active = true;
	configuration.slots[0].output = 1;
	configuration.latencies[0] = 9;
	configuration.latencies[1] = 3;
	Renderer renderer(configuration);
	PluginStereoDelay sourceDelay, instrumentDelay;
	sourceDelay.Prepare(9);
	instrumentDelay.Prepare(3);
	std::array<float, 32> zero{}, inputL{}, inputR{}, resultL{}, resultR{};
	event = midi(2, std::byte{68});
	verify(queue.Enqueue(&event));  // Tracker note queued before graph rendering.
	std::size_t globalFrame = 0;
	for(auto frames : {5u, 3u, 7u, 17u})
	{
		inputL.fill(0);
		if(globalFrame == 0) inputL[2] = 1;
		renderer.Capture(2, inputL.data(), inputL.data(), frames);
		renderer.Capture(3, zero.data(), zero.data(), frames);
		renderer.Capture(Renderer::Routing::MasterSamples, zero.data(), zero.data(), frames);
		renderer.RenderNode(0, inputL.data(), inputR.data(), frames,
			[&](float *outL, float *outR, PluginStereoDelay &)
			{
				if(globalFrame == 0)
				{
					const auto &plan = renderer.GetProcessing();
					verify(queue.Enqueue(&event, false, plan.nodes[1].inputLatency - plan.nodes[0].inputLatency));
				}
				sourceDelay.Process(inputL.data(), inputR.data(), outL, outR, frames);
			});
		renderer.RenderNode(1, inputL.data(), inputR.data(), frames,
			[&](float *outL, float *outR, PluginStereoDelay &)
			{
				queue.Finalise(frames, renderer.GetProcessing().nodes[1].inputLatency);
				for(int32 index = 0; index < queue.numEvents; index++)
				{
					const auto offset = static_cast<std::size_t>(queue.events[index]->deltaFrames);
					inputL[offset] += 1;
					inputR[offset] += 1;
				}
				queue.Clear();
				instrumentDelay.Process(inputL.data(), inputR.data(), outL, outR, frames);
			});
		renderer.Finish(resultL.data(), resultR.data(), frames);
		for(std::size_t frame = 0; frame < frames; frame++)
		{
			verify(resultL[frame] == (globalFrame + frame == 14 ? 3.0f : 0.0f));
			verify(resultR[frame] == resultL[frame]);
		}
		globalFrame += frames;
	}

	// Sweep variable delays and block sizes against an absolute-time oracle.
	for(uint64 delay = 0; delay < 80; delay++)
	{
		for(int32 offset = 0; offset < 15; offset++)
		{
			event = midi(offset, std::byte{67});
			verify(queue.Enqueue(&event));
			uint64 blockStart = 0;
			bool delivered = false;
			for(uint32 block = 1; block <= 32; block++)
			{
				const uint32 frames = 1 + block % 11;
				const auto count = queue.Finalise(frames, delay);
				if(count)
				{
					verify(count == 1);
					verify(blockStart + static_cast<uint64>(queue.events[0]->deltaFrames) == delay + static_cast<uint64>(offset));
					verify(queue.events[0]->deltaFrames >= 0 && queue.events[0]->deltaFrames < static_cast<int32>(frames));
					delivered = true;
					queue.Clear();
					break;
				}
				queue.Clear();
				blockStart += frames;
			}
			verify(delivered);
		}
	}
}

} // namespace Test
OPENMPT_NAMESPACE_END
