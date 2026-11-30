/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "../soundlib/plugins/PluginRouting.h"
#include <cstdint>

OPENMPT_NAMESPACE_BEGIN
namespace Test
{

// Shared with the standalone routing test runner; no plugin DLLs are needed.
template <typename Verify>
void RunPluginRoutingTests(Verify verify)
{
	using Plan = PluginRoutingPlan<250>;
	std::array<Plan::Slot, 250> slots{};
	for(auto slot : {0u, 1u, 99u, 100u, 199u})
		slots[slot].active = true;
	slots[1].output = 100;  // Drums bypass LFOTool (UI slots are one-based).
	slots[99].masterEffect = true;
	slots[199].masterEffect = true;
	auto plan = Plan::Build(slots);
	verify(plan.nodes[99].audioInputs.test(0));
	verify(!plan.nodes[99].audioInputs.test(1));
	verify(plan.nodes[100].audioInputs.test(1));
	verify(plan.nodes[199].audioInputs.test(99));
	verify(plan.nodes[199].audioInputs.test(100));
	verify(!plan.nodes[199].audioInputs.test(0));
	verify(plan.nodes[99].audioInputs.test(Plan::MasterSamples));
	verify(plan.nodes[100].audioInputs.test(250 + 100));
	verify(plan.finalSources.count() == 1 && plan.finalSources.test(199));

	// Default output between a routed master and its destination joins the
	// redirected master buffer, rather than the physical master buffer.
	slots[99].output = 199;
	slots[100].masterEffect = false;
	slots[100].readsDestination = true;
	plan = Plan::Build(slots);
	verify(plan.nodes[100].outputBuffer == 199);
	verify(plan.nodes[100].destinationInputs.test(99));
	verify(!plan.nodes[199].audioInputs.test(99));
	verify(plan.nodes[199].audioInputs.test(100));
	verify(plan.nodes[199].masterInputBuffer == Plan::NoBuffer);
	verify(!plan.nodes[199].audioInputs.test(0));
	verify(plan.nodes[99].audioInputs.test(Plan::MasterSamples));
	verify(plan.nodes[100].audioInputs.test(250 + 100));
	verify(plan.finalSources.count() == 1 && plan.finalSources.test(199));

	// A master can hand the master stream to a later plugin's input buffer.
	slots[99].output = 100;
	slots[100].readsDestination = false;
	plan = Plan::Build(slots);
	verify(plan.nodes[99].outputBuffer == 100);
	verify(plan.nodes[100].outputBuffer == Plan::MasterBuffer);
	verify(plan.nodes[100].audioInputs.test(99));
	slots[100].masterEffect = true;
	plan = Plan::Build(slots);
	verify(plan.nodes[100].masterInputBuffer == Plan::NoBuffer);
	verify(plan.nodes[199].audioInputs.test(100));

	// Invalid, backwards, self and unavailable destinations fall back to master.
	for(auto destination : {0u, 1u, 98u, 249u, 255u, 1000u})
	{
		slots[1].output = destination;
		plan = Plan::Build(slots);
		verify(plan.nodes[1].outputBuffer == Plan::MasterBuffer);
	}
	slots = {};
	slots[99].masterEffect = true;  // Unloaded master effects do not consume audio.
	plan = Plan::Build(slots);
	verify(plan.finalSources.count() == 1 && plan.finalSources.test(Plan::MasterSamples));

	// Compare plan execution against the legacy pointer-routing algorithm on
	// deterministic generated layouts, including master chains and destination
	// reads. Scalar samples suffice here: routing operates equally on all frames.
	using SmallPlan = PluginRoutingPlan<12>;
	std::uint32_t random = 0x31a5907u;
	auto next = [&]() { random = random * 1664525u + 1013904223u; return random; };
	for(unsigned trial = 0; trial < 4000; trial++)
	{
		std::array<SmallPlan::Slot, 12> layout{};
		std::array<double, 13> legacy{}, explicitMix{};
		for(std::size_t slot = 0; slot < 12; slot++)
		{
			layout[slot].active = (next() % 5 != 0);
			layout[slot].masterEffect = (next() % 3 == 0);
			layout[slot].output = next() % 16;
			layout[slot].readsDestination = (next() % 4 == 0);
			legacy[slot] = static_cast<double>(slot + 1);
		}
		legacy[12] = 17;
		explicitMix = legacy;
		const auto derived = SmallPlan::Build(layout);
		std::size_t master = 12;
		for(std::size_t slot = 0; slot < 12; slot++)
		{
			if(!layout[slot].active)
				continue;
			const bool isMasterMix = master == slot;
			if(isMasterMix)
				master = 12;
			std::size_t output = master;
			const auto destination = layout[slot].output;
			if(destination > slot && destination < 12 && layout[destination].active)
				output = destination;
			if(layout[slot].masterEffect)
			{
				if(!isMasterMix)
				{
					legacy[slot] += legacy[master];
					legacy[master] = 0;
				}
				master = output;
			}
			const auto &node = derived.nodes[slot];
			if(node.masterInputBuffer != SmallPlan::NoBuffer)
			{
				explicitMix[slot] += explicitMix[node.masterInputBuffer];
				explicitMix[node.masterInputBuffer] = 0;
			}
			// Also exercise a destination-dependent operation like MiddleSubtract.
			const double factor = layout[slot].readsDestination ? -0.5 : 1.0;
			legacy[output] = legacy[output] * factor + legacy[slot] * 0.75;
			explicitMix[node.outputBuffer] = explicitMix[node.outputBuffer] * factor + explicitMix[slot] * 0.75;
			verify(legacy == explicitMix);
			verify(node.outputBuffer == output);
			// All plugin dependencies must precede the consumer.
			for(std::size_t dependency = slot; dependency < 12; dependency++)
				verify(!node.audioInputs.test(dependency) && !node.destinationInputs.test(dependency));
		}
		verify(derived.finalBuffer == master);
		verify(legacy[master] == explicitMix[derived.finalBuffer]);
	}
}

} // namespace Test
OPENMPT_NAMESPACE_END
