#include "../../common/stdafx.h"
#include "../OutputPositionTests.h"
#include "../PluginProcessingTests.h"
#include "../PluginRendererTests.h"
#include "../PluginMidiTimingTests.h"
#include <iostream>

int main()
{
	std::size_t checks = 0, failures = 0;
	auto verify = [&](bool result) { ++checks; if(!result) ++failures; };
	OpenMPT::Test::RunOutputPositionTests(verify);
	std::cout << "Output position / delayed PCM: " << checks << " checks, " << failures << " failures\n";
	const auto positionChecks = checks;
	OpenMPT::Test::RunPluginProcessingTests(verify);
	OpenMPT::Test::RunPluginRendererTests(verify);
	OpenMPT::Test::RunPluginMidiTimingTests(verify);
	std::cout << "Existing PDC processing / renderer / MIDI: " << checks - positionChecks << " checks, " << failures << " total failures\n";
	return failures ? 1 : 0;
}
