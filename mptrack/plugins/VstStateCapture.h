/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once
#include "openmpt/all/BuildSettings.hpp"
#include <cstddef>
#include <utility>
#include <vector>

OPENMPT_NAMESPACE_BEGIN

// Bridge parameter/chunk capture can fail after writing part of the slot. Only
// publish a new snapshot once all remote calls have completed successfully.
class VstStateCapture
{
	std::vector<std::byte> &m_data;
	int32 &m_program;
	std::vector<std::byte> m_previousData;
	const int32 m_previousProgram;
	bool m_committed = false;

public:
	VstStateCapture(std::vector<std::byte> &data, int32 &program)
		: m_data(data), m_program(program), m_previousData(std::move(data)), m_previousProgram(program)
	{
		m_data.clear();
	}
	~VstStateCapture()
	{
		if(!m_committed)
		{
			m_data = std::move(m_previousData);
			m_program = m_previousProgram;
		}
	}
	VstStateCapture(const VstStateCapture &) = delete;
	VstStateCapture &operator=(const VstStateCapture &) = delete;
	void Commit() { m_committed = true; }
};

OPENMPT_NAMESPACE_END
