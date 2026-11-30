/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "openmpt/all/BuildSettings.hpp"

#include <array>
#include <bitset>
#include <cstddef>

OPENMPT_NAMESPACE_BEGIN

// A snapshot of ProcessPlugins' slot-ordered buffer routing. Buffer SlotCount
// is the physical master buffer; a master effect can temporarily make a later
// plugin's input buffer the current master instead. Keep physical buffer IDs
// separate from logical sources so these implicit merges become explicit.
// Sources describe potential audio contributions, including silent sample inputs.
// This is not yet a worker schedule: silence skipping, MIDI/control dependencies,
// and safe reduction of shared output buffers must be handled by the renderer.
template <std::size_t SlotCount>
struct PluginRoutingPlan
{
	static constexpr std::size_t MasterBuffer = SlotCount;
	static constexpr std::size_t NoBuffer = SlotCount + 1;
	static constexpr std::size_t MasterSamples = SlotCount * 2;
	// [0, SlotCount): plugin outputs; [SlotCount, 2 * SlotCount):
	// direct sample inputs to plugins; MasterSamples: direct master samples.
	using Sources = std::bitset<SlotCount * 2 + 1>;

	struct Slot
	{
		// Active means the plugin passes ProcessPlugins' pointer/buffer checks.
		// Bypass and auto-suspend do not remove its routing from the plan;
		// a renderer may skip a silent non-master node at processing time.
		bool active = false;
		bool masterEffect = false;
		std::size_t output = MasterBuffer;
		// MiddleSubtract reads previously accumulated destination audio.
		bool readsDestination = false;
	};

	struct Node
	{
		bool active = false;
		std::size_t outputBuffer = NoBuffer;
		std::size_t masterInputBuffer = NoBuffer;
		Sources audioInputs;
		Sources destinationInputs;
	};

	std::array<Node, SlotCount> nodes{};
	std::size_t finalBuffer = MasterBuffer;
	Sources finalSources;

	static PluginRoutingPlan Build(const std::array<Slot, SlotCount> &slots)
	{
		PluginRoutingPlan plan;
		std::array<Sources, SlotCount + 1> buffers{};
		for(std::size_t slot = 0; slot < SlotCount; slot++)
			buffers[slot].set(SlotCount + slot);
		buffers[MasterBuffer].set(MasterSamples);
		std::size_t master = MasterBuffer;

		for(std::size_t slot = 0; slot < SlotCount; slot++)
		{
			const auto &routing = slots[slot];
			if(!routing.active)
				continue;
			auto &node = plan.nodes[slot];
			node.active = true;
			// ProcessPlugins restores the physical master buffer when it reaches
			// the plugin whose input has been serving as the current master.
			const bool isMasterMix = (master == slot);
			if(isMasterMix)
				master = MasterBuffer;
			node.outputBuffer = master;
			if(routing.output > slot && routing.output < SlotCount && slots[routing.output].active)
				node.outputBuffer = routing.output;

			if(routing.masterEffect)
			{
				if(!isMasterMix)
				{
					node.masterInputBuffer = master;
					buffers[slot] |= buffers[master];
					buffers[master].reset();
				}
				master = node.outputBuffer;
			}
			node.audioInputs = buffers[slot];
			if(routing.readsDestination)
			{
				node.destinationInputs = buffers[node.outputBuffer];
				// This mix mode transforms the accumulated destination itself;
				// those sources now belong to this node's output, not to a
				// separate additive contribution at the following merge.
				buffers[node.outputBuffer].reset();
			}
			buffers[node.outputBuffer].set(slot);
		}
		plan.finalBuffer = master;
		plan.finalSources = buffers[master];
		return plan;
	}
};

OPENMPT_NAMESPACE_END
