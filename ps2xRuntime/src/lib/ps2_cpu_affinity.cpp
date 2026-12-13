#include "runtime/ps2_cpu_affinity.h"

#include <cstdlib>
#include <fstream>
#include <stdexcept>

#if defined(__linux__)
#include <sched.h>
#endif

namespace
{
    int parseCpuNumber(const std::string &token, const std::string &whole)
    {
        if (token.empty() || token.find_first_not_of("0123456789") != std::string::npos)
            throw std::invalid_argument("lista de CPUs invalida: '" + whole +
                                        "', esperado algo como '0-3,8,10-11'");
        return std::atoi(token.c_str());
    }
}

std::vector<int> parseCpuList(const std::string &text)
{
    std::string trimmed = text;
    while (!trimmed.empty() && (trimmed.back() == '\n' || trimmed.back() == ' '))
        trimmed.pop_back();

    std::vector<int> cpus;
    size_t start = 0u;
    while (true)
    {
        const size_t comma = trimmed.find(',', start);
        const std::string item = trimmed.substr(start, comma == std::string::npos ? comma : comma - start);
        const size_t dash = item.find('-');
        const int first = parseCpuNumber(item.substr(0, dash), text);
        const int last = dash == std::string::npos ? first : parseCpuNumber(item.substr(dash + 1), text);
        if (last < first)
            throw std::invalid_argument("lista de CPUs invalida: '" + text + "', faixa invertida");
        for (int cpu = first; cpu <= last; ++cpu)
            cpus.push_back(cpu);
        if (comma == std::string::npos)
            return cpus;
        start = comma + 1u;
    }
}

bool pinToPerformanceCores()
{
#if defined(__linux__)
    std::ifstream file("/sys/devices/cpu_core/cpus");
    std::string text;
    if (!file || !std::getline(file, text))
        return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (const int cpu : parseCpuList(text))
        CPU_SET(cpu, &set);
    return sched_setaffinity(0, sizeof(set), &set) == 0;
#else
    return false;
#endif
}
