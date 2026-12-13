#pragma once

#include <string>
#include <vector>

// Parses a Linux CPU list such as "0-3,8,10-11". Throws std::invalid_argument.
std::vector<int> parseCpuList(const std::string &text);

// PS2X_PIN_PCORES=1: threads made after this call run on the performance
// cores of a hybrid CPU, where they keep the full clock. Returns false when
// the CPU is not hybrid or the platform has no affinity API.
bool pinToPerformanceCores();
