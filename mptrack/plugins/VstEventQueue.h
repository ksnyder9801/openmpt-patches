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
#include <limits>
#include <memory>
#include <optional>
#include "openmpt/base/Types.hpp"
#include "mpt/mutex/mutex.hpp"
#include "VstDefinitions.h"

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
		// Tracker input gets its compensation delay when first processed, as
		// it may be queued before the audio graph has been prepared.
		bool needsInputDelay = true;
		bool selected = false;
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

	// Add a VST event to the queue. Returns true on success.
	// Set insertFront to true to prioritise this event (i.e. add it at the front of the queue instead of the back)
	bool Enqueue(const Vst::VstEvent *event, bool insertFront = false, std::optional<uint64> compensation = std::nullopt)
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
		copyEvent.needsInputDelay = !compensation.has_value();
		copyEvent.remaining = compensation.value_or(0);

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
			eventQueue.push_front(std::move(copyEvent));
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
	int32 Finalise(uint32 frames, uint64 inputDelay)
	{
		mpt::lock_guard<mpt::mutex> lock(criticalSection);
		ClearPublished();
		std::array<QueuedEvent *, MAX_EVENTS> ready{};
		std::size_t readyCount = 0;
		for(auto item = eventQueue.begin(); item != eventQueue.end();)
		{
			if(item->needsInputDelay)
			{
				item->remaining = inputDelay;
				item->needsInputDelay = false;
			}
			// Incorporate the VST offset exactly once, for both tracker and
			// explicitly scheduled generated events.
			if(item->data.event.deltaFrames != 0)
			{
				const uint64 offset = item->data.event.deltaFrames > 0 ? static_cast<uint64>(item->data.event.deltaFrames) : 0;
				const auto maximum = std::numeric_limits<uint64>::max();
				item->remaining = offset > maximum - item->remaining ? maximum : item->remaining + offset;
				item->data.event.deltaFrames = 0;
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

	// Keep fresh tracker input queued before a seek/reconfiguration, but
	// discard events already retained from the previous compensated timeline.
	void ResetScheduled()
	{
		mpt::lock_guard<mpt::mutex> lock(criticalSection);
		for(auto item = eventQueue.begin(); item != eventQueue.end();)
		{
			if(!item->needsInputDelay)
				item = eventQueue.erase(item);
			else
				++item;
		}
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
