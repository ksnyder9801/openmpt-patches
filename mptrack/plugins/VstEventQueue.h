/*
 * VstEventQueue.h
 * ---------------
 * Purpose: Event queue for VST events.
 * Notes  : Modelled after an idea from https://www.kvraudio.com/forum/viewtopic.php?p=3043807#p3043807
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#pragma once

#include "openmpt/all/BuildSettings.hpp"

#include <deque>
#include <algorithm>
#include <array>
#include <cstring>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include "openmpt/base/Types.hpp"
#include "mpt/mutex/mutex.hpp"
#include "VstDefinitions.h"
#include "../../soundlib/MIDIEvents.h"
#include "../../soundlib/plugins/PluginMidiTime.h"

OPENMPT_NAMESPACE_BEGIN

class VstEventQueue : public Vst::VstEvents
{
protected:

	// Although originally all event types were apparently supposed to be of the same size, this is not the case on 64-Bit systems.
	// VstMidiSysexEvent contains 3 pointers, so the struct size differs between 32-Bit and 64-Bit systems.
	union Event
	{
		Vst::VstEvent event;
		Vst::VstMidiEvent midi;
		Vst::VstMidiSysexEvent sysex;
	};

	struct QueuedEvent
	{
		Event data{};
		std::unique_ptr<std::byte[]> sysexStorage;
		uint64 remaining = 0;
		std::optional<PluginMidiTime> realtimeTime;
		bool selected = false;
		bool prioritised = false;
	};
	std::deque<QueuedEvent> eventQueue;
	// Published events have separate ownership and stable addresses. A producer
	// can push a priority event while the plugin is reading the published batch.
	std::array<QueuedEvent, MAX_EVENTS> published;
	// Since plugins can also add events to the queue (even from a different thread than the processing thread),
	// we need to ensure that reading and writing is never done in parallel.
	mpt::mutex criticalSection;

public:

	VstEventQueue()
	{
		numEvents = 0;
		reserved = 0;
		std::fill(std::begin(events), std::end(events), nullptr);
	}

	// Get the number of events that are currently queued, but not in the output buffer.
	size_t GetNumQueuedEvents()
	{
		mpt::lock_guard<mpt::mutex> lock(criticalSection);
		return eventQueue.size();
	}

	// MIDI note-off priority applies only to song-generated events.
	bool EnqueueMidi(const Vst::VstMidiEvent &event, bool realtime = false, std::optional<PluginMidiTime> timestamp = std::nullopt)
	{
		// Tracker note-offs precede same-time note-ons from other channels.
		// A live release must never overtake its own pending press during startup.
		const bool prioritised = !realtime && MIDIEvents::GetTypeFromEvent(mpt::as_span(event.midiData)) == MIDIEvents::evNoteOff;
		return Enqueue(&event, prioritised, realtime ? std::make_optional(timestamp.value_or(std::chrono::steady_clock::now())) : std::nullopt);
	}

	// Add a VST event to the queue. Returns true on success.
	// Prioritised events precede ordinary events, preserving their enqueue order.
	bool Enqueue(const Vst::VstEvent *event, bool insertFront = false, std::optional<PluginMidiTime> realtimeTime = std::nullopt)
	{
		QueuedEvent copyEvent;
		size_t copySize;
		// randomid by Insert Piz Here sends events of type kVstMidiType, but with a claimed size of 24 bytes instead of 32.
		// Hence, we enforce the size of known events.
		if(event->type == Vst::kVstSysExType)
			copySize = sizeof(Vst::VstMidiSysexEvent);
		else if(event->type == Vst::kVstMidiType)
			copySize = sizeof(Vst::VstMidiEvent);
		else
		{
			if(event->byteSize < 0)
				return false;
			copySize = std::min(size_t(event->byteSize), sizeof(copyEvent.data));
		}
		memcpy(&copyEvent.data, event, copySize);
		copyEvent.realtimeTime = realtimeTime;
		copyEvent.prioritised = insertFront;

		if(event->type == Vst::kVstSysExType)
		{
			// SysEx messages need to be copied, as the space used for the dump might be freed in the meantime.
			auto &e = copyEvent.data.sysex;
			if(e.dumpBytes < 0 || (e.dumpBytes > 0 && e.sysexDump == nullptr))
				return false;
			copyEvent.sysexStorage.reset(new (std::nothrow) std::byte[e.dumpBytes]);
			if(!copyEvent.sysexStorage)
				return false;
			if(e.dumpBytes)
				memcpy(copyEvent.sysexStorage.get(), e.sysexDump, e.dumpBytes);
			e.sysexDump = copyEvent.sysexStorage.get();
		}

		mpt::lock_guard<mpt::mutex> lock(criticalSection);
		if(insertFront)
			eventQueue.insert(std::find_if(eventQueue.begin(), eventQueue.end(), [](const QueuedEvent &item) { return !item.prioritised; }), std::move(copyEvent));
		else
			eventQueue.push_back(std::move(copyEvent));
		return true;
	}

	// Set up the queue for transmitting to the plugin. Returns number of elements that are going to be transmitted.
	int32 Finalise()
	{
		mpt::lock_guard<mpt::mutex> lock(criticalSection);
		ClearPublished();
		while(!eventQueue.empty() && numEvents < static_cast<int32>(MAX_EVENTS))
		{
			published[numEvents] = std::move(eventQueue.front());
			eventQueue.pop_front();
			events[numEvents] = &published[numEvents].data.event;
			numEvents++;
		}
		return numEvents;
	}

	// Offsets are relative to this render block. Events at the end boundary
	// belong to the next block; longer delays survive varying block sizes.
	int32 Finalise(uint32 frames, uint32 sampleRate)
	{
		mpt::lock_guard<mpt::mutex> lock(criticalSection);
		ClearPublished();
		std::array<QueuedEvent *, MAX_EVENTS> ready{};
		std::size_t readyCount = 0;
		std::optional<PluginMidiTime> realtimeOrigin;
		for(auto item = eventQueue.begin(); item != eventQueue.end();)
		{
			if(item->realtimeTime)
			{
				// Rebase a collected live-input burst onto this block. Its first
				// event is immediate, but a queued tap retains its input duration.
				// Each subsequent batch gets a fresh origin: no clock drift or
				// startup delay is carried into input arriving after rendering starts.
				if(!realtimeOrigin) realtimeOrigin = item->realtimeTime;
				if(*item->realtimeTime > *realtimeOrigin)
				{
					const auto seconds = std::chrono::duration<double>(*item->realtimeTime - *realtimeOrigin).count();
					const auto offset = std::round(seconds * sampleRate);
					const auto maximum = std::numeric_limits<uint64>::max();
					item->remaining = offset >= static_cast<double>(maximum) ? maximum : static_cast<uint64>(offset);
				}
				item->realtimeTime.reset();
			}
			item->selected = false;
			if(item->remaining < frames)
			{
				std::size_t before = readyCount;
				while(before > 0 && ready[before - 1]->remaining > item->remaining)
					before--;
				if(before < MAX_EVENTS)
				{
					if(readyCount == MAX_EVENTS)
						ready.back()->selected = false;
					else
						readyCount++;
					for(std::size_t index = readyCount - 1; index > before; index--)
						ready[index] = ready[index - 1];
					ready[before] = &*item;
					item->selected = true;
				}
			}
			++item;
		}
		for(auto item = eventQueue.begin(); item != eventQueue.end();)
		{
			if(item->selected)
			{
				published[numEvents] = std::move(*item);
				published[numEvents].data.event.deltaFrames = static_cast<int32>(published[numEvents].remaining);
				events[numEvents] = &published[numEvents].data.event;
				numEvents++;
				item = eventQueue.erase(item);
			} else
			{
				item->remaining = item->remaining >= frames ? item->remaining - frames : 0;
				++item;
			}
		}
		// Stable insertion sort of pointers: frame order takes precedence over
		// note-off priority; equal-frame events retain their queue order.
		for(int32 index = 1; index < numEvents; index++)
		{
			auto *event = events[index];
			int32 before = index;
			while(before > 0 && events[before - 1]->deltaFrames > event->deltaFrames)
			{
				events[before] = events[before - 1];
				before--;
			}
			events[before] = event;
		}
		return numEvents;
	}

	// Remove transmitted events from the queue
	void Clear()
	{
		mpt::lock_guard<mpt::mutex> lock(criticalSection);
		ClearPublished();
	}

	void ClearAll()
	{
		mpt::lock_guard<mpt::mutex> lock(criticalSection);
		eventQueue.clear();
		ClearPublished();
	}

private:
	void ClearPublished()
	{
		for(int32 index = 0; index < numEvents; index++)
		{
			published[index] = QueuedEvent{};
			events[index] = nullptr;
		}
		numEvents = 0;
	}

};

OPENMPT_NAMESPACE_END
