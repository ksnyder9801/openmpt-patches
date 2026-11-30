/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "../soundlib/OutputPosition.h"
#include "../soundlib/plugins/PluginRenderer.h"

OPENMPT_NAMESPACE_BEGIN
namespace Test
{

template <typename Verify>
void RunOutputPositionTests(Verify verify)
{
	// Exercise metadata alongside real graph delays, with two serial master
	// effects. The independent reference is the undelayed source waveform.
	using Renderer = PluginRenderer<2, 32>;
	for(const unsigned latency : {0u, 1u, 7u, 32u, 33u, 257u, 2048u})
	for(const unsigned length : {1u, 7u, 31u, 32u, 33u, 151u, 701u})
	for(const unsigned blockMode : {0u, 1u, 2u})
	{
		Renderer::Configuration config;
		for(auto &slot : config.slots) slot.active = slot.masterEffect = true;
		config.latencies = {latency / 2, latency - latency / 2};
		Renderer renderer(config);
		verify(renderer.GetProcessing().outputLatency == latency);
		std::array<PluginStereoDelay, 2> intrinsic;
		for(unsigned slot = 0; slot < 2; ++slot)
			intrinsic[slot].Prepare(static_cast<std::size_t>(config.latencies[slot]));
		OutputPositionQueue<unsigned> positions;
		std::vector<float> exported;
		std::vector<std::uint64_t> cues;
		std::uint64_t source = 0, raw = 0, calls = 0, audibleEnd = 0;
		unsigned audiblePosition = 0, lastCue = ~0u;
		while(source < length || positions.PendingFrames())
		{
			const bool draining = source == length;
			unsigned frames = blockMode == 0 ? 32 : blockMode == 1 ? 1 : std::array<unsigned, 5>{1, 7, 3, 17, 32}[calls % 5];
			if(draining)
				frames = static_cast<unsigned>(std::min<std::uint64_t>(frames, positions.PendingFrames()));
			else
				frames = std::min({frames, length - static_cast<unsigned>(source), 7u - static_cast<unsigned>(source % 7)});
			std::array<float, 32> left{}, right{}, zero{}, inputL{}, inputR{};
			for(unsigned i = 0; i < frames && !draining; ++i)
				left[i] = right[i] = static_cast<float>(1 + (source + i) % 53);
			renderer.Capture(Renderer::Routing::MasterSamples, left.data(), right.data(), frames);
			for(unsigned slot = 0; slot < 2; ++slot)
			{
				renderer.Capture(2 + slot, zero.data(), zero.data(), frames);
				renderer.RenderNode(slot, inputL.data(), inputR.data(), frames,
					[&](float *outL, float *outR, PluginStereoDelay &)
					{
						std::array<float, 32> wetL{}, wetR{};
						intrinsic[slot].Process(inputL.data(), inputR.data(), wetL.data(), wetR.data(), frames);
						for(unsigned i = 0; i < frames; ++i)
						{
							outL[i] += wetL[i];
							outR[i] += wetR[i];
						}
					});
			}
			renderer.Finish(left.data(), right.data(), frames);
			if(!draining)
			{
				positions.Push(frames, latency, static_cast<unsigned>((source / 7) % 3));
				source += frames;
			}
			positions.Advance(frames, [&](auto offset, auto count, auto sourceFrame, unsigned position)
			{
				verify(sourceFrame == exported.size());
				verify(position == (sourceFrame / 7) % 3);
				if(position != lastCue)
				{
					cues.push_back(exported.size());
					lastCue = position;
				}
				for(std::uint64_t i = 0; i < count; ++i)
				{
					verify(left[static_cast<std::size_t>(offset + i)] == static_cast<float>(1 + (sourceFrame + i) % 53));
					exported.push_back(left[static_cast<std::size_t>(offset + i)]);
				}
				audibleEnd = sourceFrame + count;
				audiblePosition = position;
			});
			raw += frames;
			++calls;
			if(raw > latency)
			{
				verify(audibleEnd == std::min<std::uint64_t>(length, raw - latency));
				verify(audiblePosition == ((audibleEnd - 1) / 7) % 3);
			} else
			{
				verify(exported.empty());
			}
		}
		verify(raw == length + latency);
		verify(exported.size() == length);
		verify(cues.size() == (length + 6) / 7);
		for(std::size_t i = 0; i < cues.size(); ++i) verify(cues[i] == i * 7);
	}

	// A seek or graph reconfiguration discards the old traversal, even when
	// its metadata would otherwise emerge after the replacement traversal.
	OutputPositionQueue<unsigned> positions;
	positions.Push(10, 1000, 42);
	positions.Advance(10, [&](auto, auto, auto, auto) { verify(false); });
	positions.Reset();
	positions.Push(3, 2, 7);
	unsigned received = 0;
	positions.Advance(5, [&](auto offset, auto count, auto source, auto position)
	{
		verify(offset == 2 && count == 3 && source == 0 && position == 7);
		++received;
	});
	verify(received == 1 && positions.PendingFrames() == 0);
}

} // namespace Test
OPENMPT_NAMESPACE_END
