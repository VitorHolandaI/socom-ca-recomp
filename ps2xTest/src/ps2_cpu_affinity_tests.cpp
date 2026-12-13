#include "MiniTest.h"
#include "runtime/ps2_cpu_affinity.h"

#include <stdexcept>
#include <string>
#include <vector>

void register_ps2_cpu_affinity_tests()
{
    MiniTest::Case("PS2CpuAffinity", [](TestCase &tc)
    {
        tc.Run("a CPU list expands ranges and single entries", [](TestCase &t)
        {
            const std::vector<int> expected{0, 1, 2, 3, 8, 10, 11};
            t.IsTrue(parseCpuList("0-3,8,10-11\n") == expected, "ranges and singles");
            t.IsTrue(parseCpuList("5") == std::vector<int>{5}, "one CPU");
        });

        tc.Run("a malformed CPU list names the offending text", [](TestCase &t)
        {
            for (const std::string text : {"", "a-b", "3-1", "1,,2"})
            {
                std::string message;
                try
                {
                    parseCpuList(text);
                }
                catch (const std::invalid_argument &error)
                {
                    message = error.what();
                }
                t.IsTrue(!message.empty(), "throws for '" + text + "'");
                t.IsTrue(message.find("'" + text + "'") != std::string::npos, "quotes the value");
            }
        });
    });
}
