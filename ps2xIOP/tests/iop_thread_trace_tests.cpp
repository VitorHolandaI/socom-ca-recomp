#include "iop_compat_test_support.h"

#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"

namespace
{
    using namespace iop_test;
    using namespace ps2x::iop::detail;

    constexpr uint32_t kDescriptor = 0x1000u;
    constexpr uint16_t kCreateThread = 4u;
    constexpr uint16_t kStartThread = 6u;

    int startThread(IopMemory &memory, IopKernel &kernel, uint32_t entry, uint32_t priority)
    {
        memory.write32(kDescriptor + 0u, 0x02000000u);
        memory.write32(kDescriptor + 4u, 0u);
        memory.write32(kDescriptor + 8u, entry);
        memory.write32(kDescriptor + 12u, 0x400u);
        memory.write32(kDescriptor + 16u, priority);
        IopCpuState cpu{};
        cpu.gpr[4] = kDescriptor;
        require(kernel.dispatchThreadImport(kCreateThread, cpu, 0u), "CreateThread not handled");
        const int id = static_cast<int>(cpu.gpr[2]);
        cpu.gpr[4] = static_cast<uint32_t>(id);
        cpu.gpr[5] = 0u;
        require(kernel.dispatchThreadImport(kStartThread, cpu, 0u), "StartThread not handled");
        return id;
    }

    // The table line that carries `marker`, without the newline.
    std::string lineOf(const std::string &table, const std::string &marker)
    {
        const size_t at = table.find(marker);
        require(at != std::string::npos, "thread missing from the table");
        const size_t start = table.rfind('\n', at) == std::string::npos ? 0u : table.rfind('\n', at) + 1u;
        return table.substr(start, table.find('\n', at) - start);
    }

    void tableListsEveryThreadAndItsSlices()
    {
        IopMemory memory;
        IopKernel kernel(memory);
        require(kernel.describeThreads().empty(), "no threads must give an empty table");

        startThread(memory, kernel, 0x40000u, 58u);
        startThread(memory, kernel, 0x50000u, 18u);
        IopThread *first = kernel.beginNextReady(0u);
        require(first != nullptr && first->priority == 18u, "the priority 18 thread must run first");

        const std::string table = kernel.describeThreads();
        require(table.find("id=1 ready prio=58 pc=40000") != std::string::npos,
                "the waiting thread must be listed as ready with its pc");
        require(table.find("id=2 running prio=18 pc=50000") != std::string::npos,
                "the chosen thread must be listed as running");
        require(lineOf(table, "id=2 ").ends_with("entry=50000 wait=0 slices=1"),
                "a chosen thread must count one timeslice");
        require(lineOf(table, "id=1 ").ends_with("entry=40000 wait=0 slices=0"),
                "a thread that never ran must count zero timeslices");
    }
}

int main()
{
    const Test tests[] = {
        {"thread table lists state, priority, pc and timeslices", tableListsEveryThreadAndItsSlices},
    };
    return run(tests);
}
