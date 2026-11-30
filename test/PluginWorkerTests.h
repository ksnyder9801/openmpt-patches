/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once
#include "../soundlib/plugins/PluginWorkers.h"
#include "../soundlib/plugins/PluginRenderer.h"
#include "../mptrack/plugins/VstWorkerCallbacks.h"
#include "../mptrack/plugins/VstWorkerState.h"
#include <cstring>
#include <atomic>
#include <chrono>
#include <stdexcept>

OPENMPT_NAMESPACE_BEGIN
namespace Test
{
template <typename Verify>
void RunPluginWorkerTests(Verify verify)
{
	VstWorkerState state;
	verify(state.CanProcess() && state.Reason() == nullptr);
	state.Retire(Vst::audioMasterIOChanged);
	state.Retire(Vst::audioMasterAutomate);
	verify(!state.CanProcess() && std::strstr(state.Reason(), "audioMasterIOChanged") != nullptr);
	state.PlaybackStopped();
	verify(state.CanProcess());
	state.Retire(Vst::audioMasterAutomate);
	verify(std::strstr(state.Reason(), "audioMasterAutomate") != nullptr);
	state.PlaybackStopped();
	verify(state.CanProcess());
	state.RetireOverflow();
	verify(!state.CanProcess());
	state.PlaybackStopped();
	verify(state.CanProcess());
	state.RetireFailure();
	state.PlaybackStopped();
	verify(!state.CanProcess() && std::strstr(state.Reason(), "failure") != nullptr);
	verify(VstWorkerState::CanDeferWithoutRetiring(Vst::audioMasterUpdateDisplay));
	verify(VstWorkerState::CanDeferWithoutRetiring(Vst::audioMasterNeedIdle));
	verify(!VstWorkerState::CanDeferWithoutRetiring(Vst::audioMasterIOChanged));
	verify(VstWorkerState::CanDeferWithoutRetiring(Vst::audioMasterAutomate, false));
	verify(!VstWorkerState::CanDeferWithoutRetiring(Vst::audioMasterAutomate, true));
	VstWorkerState knobState;
	if(!VstWorkerState::CanDeferWithoutRetiring(Vst::audioMasterAutomate, false))
		knobState.Retire(Vst::audioMasterAutomate);
	verify(knobState.CanProcess());
	if(!VstWorkerState::CanDeferWithoutRetiring(Vst::audioMasterAutomate, true))
		knobState.Retire(Vst::audioMasterAutomate);
	verify(!knobState.CanProcess());
	knobState.PlaybackStopped();
	verify(knobState.CanProcess());
	verify(!VstWorkerState::CanDeferWithoutRetiring(Vst::audioMasterIdle));
	// Value callbacks survive the worker call and execute only at the barrier.
	VstWorkerCallbacks callbacks;
	for(mpt::int32 index = 0; index < 256; index++)
		verify(callbacks.Push({Vst::audioMasterAutomate, index, index * 2, 0.5f}));
	verify(!callbacks.Push({Vst::audioMasterIdle, 0, 0, 0.0f}));
	mpt::int32 next = 0;
	callbacks.Drain([&](const VstWorkerCallbacks::Call &call) {
		verify(call.opcode == Vst::audioMasterAutomate && call.index == next
			&& call.value == next * 2 && call.opt == 0.5f);
		++next;
		// Host replay may reenter the plugin: do not hold the queue lock here.
		if(next == 1) verify(callbacks.Push({Vst::audioMasterUpdateDisplay, 0, 0, 0.0f}));
	});
	verify(next == 256);
	unsigned replayed = 0;
	callbacks.Drain([&](const VstWorkerCallbacks::Call &call) {
		verify(call.opcode == Vst::audioMasterUpdateDisplay);
		++replayed;
	});
	verify(replayed == 1);
	callbacks.Drain([&](const VstWorkerCallbacks::Call &) { verify(false); });
	std::thread producer1([&]() { for(int i = 0; i < 100; i++) callbacks.Push({Vst::audioMasterNeedIdle, i, 0, 0}); });
	std::thread producer2([&]() { for(int i = 0; i < 100; i++) callbacks.Push({Vst::audioMasterNeedIdle, i, 1, 0}); });
	producer1.join();
	producer2.join();
	unsigned notifications = 0;
	callbacks.Drain([&](const VstWorkerCallbacks::Call &) { ++notifications; });
	verify(notifications == 200);
	PluginWorkers workers(3);
	std::array<std::size_t, 12> slots{};
	for(std::size_t i = 0; i < slots.size(); i++) slots[i] = i;
	std::array<std::atomic<unsigned>, 12> calls{};
	for(auto &call : calls) call.store(0);
	auto process = [&](std::size_t slot) { calls[slot].fetch_add(1); };
	for(unsigned block = 0; block < 100; block++) workers.Run(slots.data(), slots.size(), process);
	for(auto &call : calls) verify(call.load() == 100);
	std::atomic<unsigned> completed{0};
	auto throwing = [&](std::size_t slot) {
		completed.fetch_add(1);
		if(slot == 0) throw std::runtime_error("worker test");
	};
	bool caught = false;
	try { workers.Run(slots.data(), slots.size(), throwing); }
	catch(const std::runtime_error &) { caught = true; }
	verify(caught && completed.load() == slots.size());
	workers.Run(slots.data(), slots.size(), process);
	for(auto &call : calls) verify(call.load() == 101);
	workers.Run(slots.data(), 0, process);

	// All workers must enter before any may leave: verifies actual overlap.
	std::mutex mutex;
	std::condition_variable arrived;
	unsigned entered = 0;
	auto rendezvous = [&](std::size_t) {
		std::unique_lock<std::mutex> lock(mutex);
		++entered;
		arrived.notify_all();
		if(!arrived.wait_for(lock, std::chrono::seconds(5), [&]() { return entered == 3; }))
			throw std::runtime_error("worker overlap timeout");
	};
	workers.Run(slots.data(), 3, rendezvous);
	verify(entered == 3);
	const auto activity = workers.GetStatistics();
	verify(activity.peak == 3 && activity.used == 7);
	verify(activity.many > 0);
	// Aggregates retain exactly the most recent 128 blocks.
	PluginDiagnostics<6> diagnostics;
	verify(diagnostics.Get().blocks == 0);
	for(unsigned block = 0; block < 200; block++)
	{
		diagnostics.current = {};
		diagnostics.current.render = block;
		diagnostics.current.budget = 1000;
		diagnostics.Commit();
	}
	const auto snapshot = diagnostics.Get();
	verify(snapshot.blocks == 128 && snapshot.render == 199);
	verify(snapshot.average == 135 && snapshot.peak == 199 && snapshot.averageBudget == 1000);


	using Renderer = PluginRenderer<6, 16>;
	Renderer::Configuration config;
	for(std::size_t slot = 0; slot < 6; slot++) config.slots[slot].active = true;
	config.slots[5].masterEffect = true;
	config.latencies[2] = 3;
	config.latencies[3] = 7;
	config.latencies[5] = 2;
	Renderer serial(config), parallel(config);
	verify(parallel.GetProcessing().nodes[0].batch == parallel.GetProcessing().nodes[4].batch);
	std::array<std::array<float, 16>, 6> left{}, right{};
	std::array<float, 16> outputL{}, outputR{}, expectedL{}, expectedR{};
	for(unsigned block = 0; block < 100; block++)
	{
		for(std::size_t slot = 0; slot < 6; slot++)
		{
			left[slot].fill(static_cast<float>(slot + block));
			right[slot] = left[slot];
			serial.Capture(6 + slot, left[slot].data(), right[slot].data(), 16);
			parallel.Capture(6 + slot, left[slot].data(), right[slot].data(), 16);
		}
		auto render = [&](Renderer &renderer, std::size_t slot) {
			renderer.RenderNode(slot, left[slot].data(), right[slot].data(), 16,
				[&](float *outL, float *outR, PluginStereoDelay &) {
					for(std::size_t frame = 0; frame < 16; frame++)
					{ outL[frame] += left[slot][frame] * 0.5f; outR[frame] += right[slot][frame] * 0.5f; }
				});
		};
		for(std::size_t slot = 0; slot < 6; slot++) render(serial, slot);
		const auto &plan = parallel.GetProcessing();
		for(std::size_t batch = 1; batch <= plan.batchCount; batch++)
		{
			std::size_t count = 0;
			for(std::size_t slot = 0; slot < 6; slot++) if(plan.nodes[slot].batch == batch) slots[count++] = slot;
			auto task = [&](std::size_t slot) { render(parallel, slot); };
			workers.Run(slots.data(), count, task);
		}
		serial.Finish(expectedL.data(), expectedR.data(), 16);
		parallel.Finish(outputL.data(), outputR.data(), 16);
		verify(expectedL == outputL && expectedR == outputR);
	}
}
}
OPENMPT_NAMESPACE_END
