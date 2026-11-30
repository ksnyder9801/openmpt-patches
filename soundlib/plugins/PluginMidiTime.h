/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */
#pragma once

#include "openmpt/all/BuildSettings.hpp"
#include <chrono>
#include <optional>

OPENMPT_NAMESPACE_BEGIN
using PluginMidiTime = std::chrono::steady_clock::time_point;
OPENMPT_NAMESPACE_END
