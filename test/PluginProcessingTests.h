/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "../soundlib/plugins/PluginProcessing.h"
#include "../soundlib/plugins/PluginDelay.h"
#include <cstdint>

OPENMPT_NAMESPACE_BEGIN
namespace Test
{

template <typename Verify>
void RunPluginProcessingTests(Verify verify)
{
	using Routing = PluginRoutingPlan<250>;
	using Processing = PluginProcessingPlan<250>;
	std::array<Routing::Slot, 250> slots{};
	std::array<Processing::Samples, 250> latencies{};
	std::array<std::size_t, 250> controls{};
	controls.fill(250);
	for(auto slot : {0u, 1u, 99u, 100u, 199u})
		slots[slot].active = true;
	slots[1].output = 100;
	slots[99].masterEffect = true;
	slots[199].masterEffect = true;
	latencies[99] = 64;
	latencies[100] = 128;
	latencies[199] = 16;
	auto routing = Routing::Build(slots);
	auto processing = Processing::Build(routing, latencies, controls);
	verify(processing.nodes[99].inputLatency == 0);
	verify(processing.nodes[99].outputLatency == 64);
	verify(processing.nodes[100].outputLatency == 128);
	verify(processing.nodes[199].inputLatency == 128);
	verify(processing.nodes[199].outputLatency == 144);
	verify(processing.AudioDelay(199, 99) == 64);
	verify(processing.AudioDelay(199, 100) == 0);
	verify(processing.AudioDelay(199, 250 + 199) == 128);
	verify(processing.nodes[199].dryLatency == 16);
	verify(processing.outputLatency == 144);
	verify(processing.FinalDelay(199) == 0);

	// Direct sample inputs must align with routed upstream plugin output.
	latencies[1] = 32;
	processing = Processing::Build(routing, latencies, controls);
	verify(processing.nodes[100].inputLatency == 32);
	verify(processing.AudioDelay(100, 250 + 100) == 32);
	verify(processing.outputLatency == 176);

	// Simulate bypass and a reported latency change, rebuilding the snapshot.
	latencies[100] = 0;
	processing = Processing::Build(routing, latencies, controls);
	verify(processing.nodes[199].inputLatency == 64);
	verify(processing.AudioDelay(199, 100) == 32);
	latencies[99] = 512;
	processing = Processing::Build(routing, latencies, controls);
	verify(processing.nodes[199].inputLatency == 512);
	verify(processing.outputLatency == 528);

	// Destination-reading mix modes merge on the plugin's output timeline.
	slots = {};
	latencies = {};
	slots[0].active = slots[1].active = true;
	slots[1].readsDestination = true;
	latencies[0] = 100;
	latencies[1] = 20;
	routing = Routing::Build(slots);
	processing = Processing::Build(routing, latencies, controls);
	verify(processing.nodes[1].inputLatency == 80);
	verify(processing.nodes[1].outputLatency == 100);
	verify(processing.DestinationDelay(1, 0) == 0);
	verify(processing.DestinationDelay(1, Routing::MasterSamples) == 100);
	verify(routing.finalSources.count() == 1 && routing.finalSources.test(1));
	verify(processing.nodes[1].dependencies.test(0));

	// Independent branches use different input/destination buffers.
	using SmallRouting = PluginRoutingPlan<6>;
	using SmallProcessing = PluginProcessingPlan<6>;
	std::array<SmallRouting::Slot, 6> branches{};
	std::array<SmallProcessing::Samples, 6> smallLatencies{};
	std::array<std::size_t, 6> smallControls{};
	smallControls.fill(6);
	for(auto &slot : branches)
		slot.active = true;
	branches[0].output = 2;
	branches[1].output = 3;
	branches[2].output = 4;
	branches[3].output = 5;
	auto branchPlan = SmallProcessing::Build(SmallRouting::Build(branches), smallLatencies, smallControls);
	verify(branchPlan.nodes[0].batch == branchPlan.nodes[1].batch);
	verify(branchPlan.nodes[2].batch == branchPlan.nodes[3].batch);
	verify(branchPlan.nodes[2].batch > branchPlan.nodes[0].batch);
	// Current shared master writes retain their original order.
	verify(branchPlan.nodes[5].batch > branchPlan.nodes[4].batch);
	smallControls[0] = 3;
	branchPlan = SmallProcessing::Build(SmallRouting::Build(branches), smallLatencies, smallControls);
	verify(branchPlan.nodes[1].dependencies.test(0));
	verify(branchPlan.nodes[3].dependencies.test(1));
	// Backwards control routing keeps every active plugin in legacy slot order.
	smallControls[3] = 0;
	branchPlan = SmallProcessing::Build(SmallRouting::Build(branches), smallLatencies, smallControls);
	verify(branchPlan.serialControlRouting);
	for(std::size_t slot = 0; slot < 6; slot++)
		verify(branchPlan.nodes[slot].batch == slot + 1);

	// Delays preserve stereo samples across arbitrary block boundaries.
	for(std::size_t delaySamples = 0; delaySamples < 40; delaySamples++)
	{
		PluginStereoDelay delay;
		delay.Prepare(delaySamples);
		std::array<float, 100> left{}, right{}, outL{}, outR{};
		for(std::size_t frame = 0; frame < left.size(); frame++)
		{
			left[frame] = static_cast<float>(frame + 1);
			right[frame] = -left[frame];
		}
		std::size_t offset = 0;
		for(auto count : {1u, 7u, 3u, 29u, 60u})
		{
			delay.Process(left.data() + offset, right.data() + offset, outL.data() + offset, outR.data() + offset, count);
			offset += count;
		}
		for(std::size_t frame = 0; frame < left.size(); frame++)
		{
			verify(outL[frame] == (frame < delaySamples ? 0.0f : left[frame - delaySamples]));
			verify(outR[frame] == -outL[frame]);
		}
		// Preparing an unchanged delay retains history; reset clears it.
		delay.Prepare(delaySamples);
		float inputL = 101, inputR = -101, outputL = 0, outputR = 0;
		delay.Process(&inputL, &inputR, &outputL, &outputR, 1);
		verify(outputL == static_cast<float>(101 - delaySamples));
		delay.Reset();
		delay.Process(left.data(), right.data(), left.data(), right.data(), left.size());
		for(std::size_t frame = 0; frame < delaySamples; frame++)
			verify(left[frame] == 0 && right[frame] == 0);
		verify(delay.GetDelay() == delaySamples);
	}

	// Two branches with different intrinsic latency produce aligned impulses
	// after compensation. Include the host's dry path and final direct samples.
	PluginStereoDelay intrinsic, shorterBranch, dryPath, directSamples;
	intrinsic.Prepare(9);
	shorterBranch.Prepare(9);
	dryPath.Prepare(9);
	directSamples.Prepare(9);
	std::array<float, 24> impulse{}, wet{}, shortOut{}, dry{}, direct{};
	impulse[0] = 1;
	intrinsic.Process(impulse.data(), impulse.data(), wet.data(), wet.data(), impulse.size());
	shorterBranch.Process(impulse.data(), impulse.data(), shortOut.data(), shortOut.data(), impulse.size());
	dryPath.Process(impulse.data(), impulse.data(), dry.data(), dry.data(), impulse.size());
	directSamples.Process(impulse.data(), impulse.data(), direct.data(), direct.data(), impulse.size());
	for(std::size_t frame = 0; frame < impulse.size(); frame++)
		verify(wet[frame] + shortOut[frame] + dry[frame] + direct[frame] == (frame == 9 ? 4.0f : 0.0f));

	// Execute generated plans in reverse slot order within each batch. That
	// deliberately changes independent-node order; the output must still match
	// serial rendering exactly, and no buffers may overlap within a batch.
	using FuzzRouting = PluginRoutingPlan<12>;
	using FuzzProcessing = PluginProcessingPlan<12>;
	std::uint32_t random = 0x9781c30u;
	auto next = [&]() { random = random * 1664525u + 1013904223u; return random; };
	for(unsigned trial = 0; trial < 4000; trial++)
	{
		std::array<FuzzRouting::Slot, 12> layout{};
		std::array<FuzzProcessing::Samples, 12> times{};
		std::array<std::size_t, 12> events{};
		std::array<double, 13> serial{}, batched{};
		for(std::size_t slot = 0; slot < 12; slot++)
		{
			layout[slot].active = (next() % 5 != 0);
			layout[slot].masterEffect = (next() % 3 == 0);
			layout[slot].output = next() % 16;
			layout[slot].readsDestination = (next() % 4 == 0);
			times[slot] = next() % 100;
			events[slot] = layout[slot].output;
			serial[slot] = static_cast<double>(slot + 1);
		}
		serial[12] = 17;
		batched = serial;
		const auto route = FuzzRouting::Build(layout);
		const auto plan = FuzzProcessing::Build(route, times, events);
		auto process = [&](std::array<double, 13> &buffers, std::size_t slot)
		{
			const auto &node = route.nodes[slot];
			if(node.masterInputBuffer != FuzzRouting::NoBuffer)
			{
				buffers[slot] += buffers[node.masterInputBuffer];
				buffers[node.masterInputBuffer] = 0;
			}
			const double factor = layout[slot].readsDestination ? -0.5 : 1.0;
			buffers[node.outputBuffer] = buffers[node.outputBuffer] * factor + buffers[slot] * 0.75;
		};
		for(std::size_t slot = 0; slot < 12; slot++)
		{
			if(route.nodes[slot].active)
				process(serial, slot);
		}
		for(std::size_t batch = 1; batch <= plan.batchCount; batch++)
		{
			std::bitset<13> touched;
			for(std::size_t reverse = 12; reverse > 0; reverse--)
			{
				const auto slot = reverse - 1;
				if(plan.nodes[slot].batch != batch)
					continue;
				std::bitset<13> buffers;
				buffers.set(slot);
				buffers.set(route.nodes[slot].outputBuffer);
				if(route.nodes[slot].masterInputBuffer != FuzzRouting::NoBuffer)
					buffers.set(route.nodes[slot].masterInputBuffer);
				if(events[slot] < 12 && route.nodes[events[slot]].active)
					buffers.set(events[slot]);
				verify((touched & buffers).none());
				touched |= buffers;
				process(batched, slot);
				for(std::size_t dependency = 0; dependency < 12; dependency++)
				{
					if(plan.nodes[slot].dependencies.test(dependency))
						verify(plan.nodes[dependency].batch < batch);
				}
				for(std::size_t source = 0; source <= FuzzRouting::MasterSamples; source++)
				{
					if(route.nodes[slot].audioInputs.test(source))
						verify(plan.SourceLatency(source) + plan.AudioDelay(slot, source) == plan.nodes[slot].inputLatency);
					if(route.nodes[slot].destinationInputs.test(source))
						verify(plan.SourceLatency(source) + plan.DestinationDelay(slot, source) == plan.nodes[slot].outputLatency);
				}
			}
		}
		verify(serial == batched);
		for(std::size_t source = 0; source <= FuzzRouting::MasterSamples; source++)
		{
			if(route.finalSources.test(source))
				verify(plan.SourceLatency(source) + plan.FinalDelay(source) == plan.outputLatency);
		}
	}
}

} // namespace Test
OPENMPT_NAMESPACE_END
