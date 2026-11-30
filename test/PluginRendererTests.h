/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "../soundlib/plugins/PluginRenderer.h"
#include <cmath>

OPENMPT_NAMESPACE_BEGIN
namespace Test
{

template <typename Verify>
void RunPluginRendererTests(Verify verify)
{
	using Renderer = PluginRenderer<6, 32>;
	Renderer::Configuration configuration;
	for(auto slot : {0u, 1u, 2u, 3u, 5u})
		configuration.slots[slot].active = true;
	configuration.slots[1].output = 3;
	configuration.slots[2].masterEffect = true;
	configuration.slots[5].masterEffect = true;
	configuration.latencies[2] = 4;
	configuration.latencies[3] = 9;
	configuration.latencies[5] = 3;
	configuration.sampleRate = 48000;
	Renderer renderer(configuration);
	verify(renderer.GetProcessing().outputLatency == 12);
	verify(renderer.Matches(configuration));
	auto changed = configuration;
	changed.sampleRate = 44100;
	verify(!renderer.Matches(changed));
	changed = configuration;
	changed.identities[0] = &configuration;
	verify(!renderer.Matches(changed));
	changed = configuration;
	changed.slots[1].output = 5;
	verify(!renderer.Matches(changed));
	std::array<PluginStereoDelay, 6> intrinsic;
	for(std::size_t slot = 0; slot < 6; slot++)
		intrinsic[slot].Prepare(static_cast<std::size_t>(configuration.latencies[slot]));
	std::array<std::array<float, 32>, 6> inputL{}, inputR{};
	std::array<float, 32> masterL{}, masterR{};
	std::size_t totalFrames = 0;
	for(auto frames : {1u, 7u, 3u, 21u, 32u, 32u})
	{
		for(auto &buffer : inputL) buffer.fill(0);
		for(auto &buffer : inputR) buffer.fill(0);
		masterL.fill(0);
		masterR.fill(0);
		if(totalFrames == 0)
		{
			inputL[0][0] = 1; inputR[0][0] = -1;
			inputL[1][0] = 2; inputR[1][0] = -2;
			masterL[0] = 3; masterR[0] = -3;
		}
		renderer.Capture(Renderer::Routing::MasterSamples, masterL.data(), masterR.data(), frames);
		for(std::size_t slot = 0; slot < 6; slot++)
			renderer.Capture(6 + slot, inputL[slot].data(), inputR[slot].data(), frames);
		for(std::size_t slot = 0; slot < 6; slot++)
		{
			if(!configuration.slots[slot].active)
				continue;
			renderer.RenderNode(slot, inputL[slot].data(), inputR[slot].data(), frames,
				[&](float *outL, float *outR, PluginStereoDelay &dryDelay)
				{
					std::array<float, 32> wetL{}, wetR{}, dryL{}, dryR{};
					intrinsic[slot].Process(inputL[slot].data(), inputR[slot].data(), wetL.data(), wetR.data(), frames);
					dryDelay.Process(inputL[slot].data(), inputR[slot].data(), dryL.data(), dryR.data(), frames);
					for(std::size_t frame = 0; frame < frames; frame++)
					{
						// LFOTool branch is attenuated to half with a 50% dry mix;
						// drums bypass it. Both dry and wet must land at frame 12.
						outL[frame] += slot == 2 ? 0.25f * (wetL[frame] + dryL[frame]) : wetL[frame];
						outR[frame] += slot == 2 ? 0.25f * (wetR[frame] + dryR[frame]) : wetR[frame];
					}
				});
		}
		renderer.Finish(masterL.data(), masterR.data(), frames);
		for(std::size_t frame = 0; frame < frames; frame++)
		{
			verify(masterL[frame] == (totalFrames + frame == 12 ? 4.0f : 0.0f));
			verify(masterR[frame] == -masterL[frame]);
		}
		totalFrames += frames;
	}

	// Reset must clear buffered compensation audio, not only source scratch.
	Renderer resetRenderer(configuration);
	masterL.fill(0); masterR.fill(0);
	masterL[0] = masterR[0] = 1;
	resetRenderer.Capture(Renderer::Routing::MasterSamples, masterL.data(), masterR.data(), 1);
	for(std::size_t slot = 0; slot < 6; slot++)
	{
		inputL[slot].fill(0); inputR[slot].fill(0);
		resetRenderer.Capture(6 + slot, inputL[slot].data(), inputR[slot].data(), 1);
		if(configuration.slots[slot].active)
			resetRenderer.RenderNode(slot, inputL[slot].data(), inputR[slot].data(), 1,
				[&](float *outL, float *outR, PluginStereoDelay &delay)
				{ delay.Process(inputL[slot].data(), inputR[slot].data(), outL, outR, 1); });
	}
	resetRenderer.Finish(masterL.data(), masterR.data(), 1);
	resetRenderer.Reset();
	masterL.fill(0); masterR.fill(0);
	resetRenderer.Capture(Renderer::Routing::MasterSamples, masterL.data(), masterR.data(), 32);
	for(std::size_t slot = 0; slot < 6; slot++)
	{
		inputL[slot].fill(0); inputR[slot].fill(0);
		resetRenderer.Capture(6 + slot, inputL[slot].data(), inputR[slot].data(), 32);
	}
	for(std::size_t slot = 0; slot < 6; slot++)
	{
		if(configuration.slots[slot].active)
			resetRenderer.RenderNode(slot, inputL[slot].data(), inputR[slot].data(), 32,
				[&](float *outL, float *outR, PluginStereoDelay &delay)
				{ delay.Process(inputL[slot].data(), inputR[slot].data(), outL, outR, 32); });
	}
	resetRenderer.Finish(masterL.data(), masterR.data(), 32);
	for(auto sample : masterL) verify(sample == 0);
	for(auto sample : masterR) verify(sample == 0);

	// A malicious latency report must fail before attempting a huge allocation.
	changed.latencies[2] = std::numeric_limits<Renderer::Processing::Samples>::max();
	bool rejected = false;
	try { Renderer unreasonable(changed); }
	catch(const std::length_error &) { rejected = true; }
	verify(rejected);

	// Check graph rendering against the physical-buffer renderer with all seven
	// mix modes, routed masters, bypass and plugins that fold input to mono.
	std::uint32_t random = 0x5162703u;
	auto next = [&]() { random = random * 1664525u + 1013904223u; return random; };
	for(unsigned trial = 0; trial < 2000; trial++)
	{
		Renderer::Configuration layout;
		std::array<unsigned, 6> modes{};
		std::array<bool, 6> bypass{};
		std::array<std::array<float, 32>, 7> legacyL{}, legacyR{};
		for(std::size_t slot = 0; slot < 6; slot++)
		{
			layout.slots[slot].active = (next() % 5 != 0);
			layout.slots[slot].masterEffect = (next() % 3 == 0);
			layout.slots[slot].output = next() % 9;
			modes[slot] = next() % 7;
			bypass[slot] = next() % 5 == 0;
			layout.slots[slot].readsDestination = modes[slot] == 4 && !bypass[slot];
		}
		for(std::size_t buffer = 0; buffer < 7; buffer++)
		{
			for(std::size_t frame = 0; frame < 8; frame++)
			{
				legacyL[buffer][frame] = static_cast<float>(next() % 17) * 0.25f;
				legacyR[buffer][frame] = static_cast<float>(next() % 13) * -0.25f;
			}
		}
		Renderer graph(layout);
		graph.Capture(Renderer::Routing::MasterSamples, legacyL[6].data(), legacyR[6].data(), 8);
		for(std::size_t slot = 0; slot < 6; slot++)
			graph.Capture(6 + slot, legacyL[slot].data(), legacyR[slot].data(), 8);
		auto mix = [&](std::size_t slot, float *inL, float *inR, float *outL, float *outR)
		{
			for(std::size_t frame = 0; frame < 8; frame++)
			{
				if(bypass[slot]) { outL[frame] += inL[frame]; outR[frame] += inR[frame]; continue; }
				if(slot % 2 == 0) inL[frame] = (inL[frame] + inR[frame]) * 0.5f;
				const auto left = inL[frame], right = inR[frame];
				const auto wetL = left * 0.5f, wetR = right * 0.5f;
				switch(modes[slot])
				{
				case 0: outL[frame] += wetL * 0.75f + left * 0.25f; outR[frame] += wetR * 0.75f + right * 0.25f; break;
				case 1: outL[frame] += left - wetL * 0.75f; outR[frame] += right - wetR * 0.75f; break;
				case 2: outL[frame] += wetL - left * 0.25f; outR[frame] += wetR - right * 0.25f; break;
				case 3: outL[frame] -= wetL - left * 0.75f; outR[frame] -= wetR - right * 0.75f; break;
				case 4:
				{
					const float middle = (outL[frame] + left + outR[frame] + right) * 0.5f;
					outL[frame] -= middle - wetL * 0.75f + middle - left;
					outR[frame] -= middle - wetR * 0.75f + middle - right;
					break;
				}
				case 5: outL[frame] += 0.75f * (wetL - left) + 0.25f * (right - wetR); outR[frame] += 0.25f * (wetL - left) + 0.75f * (right - wetR); break;
				case 6: outL[frame] += wetL * 0.75f + left; outR[frame] += wetR * 0.75f + right; break;
				}
			}
		};
		std::size_t master = 6;
		for(std::size_t slot = 0; slot < 6; slot++)
		{
			if(!layout.slots[slot].active) continue;
			const bool masterAlias = master == slot;
			if(masterAlias) master = 6;
			auto output = master;
			const auto target = layout.slots[slot].output;
			if(target > slot && target < 6 && layout.slots[target].active) output = target;
			if(layout.slots[slot].masterEffect)
			{
				if(!masterAlias)
				{
					for(std::size_t frame = 0; frame < 8; frame++)
					{
						legacyL[slot][frame] += legacyL[master][frame]; legacyL[master][frame] = 0;
						legacyR[slot][frame] += legacyR[master][frame]; legacyR[master][frame] = 0;
					}
				}
				master = output;
			}
			mix(slot, legacyL[slot].data(), legacyR[slot].data(), legacyL[output].data(), legacyR[output].data());
			graph.RenderNode(slot, inputL[slot].data(), inputR[slot].data(), 8,
				[&](float *outL, float *outR, PluginStereoDelay &) { mix(slot, inputL[slot].data(), inputR[slot].data(), outL, outR); });
		}
		graph.Finish(masterL.data(), masterR.data(), 8);
		for(std::size_t frame = 0; frame < 8; frame++)
		{
			verify(std::abs(masterL[frame] - legacyL[master][frame]) < 0.0001f);
			verify(std::abs(masterR[frame] - legacyR[master][frame]) < 0.0001f);
		}
	}
}

} // namespace Test
OPENMPT_NAMESPACE_END
