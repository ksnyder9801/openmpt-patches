/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "PluginRouting.h"
#include <algorithm>
#include <cstdint>
#include <limits>

OPENMPT_NAMESPACE_BEGIN

// Timing and conservative buffer-safe batches derived from a routing snapshot.
// This does not dispatch plugins: workers must also satisfy the host callback
// locking contract before these batches can be used in the audio renderer.
template <std::size_t SlotCount>
struct PluginProcessingPlan
{
	using Routing = PluginRoutingPlan<SlotCount>;
	using Samples = std::uint64_t;
	using Dependencies = std::bitset<SlotCount>;

	struct Node
	{
		Samples inputLatency = 0;
		Samples outputLatency = 0;
		Samples dryLatency = 0;
		Dependencies dependencies;
		// Zero means inactive; nodes in the same positive batch may process
		// concurrently with respect to audio buffers and forward control routing.
		std::size_t batch = 0;
	};

	std::array<Node, SlotCount> nodes{};
	Samples outputLatency = 0;
	std::size_t batchCount = 0;
	bool serialControlRouting = false;

	Samples SourceLatency(std::size_t source) const
	{
		return source < SlotCount ? nodes[source].outputLatency : 0;
	}

	Samples AudioDelay(std::size_t node, std::size_t source) const
	{
		return nodes[node].inputLatency - SourceLatency(source);
	}

	Samples DestinationDelay(std::size_t node, std::size_t source) const
	{
		return nodes[node].outputLatency - SourceLatency(source);
	}

	Samples FinalDelay(std::size_t source) const
	{
		return outputLatency - SourceLatency(source);
	}

	static PluginProcessingPlan Build(const Routing &routing,
		const std::array<Samples, SlotCount> &latencies,
		const std::array<std::size_t, SlotCount> &controlOutputs, bool privateOutputs = false)
	{
		PluginProcessingPlan plan;
		std::array<std::size_t, SlotCount + 1> lastBufferAccess{};
		lastBufferAccess.fill(SlotCount);
		std::size_t previous = SlotCount;

		// Audio ignores backwards destinations, but MIDI callbacks do not. Keep
		// legacy slot order for such layouts rather than inventing a cyclic
		// within-block dependency or changing their next-block event semantics.
		for(std::size_t slot = 0; slot < SlotCount; slot++)
		{
			const auto target = controlOutputs[slot];
			if(routing.nodes[slot].active && target < SlotCount && target <= slot && routing.nodes[target].active)
				plan.serialControlRouting = true;
		}

		for(std::size_t slot = 0; slot < SlotCount; slot++)
		{
			const auto &route = routing.nodes[slot];
			if(!route.active)
				continue;
			auto &node = plan.nodes[slot];
			Samples destinationLatency = 0;
			for(std::size_t source = 0; source <= Routing::MasterSamples; source++)
			{
				if(route.audioInputs.test(source))
					node.inputLatency = std::max(node.inputLatency, plan.SourceLatency(source));
				if(route.destinationInputs.test(source))
					destinationLatency = std::max(destinationLatency, plan.SourceLatency(source));
				if(source < slot && (route.audioInputs.test(source) || route.destinationInputs.test(source)))
					node.dependencies.set(source);
			}
			node.dryLatency = latencies[slot];
			// Destination-reading mix modes combine their wet output with an
			// existing destination. Align that merge at the output timeline.
			if(destinationLatency > node.dryLatency)
				node.inputLatency = std::max(node.inputLatency, destinationLatency - node.dryLatency);
			const auto maximum = std::numeric_limits<Samples>::max();
			node.outputLatency = node.dryLatency > maximum - node.inputLatency
				? maximum : node.inputLatency + node.dryLatency;

			// The current Process() interface accumulates directly into shared
			// destinations. Serialize conflicting accesses until private outputs
			// and ordered reductions replace this interface. Include the input
			// buffer because plugins can modify it (e.g. stereo-to-mono folding).
			auto access = [&](std::size_t buffer)
			{
				if(buffer > SlotCount)
					return;
				const auto dependency = lastBufferAccess[buffer];
				if(dependency < slot)
					node.dependencies.set(dependency);
				lastBufferAccess[buffer] = slot;
			};
			access(slot);
			if(!privateOutputs)
			{
				access(route.outputBuffer);
				access(route.masterInputBuffer);
			}
			// Reserve the receiver as well: event queues and parameter updates
			// from multiple producers must not race each other or the receiver.
			if(controlOutputs[slot] < SlotCount && routing.nodes[controlOutputs[slot]].active)
				access(controlOutputs[slot]);
			if(plan.serialControlRouting && previous < SlotCount)
				node.dependencies.set(previous);
			node.batch = 1;
			for(std::size_t dependency = 0; dependency < slot; dependency++)
			{
				if(node.dependencies.test(dependency))
					node.batch = std::max(node.batch, plan.nodes[dependency].batch + 1);
			}
			plan.batchCount = std::max(plan.batchCount, node.batch);
			previous = slot;
		}
		for(std::size_t source = 0; source <= Routing::MasterSamples; source++)
		{
			if(routing.finalSources.test(source))
				plan.outputLatency = std::max(plan.outputLatency, plan.SourceLatency(source));
		}
		return plan;
	}
};

OPENMPT_NAMESPACE_END
