/*
 * PatternSamplePreview.h
 * ----------------------
 * Source-sample peak cache and approximate loop traversal for pattern previews.
 * Independent of playback state. Ranges are source frames, not interleaved values.
 * The OpenMPT source code is released under the BSD license. Read LICENSE for details.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace PatternSamplePreview
{

inline constexpr int timeSamples = 2;
inline constexpr double fullOpacity = 0.15;

inline double Opacity(double coverage)
{
	return fullOpacity * std::clamp(coverage, 0.0, 1.0);
}

// Approximate gamma-2 blending of 0..255 channels. Used only while generating
// palette shades; source coverage has already been averaged to obtain alpha.
inline uint8_t BlendChannel(uint8_t background, uint8_t foreground, double alpha)
{
	const int backSquared = background * background;
	const int frontSquared = foreground * foreground;
	return static_cast<uint8_t>(std::round(std::sqrt(backSquared + std::clamp(alpha, 0.0, 1.0) * (frontSquared - backSquared))));
}

struct Peak
{
	int low = 32767, high = -32768;
	void Add(int value) { low = std::min(low, value); high = std::max(high, value); }
	void Add(Peak value) { low = std::min(low, value.low); high = std::max(high, value.high); }
	bool Empty() const { return low > high; }
};

// Pixel boxes are [x, x+1). A one-pixel stroke around each min/max endpoint
// keeps flat signals visible and gives fractional amplitude positions coverage.
struct Span
{
	double left = 0, right = 0;
	double Coverage(int pixel) const
	{
		return std::clamp(std::min(right, double(pixel + 1)) - std::max(left, double(pixel)), 0.0, 1.0);
	}
};

inline Span PeakSpan(Peak peak, double halfWidth)
{
	if(peak.Empty()) return {};
	const double center = halfWidth + .5;
	return {center + peak.low * halfWidth / 32768.0 - .5,
		center + peak.high * halfWidth / 32768.0 + .5};
}

inline double PixelCoverage(const std::array<Span, timeSamples> &spans, int pixel)
{
	double coverage = 0;
	for(const auto &span : spans) coverage += span.Coverage(pixel);
	return coverage / timeSamples;
}

// Exact min/max levels over 16-frame base blocks. Partial edge blocks are read
// directly (at most 30 source frames per query). About one byte per source frame.
class Peaks
{
	static constexpr uint64_t blockSize = 16;
	uint64_t length = 0;
	std::vector<std::vector<Peak>> levels;

public:
	template <typename Read>
	void Build(uint64_t frames, Read read)
	{
		length = frames;
		levels.clear();
		if(!length) return;
		levels.emplace_back(static_cast<size_t>((length + blockSize - 1) / blockSize));
		for(uint64_t i = 0; i < length; i++) levels[0][static_cast<size_t>(i / blockSize)].Add(read(i));
		while(levels.back().size() > 1)
		{
			const auto &previous = levels.back();
			std::vector<Peak> next((previous.size() + 1) / 2);
			for(size_t i = 0; i < previous.size(); i++) next[i / 2].Add(previous[i]);
			levels.push_back(std::move(next));
		}
	}

	template <typename Read>
	Peak Query(uint64_t begin, uint64_t end, Read read) const
	{
		Peak result;
		begin = std::min(begin, length);
		end = std::min(end, length);
		while(begin < end && begin % blockSize) result.Add(read(begin++));
		while(begin < end && end % blockSize) result.Add(read(--end));
		uint64_t block = begin / blockSize, last = end / blockSize;
		while(block < last)
		{
			size_t level = 0;
			uint64_t count = 1;
			while(level + 1 < levels.size() && block % (count * 2) == 0 && count * 2 <= last - block)
			{
				level++;
				count *= 2;
			}
			result.Add(levels[level][static_cast<size_t>(block / count)]);
			block += count;
		}
		return result;
	}
};



struct Loop
{
	uint64_t begin = 0, end = 0;  // exclusive end, as in ModSample
	bool pingPong = false;
	bool Valid(uint64_t length) const { return begin < end && end <= length && end - begin > 1; }
};

struct Cursor
{
	double position = 0;
	bool reverse = false;
	bool active = true;
};

// Values passed to Absolute/Cue/Percentage are already expanded by the tracker
// adapter (ordinary Oxx << 8, or the full value for extended parameters).
struct Offsets
{
	uint64_t memory = 0, high = 0;
	void Remember(uint64_t value, bool allowed) { if(value && allowed) memory = value; }
	uint64_t Absolute(uint64_t value, bool extended) const { return (value ? value : memory) + (extended ? 0 : high); }
	uint64_t Cue(uint64_t value, uint64_t cue, bool extended)
	{
		memory = value + cue;
		return memory + (extended ? 0 : high);
	}
	uint64_t Percentage(uint64_t length, uint64_t value, uint32_t extensionRows)
	{
		const double denominator = std::pow(256.0, 1 + std::max(uint32_t(1), extensionRows));
		memory = static_cast<uint64_t>(std::round(length * (double(value) / denominator)));
		return memory;
	}
};

// Visit all source ranges touched during an interval. Endpoint coverage is
// conservative (at most one extra frame), retaining peaks at fractional edges.
// Whole loop cycles are collapsed into one range, including at extreme zoom.
template <typename Visit>
void Walk(Cursor &cursor, double frames, Loop loop, uint64_t length, Visit visit)
{
	if(!length || cursor.position < 0 || cursor.position >= static_cast<double>(length))
		cursor.active = false;
	const bool looping = loop.Valid(length);
	while(cursor.active && frames > 0)
	{
		if(looping && cursor.position >= static_cast<double>(loop.end))
		{
			// Offset past a loop endpoint: fold into the loop. Tracker-specific
			// offset overflow behaviours are intentionally not reproduced here.
			const double span = static_cast<double>(loop.end - loop.begin - (loop.pingPong ? 1 : 0));
			const double phase = std::fmod(cursor.position - loop.begin, span * (loop.pingPong ? 2 : 1));
			cursor.reverse = loop.pingPong && phase >= span;
			cursor.position = loop.begin + (cursor.reverse ? 2 * span - phase : phase);
		}
		if(looping && cursor.position >= static_cast<double>(loop.begin))
		{
			const double cycle = static_cast<double>(loop.end - loop.begin - (loop.pingPong ? 1 : 0)) * (loop.pingPong ? 2 : 1);
			if(frames >= cycle)
			{
				visit(loop.begin, loop.end);

				frames = std::fmod(frames, cycle);
				if(frames == 0) break;
			}
		}
		const double boundary = cursor.reverse ? static_cast<double>(looping ? loop.begin : 0)
			: static_cast<double>(looping ? loop.end - (loop.pingPong ? 1 : 0) : length);
		const double available = std::max(0.0, cursor.reverse ? cursor.position - boundary : boundary - cursor.position);
		const double step = std::min(frames, available);
		const double next = cursor.position + (cursor.reverse ? -step : step);
		if(step > 0)
		{
			const auto first = static_cast<uint64_t>(std::floor(std::min(cursor.position, next)));
			const auto limit = looping && !cursor.reverse ? loop.end : length;
			const auto end = std::min(limit, static_cast<uint64_t>(std::floor(std::max(cursor.position, next))) + 1);
			visit(first, end);
			cursor.position = next;
			frames -= step;
		}
		if(step == available)
		{
			if(!looping) cursor.active = false;
			else if(loop.pingPong) cursor.reverse = !cursor.reverse;
			else cursor.position = static_cast<double>(loop.begin);
		}
	}
}

inline void Advance(Cursor &cursor, double frames, Loop loop, uint64_t length)
{
	Walk(cursor, frames, loop, length, [](uint64_t, uint64_t) {});
}

// Preview release continues forward from the current sustain position into
// the normal loop or sample tail. This deliberately approximates tracker-specific
// direction handling when releasing a reverse leg of a ping-pong sustain loop.
inline void Release(Cursor &cursor) { cursor.reverse = false; }

} // namespace PatternSamplePreview
