/* SPDX-License-Identifier: BSD-3-Clause */
/* SPDX-FileCopyrightText: OpenMPT Project Developers and Contributors */

#pragma once

#include "openmpt/all/BuildSettings.hpp"
#include "PluginDiagnostics.h"
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

OPENMPT_NAMESPACE_BEGIN

// Persistent workers. The coordinator waits for the whole batch before
// servicing host notifications or advancing downstream plugins. Run does not
// allocate; callbacks and their context remain alive until the barrier returns.
class PluginWorkers
{
	using Callback = void (*)(void *, std::size_t);
	std::vector<std::thread> m_threads;
	std::mutex m_mutex;
	std::condition_variable m_ready, m_finished;
	bool m_stop = false;
	const std::size_t *m_slots = nullptr;
	std::size_t m_count = 0, m_next = 0, m_remaining = 0;
	Callback m_callback = nullptr;
	void *m_context = nullptr;
	std::exception_ptr m_exception;

	std::size_t m_busy = 0;
	std::uint64_t m_transition = 0;
	void Account()
	{
		const auto now = PluginClockNanoseconds();
		auto &duration = m_busy == 0 ? m_statistics.waiting : (m_busy == 1 ? m_statistics.one : m_statistics.many);
		duration += now - m_transition;
		m_transition = now;
	}
	void Work(std::size_t worker)
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		for(;;)
		{
			m_ready.wait(lock, [&]() { return m_stop || m_next < m_count; });
			if(m_stop) return;
			const auto slot = m_slots[m_next++];
			const auto callback = m_callback;
			void *context = m_context;
			Account();
			++m_busy;
			m_statistics.peak = std::max(m_statistics.peak, m_busy);
			if(worker < 64) m_statistics.used |= std::uint64_t{1} << worker;
			lock.unlock();
			std::exception_ptr error;
			try { callback(context, slot); }
			catch(...) { error = std::current_exception(); }
			lock.lock();
			Account();
			--m_busy;
			if(error && !m_exception) m_exception = error;
			if(--m_remaining == 0) m_finished.notify_one();
		}
	}

	void Stop()
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_stop = true;
		}
		m_ready.notify_all();
		for(auto &thread : m_threads) if(thread.joinable()) thread.join();
	}

public:
	struct Statistics { std::uint64_t one = 0, many = 0, waiting = 0, used = 0; std::size_t peak = 0; };
private:
	Statistics m_statistics;
public:
	const Statistics &GetStatistics() const { return m_statistics; } // Coordinator only, after Run.
	explicit PluginWorkers(std::size_t count)
	{
		try
		{
			m_threads.reserve(count);
			for(std::size_t worker = 0; worker < count; worker++)
				m_threads.emplace_back([this, worker]() { Work(worker); });
		} catch(...) { Stop(); throw; }
	}
	~PluginWorkers() { Stop(); }
	PluginWorkers(const PluginWorkers &) = delete;
	PluginWorkers &operator=(const PluginWorkers &) = delete;
	std::size_t Size() const { return m_threads.size(); }

	template <typename Function>
	void Run(const std::size_t *slots, std::size_t count, Function &function)
	{
		if(!count) return;
		if(m_threads.empty())
		{
			for(std::size_t index = 0; index < count; index++) function(slots[index]);
			return;
		}
		std::unique_lock<std::mutex> lock(m_mutex);
		m_statistics = {};
		m_busy = 0;
		m_transition = PluginClockNanoseconds();
		m_slots = slots;
		m_count = count;
		m_next = 0;
		m_remaining = count;
		m_exception = nullptr;
		m_context = &function;
		m_callback = [](void *context, std::size_t slot) { (*static_cast<Function *>(context))(slot); };
		m_ready.notify_all();
		m_finished.wait(lock, [&]() { return m_remaining == 0; });
		m_callback = nullptr;
		m_context = nullptr;
		if(m_exception) std::rethrow_exception(m_exception);
	}
};

OPENMPT_NAMESPACE_END
