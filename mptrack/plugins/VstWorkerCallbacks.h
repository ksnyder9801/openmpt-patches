/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */
#pragma once
#include "openmpt/all/BuildSettings.hpp"
#include <VstDefinitions.h>
#include <array>
#include <algorithm>
#include <mutex>

OPENMPT_NAMESPACE_BEGIN
// Only value arguments survive the processing call. Never retain plugin pointers.
class VstWorkerCallbacks
{
public:
	struct Call { Vst::VstOpcodeToHost opcode; mpt::int32 index; intptr_t value; float opt; };
private:
	std::array<Call, 256> m_calls{};
	std::size_t m_count = 0;
	std::mutex m_mutex;
public:
	bool Push(Call call)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if(m_count == m_calls.size()) return false;
		m_calls[m_count++] = call;
		return true;
	}
	template <typename Function> void Drain(Function function)
	{
		std::array<Call, 256> calls;
		std::size_t count;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			count = m_count;
			std::copy_n(m_calls.begin(), count, calls.begin());
			m_count = 0;
		}
		for(std::size_t i = 0; i < count; i++) function(calls[i]);
	}
};
OPENMPT_NAMESPACE_END
