/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "openmpt/all/BuildSettings.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

OPENMPT_NAMESPACE_BEGIN

// Prepare outside the audio callback. Process and Reset never allocate.
// Zero delay is an exact pass-through; storage survives block-size changes.
class PluginStereoDelay
{
	std::vector<std::array<float, 2>> m_history;
	std::size_t m_position = 0;

public:
	void Prepare(std::size_t samples)
	{
		if(samples == m_history.size())
			return;
		// Allocate before changing state, so allocation failure preserves the
		// previously prepared delay and its history.
		std::vector<std::array<float, 2>> history(samples, std::array<float, 2>{});
		m_history.swap(history);
		m_position = 0;
	}

	void Reset()
	{
		std::fill(m_history.begin(), m_history.end(), std::array<float, 2>{});
		m_position = 0;
	}

	std::size_t GetDelay() const { return m_history.size(); }

	void Process(const float *inputL, const float *inputR, float *outputL, float *outputR, std::size_t frames)
	{
		for(std::size_t frame = 0; frame < frames; frame++)
		{
			const std::array<float, 2> input{{inputL[frame], inputR[frame]}};
			if(m_history.empty())
			{
				outputL[frame] = input[0];
				outputR[frame] = input[1];
			} else
			{
				const auto output = m_history[m_position];
				m_history[m_position] = input;
				outputL[frame] = output[0];
				outputR[frame] = output[1];
				if(++m_position == m_history.size())
					m_position = 0;
			}
		}
	}
};

OPENMPT_NAMESPACE_END
