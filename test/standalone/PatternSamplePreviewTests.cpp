// Standalone tests: cl /std:c++17 /EHsc PatternSamplePreviewTests.cpp
#include "../../mptrack/PatternSamplePreview.h"
#include <cassert>
#include <iostream>
#include <set>

using namespace PatternSamplePreview;

static void TestPeaks()
{
	std::vector<int> samples(513);
	for(size_t i = 0; i < samples.size(); i++) samples[i] = int((i * 7919) % 32768) - 16384;
	samples[173] = 32767; // one-frame transient between the old sparse probes
	samples[299] = -32768;
	Peaks peaks;
	auto read = [&](uint64_t i) { Peak p; p.Add(samples.at(static_cast<size_t>(i))); return p; };
	peaks.Build(samples.size(), read);
	for(size_t first = 0; first < samples.size(); first++)
	{
		Peak expected;
		for(size_t end = first + 1; end <= samples.size(); end++)
		{
			expected.Add(samples[end - 1]);
			const auto result = peaks.Query(first, end, read);
			assert(result.low == expected.low && result.high == expected.high);
		}
	}
	assert(peaks.Query(513, 600, read).Empty());
	assert(peaks.Query(5, 5, read).Empty());
	int rawReads = 0;
	const auto result = peaks.Query(1, 512, [&](uint64_t i) { rawReads++; return read(i); });
	assert(result.low == -32768 && result.high == 32767 && rawReads <= 30);
	samples[173] = 0;
	peaks.Build(samples.size(), read); // data changed in place, same address/length
	assert(peaks.Query(173, 174, read).high == 0);
	peaks.Build(0, read);
	assert(peaks.Query(0, 1, read).Empty());
}

static void TestCoverage()
{
	Span span{2.25, 5.75};
	assert(span.Coverage(1) == 0 && span.Coverage(2) == .75);
	assert(span.Coverage(3) == 1 && span.Coverage(4) == 1 && span.Coverage(5) == .75 && span.Coverage(6) == 0);
	double area = 0;
	for(int px = 0; px < 8; px++) area += span.Coverage(px);
	assert(area == span.right - span.left);
	Span thin{3.4, 3.7};
	assert(std::abs(thin.Coverage(3) - .3) < 1e-12);
	const std::array<Span, timeSamples> halves{{{1.25, 4.75}, {2.5, 5.25}}};
	assert(PixelCoverage(halves, 1) == .375);
	assert(PixelCoverage(halves, 2) == .75);
	assert(PixelCoverage(halves, 3) == 1);
	assert(PixelCoverage(halves, 4) == .875);
	assert(PixelCoverage(halves, 5) == .125);
	assert(Opacity(PixelCoverage(halves, 3)) == .15);
	const std::array<Span, timeSamples> ending{{{2, 3}, {}}};
	assert(Opacity(PixelCoverage(ending, 2)) == .075);
	assert(Opacity(0) == 0 && Opacity(2) == .15 && Opacity(-1) == 0);
	Peak silence;
	silence.Add(0);
	const auto zero = PeakSpan(silence, 16);
	assert(zero.left == 16 && zero.right == 17 && zero.Coverage(16) == 1);
	Peak dc;
	dc.Add(-8192);
	const auto dcSpan = PeakSpan(dc, 16);
	assert(dcSpan.left == 12 && dcSpan.right == 13); // amplitude position, not a fill toward zero
	assert(PeakSpan(Peak{}, 16).Coverage(16) == 0);
	for(int value : {-32768, 32767})
	{
		Peak full;
		full.Add(value);
		const auto edge = PeakSpan(full, 16);
		double covered = 0;
		for(int px = 0; px < 33; px++) covered += edge.Coverage(px);
		assert(std::abs(covered - 1) < 1e-12); // no edge stroke lost at either full-scale endpoint
	}
	Peaks cache;
	const auto read = [](uint64_t frame) { Peak p; p.Add(int(frame) * 1000); return p; };
	cache.Build(8, read);
	Cursor cursor;
	std::array<Peak, timeSamples> peaks;
	for(auto &peak : peaks)
		Walk(cursor, 2, {}, 8, [&](uint64_t first, uint64_t end) { peak.Add(cache.Query(first, end, read)); });
	assert(cursor.position == 4 && peaks[0].low == 0 && peaks[1].low == 2000);
	assert(peaks[0].high < peaks[1].high); // separate half-time envelopes, not their union
}

static void TestBlend()
{
	assert(BlendChannel(255, 0, .2) == 228);
	assert(BlendChannel(255, 0, .4) == 198);
	assert(BlendChannel(0, 255, .4) == 161);
	assert(BlendChannel(64, 192, .4) == 131);
	assert(BlendChannel(37, 212, 0) == 37 && BlendChannel(37, 212, 1) == 212);
	assert(BlendChannel(123, 123, .4) == 123);
	assert(BlendChannel(0, 0, .4) == 0 && BlendChannel(255, 255, .4) == 255);
	// Use alpha after temporal averaging, rather than averaging blended colors.
	const std::array<Span, timeSamples> halves{{{2, 3}, {}}};
	assert(BlendChannel(255, 0, Opacity(PixelCoverage(halves, 2))) == 245);
	assert(BlendChannel(255, 0, Opacity(1)) == 235);
}

static void TestTraversal()
{
	const auto sequence = [](Cursor cursor, Loop loop, const std::vector<int> &expected)
	{
		for(int position : expected)
		{
			assert(cursor.active && cursor.position == position);
			Advance(cursor, 1, loop, 10);
		}
	};
	sequence({}, {2, 6, false}, {0, 1, 2, 3, 4, 5, 2, 3, 4, 5, 2});
	sequence({}, {2, 6, true}, {0, 1, 2, 3, 4, 5, 4, 3, 2, 3, 4, 5});
	sequence({4, false, true}, {2, 6, true}, {4, 5, 4, 3, 2, 3}); // note-on offset
	Cursor oneShot{7, false, true};
	Advance(oneShot, 3, {}, 10);
	assert(!oneShot.active && oneShot.position == 10);
	Cursor invalid{10, false, true};
	Advance(invalid, 1, {}, 10);
	assert(!invalid.active);
	Cursor cursor;
	Advance(cursor, 7, {2, 6, true}, 10); // reverse sustain leg
	assert(cursor.position == 3 && cursor.reverse);
	Release(cursor);
	Advance(cursor, 2, {}, 10);
	assert(cursor.position == 5 && !cursor.reverse);
	Advance(cursor, 20, {4, 8, false}, 10); // released into normal loop
	assert(cursor.active && cursor.position == 5);
	Cursor entry{1.5, false, true};
	Advance(entry, 10000000.25, {2, 6, true}, 10); // lookback can span many cycles
	Cursor reference{1.5, false, true};
	for(int i = 0; i < 1000; i++) Advance(reference, 1, {2, 6, true}, 10);
	Advance(reference, .25, {2, 6, true}, 10); // 10M and 1000 differ by full cycles
	assert(entry.position == reference.position && entry.reverse == reference.reverse);
	int visits = 0;
	std::set<uint64_t> touched;
	Cursor looped{3, false, true};
	Walk(looped, 1e12, {2, 6, true}, 10, [&](uint64_t first, uint64_t end)
	{
		visits++;
		for(auto i = first; i < end; i++) touched.insert(i);
	});
	assert(visits <= 4 && touched == std::set<uint64_t>({2, 3, 4, 5}));
	Cursor boundary{5, false, true};
	touched.clear();
	Walk(boundary, 1, {2, 6, false}, 10, [&](uint64_t first, uint64_t end)
	{
		for(auto i = first; i < end; i++) touched.insert(i);
	});
	assert(touched.count(6) == 0); // never include data beyond the loop endpoint
	assert(boundary.position == 2);
	Cursor malformed;
	Advance(malformed, 12, {5, 5, true}, 10);
	assert(!malformed.active); // bad / degenerate loop falls back to one-shot
	for(uint64_t length = 3; length < 30; length++)
	{
		for(uint64_t start = 0; start + 1 < length; start++)
		{
			for(bool ping : {false, true})
			{
				Cursor whole, ticks;
				Loop loop{start, length, ping};
				Advance(whole, 1000.375, loop, length);
				for(int i = 0; i < 8003; i++) Advance(ticks, .125, loop, length);
				assert(whole.position == ticks.position && whole.reverse == ticks.reverse);
			}
		}
	}
}

static void TestOffsets()
{
	Offsets offsets;
	offsets.Remember(0x1200, true);
	assert(offsets.Absolute(0, false) == 0x1200); // O00 effect memory
	offsets.high = 0x30000;
	assert(offsets.Absolute(0x100, false) == 0x30100); // SAx + Oxx
	assert(offsets.Absolute(123456, true) == 123456); // extended absolute offset ignores SAx
	offsets.Remember(0x400, false); // XM no-note offset must not change memory
	assert(offsets.Absolute(0, false) == 0x31200);
	assert(offsets.Cue(0x200, 1000, false) == 0x30000 + 1512);
	assert(offsets.memory == 1512);
	assert(offsets.Percentage(1000, 0x8000, 0) == 500); // o00 + O80
	assert(offsets.Percentage(1000, 0x8000, 1) == 500); // expanded two-byte parameter
	assert(offsets.Percentage(1000, 0x800000, 2) == 500);
	assert(offsets.Percentage(1000, 0x100, 0) == 4); // native percentage rounding
	assert(offsets.Absolute(0, true) == 4);
}

int main()
{
	TestPeaks();
	TestCoverage();
	TestBlend();
	TestTraversal();
	TestOffsets();
	std::cout << "Pattern sample preview tests passed\n";
}
