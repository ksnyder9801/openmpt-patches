/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "openmpt/all/BuildSettings.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

OPENMPT_NAMESPACE_BEGIN

// Metadata follows the audio through the output delay. Source frames identify a
// traversal, including repeated rows; order/row are descriptive, not a clock.
// Push once per source block, then Advance for every output block, including
// zero-input draining. Advance reports only valid audio, with exact block offsets.
// Reset together with audio history when latency or routing changes. The ring
// retains capacity across resets; it can grow during priming, then reuses storage.
template <typename Position>
class OutputPositionQueue
{
public:
	using Frames = std::uint64_t;

private:
	struct Span
	{
		Frames begin = 0, end = 0, source = 0;
		Position position{};
	};
	std::vector<Span> m_spans;
	std::size_t m_head = 0, m_size = 0;
	Frames m_output = 0, m_source = 0;

public:
	void Reset()
	{
		m_head = m_size = 0;
		m_output = m_source = 0;
	}

	void Push(Frames frames, Frames latency, const Position &position)
	{
		if(!frames) return;
		if(m_size == m_spans.size())
		{
			std::vector<Span> grown(std::max<std::size_t>(64, m_size * 2));
			for(std::size_t i = 0; i < m_size; ++i)
				grown[i] = m_spans[(m_head + i) % m_spans.size()];
			m_spans.swap(grown);
			m_head = 0;
		}
		m_spans[(m_head + m_size++) % m_spans.size()] = {m_output + latency, m_output + latency + frames, m_source, position};
		m_source += frames;
	}

	Frames PendingFrames() const
	{
		return m_size ? m_spans[(m_head + m_size - 1) % m_spans.size()].end - m_output : 0;
	}

	template <typename Consume>
	void Advance(Frames frames, Consume consume)
	{
		const Frames end = m_output + frames;
		while(m_size)
		{
			const auto &span = m_spans[m_head];
			if(span.begin >= end) break;
			const Frames begin = std::max(m_output, span.begin);
			const Frames stop = std::min(end, span.end);
			if(begin < stop)
				consume(begin - m_output, stop - begin, span.source + begin - span.begin, span.position);
			if(span.end > end) break;
			m_head = (m_head + 1) % m_spans.size();
			--m_size;
		}
		m_output = end;
	}
};

OPENMPT_NAMESPACE_END
