/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */
#pragma once
#include "openmpt/all/BuildSettings.hpp"
#include <algorithm>
#include <cstdint>

OPENMPT_NAMESPACE_BEGIN
inline std::uint64_t PluginEffectiveLatency(std::uint32_t reported, std::int32_t offset)
{
	return static_cast<std::uint64_t>(std::max<std::int64_t>(0, static_cast<std::int64_t>(reported) + offset));
}
OPENMPT_NAMESPACE_END
