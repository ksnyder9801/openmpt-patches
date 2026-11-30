/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "PluginProcessing.h"
#include "PluginDelay.h"
#include <memory>
#include <stdexcept>
#include <vector>

OPENMPT_NAMESPACE_BEGIN

// Execution of the explicit source graph. Plugins write into private
// outputs; input and destination merges each have their own delay histories.
// Construct on reconfiguration, not on every block. Render methods allocate
// nothing. The caller supplies the plugin's actual input buffers and processing
// callback, so this core is also testable without loading plugin DLLs.
template <std::size_t SlotCount, std::size_t BlockSize>
class PluginRenderer
{
public:
	using Routing = PluginRoutingPlan<SlotCount>;
	using Processing = PluginProcessingPlan<SlotCount>;
	struct Configuration
	{
		std::array<typename Routing::Slot, SlotCount> slots{};
		std::array<typename Processing::Samples, SlotCount> latencies{};
		std::array<const void *, SlotCount> identities{};
		std::size_t sampleRate = 0;

		bool operator==(const Configuration &other) const
		{
			if(sampleRate != other.sampleRate || latencies != other.latencies || identities != other.identities)
				return false;
			for(std::size_t slot = 0; slot < SlotCount; slot++)
			{
				const auto &a = slots[slot];
				const auto &b = other.slots[slot];
				if(a.active != b.active || a.masterEffect != b.masterEffect || a.output != b.output || a.readsDestination != b.readsDestination)
					return false;
			}
			return true;
		}
	};

private:
	struct StereoBlock
	{
		std::array<float, BlockSize> left{}, right{};
	};
	struct Edge
	{
		std::size_t source;
		PluginStereoDelay delay;
	};
	Configuration m_configuration;
	Routing m_routing;
	Processing m_processing;
	std::array<StereoBlock, SlotCount * 2 + 1> m_sources{};
	std::array<std::vector<Edge>, SlotCount> m_audioEdges, m_destinationEdges;
	std::vector<Edge> m_finalEdges;
	std::array<PluginStereoDelay, SlotCount> m_dryDelays;

	void Mix(std::vector<Edge> &edges, float *left, float *right, std::size_t frames)
	{
		std::fill_n(left, frames, 0.0f);
		std::fill_n(right, frames, 0.0f);
		StereoBlock temporary;
		for(auto &edge : edges)
		{
			const auto &source = m_sources[edge.source];
			const float *sourceL = source.left.data(), *sourceR = source.right.data();
			if(edge.delay.GetDelay())
			{
				edge.delay.Process(sourceL, sourceR, temporary.left.data(), temporary.right.data(), frames);
				sourceL = temporary.left.data();
				sourceR = temporary.right.data();
			}
			for(std::size_t frame = 0; frame < frames; frame++)
			{
				left[frame] += sourceL[frame];
				right[frame] += sourceR[frame];
			}
		}
	}

public:
	explicit PluginRenderer(const Configuration &configuration)
		: m_configuration(configuration)
		, m_routing(Routing::Build(configuration.slots))
	{
		std::array<std::size_t, SlotCount> controls{};
		for(std::size_t slot = 0; slot < SlotCount; slot++)
			controls[slot] = configuration.slots[slot].output;
		m_processing = Processing::Build(m_routing, configuration.latencies, controls, true);

		// Bound memory requested by invalid or extreme plugin latency reports.
		// This limit covers delay storage; source blocks have fixed bounded size.
		constexpr std::size_t MaxDelaySamples = 64 * 1024 * 1024 / (sizeof(float) * 2);
		std::size_t allocated = 0;
		auto prepare = [&](PluginStereoDelay &delay, typename Processing::Samples samples)
		{
			if(samples > MaxDelaySamples - allocated)
				throw std::length_error("Plugin compensation delay exceeds memory budget");
			delay.Prepare(static_cast<std::size_t>(samples));
			allocated += static_cast<std::size_t>(samples);
		};
		auto edges = [&](std::vector<Edge> &target, const typename Routing::Sources &sources, auto getDelay)
		{
			for(std::size_t source = 0; source <= Routing::MasterSamples; source++)
			{
				if(!sources.test(source))
					continue;
				target.push_back(Edge{source, {}});
				prepare(target.back().delay, getDelay(source));
			}
		};
		for(std::size_t slot = 0; slot < SlotCount; slot++)
		{
			if(!m_routing.nodes[slot].active)
				continue;
			edges(m_audioEdges[slot], m_routing.nodes[slot].audioInputs,
				[&](std::size_t source) { return m_processing.AudioDelay(slot, source); });
			edges(m_destinationEdges[slot], m_routing.nodes[slot].destinationInputs,
				[&](std::size_t source) { return m_processing.DestinationDelay(slot, source); });
			prepare(m_dryDelays[slot], m_processing.nodes[slot].dryLatency);
		}
		edges(m_finalEdges, m_routing.finalSources,
			[&](std::size_t source) { return m_processing.FinalDelay(source); });
	}

	bool Matches(const Configuration &configuration) const { return m_configuration == configuration; }
	const Routing &GetRouting() const { return m_routing; }
	const Processing &GetProcessing() const { return m_processing; }

	void Capture(std::size_t source, const float *left, const float *right, std::size_t frames)
	{
		std::copy_n(left, frames, m_sources[source].left.data());
		std::copy_n(right, frames, m_sources[source].right.data());
	}

	// Always process active nodes in slot order for now, including silent ones:
	// a delay may contain audible history even when this block's input is zero.
	template <typename Process>
	void RenderNode(std::size_t slot, float *inputL, float *inputR, std::size_t frames, Process process)
	{
		Mix(m_audioEdges[slot], inputL, inputR, frames);
		auto &output = m_sources[slot];
		Mix(m_destinationEdges[slot], output.left.data(), output.right.data(), frames);
		process(output.left.data(), output.right.data(), m_dryDelays[slot]);
	}

	void Finish(float *left, float *right, std::size_t frames)
	{
		Mix(m_finalEdges, left, right, frames);
	}

	void Reset()
	{
		for(std::size_t slot = 0; slot < SlotCount; slot++)
		{
			for(auto &edge : m_audioEdges[slot]) edge.delay.Reset();
			for(auto &edge : m_destinationEdges[slot]) edge.delay.Reset();
			m_dryDelays[slot].Reset();
		}
		for(auto &edge : m_finalEdges) edge.delay.Reset();
	}
};

OPENMPT_NAMESPACE_END
