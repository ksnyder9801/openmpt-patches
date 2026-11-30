// One asynchronous loading transaction can coalesce display notifications.
// The enabled bit and count share one atomic so a callback racing End is either
// included in its result or takes the normal host callback path, never lost.
#pragma once
#include <atomic>
#include <cstdint>

namespace BridgeLoading
{
class DisplayUpdates
{
	static constexpr std::uint64_t enabled = std::uint64_t{1} << 63;
	std::atomic<std::uint64_t> state{0};
public:
	void Begin() { state.store(enabled); }
	bool TryDefer()
	{
		auto current = state.load();
		while(current & enabled)
		{
			const auto next = current == ~std::uint64_t{0} ? current : current + 1;
			if(state.compare_exchange_weak(current, next)) return true;
		}
		return false;
	}
	std::uint64_t End() { return state.exchange(0) & ~enabled; }
};
}
