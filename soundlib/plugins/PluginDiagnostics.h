/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */
#pragma once
#include "openmpt/all/BuildSettings.hpp"
#include <array>
#include <bitset>
#include <chrono>
#include <cstdint>

OPENMPT_NAMESPACE_BEGIN
inline std::uint64_t PluginClockNanoseconds()
{
	return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

template <std::size_t Slots> class PluginDiagnostics
{
public:
	struct Block
	{
		std::uint64_t render = 0, budget = 0, one = 0, many = 0, waiting = 0, slowestBatch = 0;
		std::size_t requested = 0, available = 0, used = 0, concurrency = 0, widestBatch = 0;
		std::bitset<Slots> slowestSlots;
		const char *fallback = "Workers disabled";
		std::size_t fallbackSlot = Slots;
	};
	struct Snapshot : Block
	{
		std::uint64_t average = 0, peak = 0, averageBudget = 0;
		std::size_t blocks = 0;
	};
private:
	std::array<Block, 128> m_history{};
	std::size_t m_next = 0, m_count = 0;
public:
	Block current;
	void Commit() { m_history[m_next] = current; m_next = (m_next + 1) % m_history.size(); if(m_count < m_history.size()) ++m_count; }
	Snapshot Get() const
	{
		Snapshot result;
		if(!m_count) return result;
		static_cast<Block &>(result) = m_history[(m_next + m_history.size() - 1) % m_history.size()];
		result.blocks = m_count;
		for(std::size_t i = 0; i < m_count; i++)
		{
			result.average += m_history[i].render;
			result.averageBudget += m_history[i].budget;
			if(m_history[i].render > result.peak) result.peak = m_history[i].render;
		}
		result.average /= m_count; result.averageBudget /= m_count;
		return result;
	}
};
OPENMPT_NAMESPACE_END
