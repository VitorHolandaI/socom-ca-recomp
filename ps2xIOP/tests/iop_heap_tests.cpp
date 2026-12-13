#include "iop_compat_test_support.h"

#include "emulator/core/iop_memory.h"

namespace
{
    using namespace iop_test;
    using namespace ps2x::iop::detail;

    constexpr uint32_t kHeapBytes = IopMemory::HeapLimit - IopMemory::HeapBase;

    void freedBlockIsReused()
    {
        IopMemory memory;
        const uint32_t menuBank = memory.allocate(0x40000u);
        const uint32_t stack = memory.allocate(0x1000u);
        require(menuBank != 0u && stack > menuBank, "two blocks in address order");
        require(memory.freeAllocation(menuBank), "the first block is freed");
        require(memory.allocate(0x30000u) == menuBank, "a smaller block lands in the hole left behind");
    }

    void heapSurvivesLoadAndUnloadCycles()
    {
        IopMemory memory;
        const uint32_t resident = memory.allocate(0x2000u);
        require(resident != 0u, "resident block");
        // Each mission swaps a bank of about half the heap for another one.
        for (int mission = 0; mission < 8; ++mission)
        {
            const uint32_t bank = memory.allocate(kHeapBytes / 2u);
            require(bank != 0u, "every bank must still fit after the previous one was freed");
            require(memory.freeAllocation(bank), "bank is freed");
        }
    }

    void freeSizesCountTheHoles()
    {
        IopMemory memory;
        require(memory.maxFreeMemory() == kHeapBytes, "an empty heap is one free block");
        const uint32_t low = memory.allocate(0x10000u);
        const uint32_t middle = memory.allocate(0x10000u);
        require(low != 0u && middle != 0u, "two blocks");
        require(memory.freeAllocation(low), "the low block is freed");
        require(memory.maxFreeMemory() == kHeapBytes - 0x20000u, "the largest block is the tail");
        require(memory.totalFreeMemory() == kHeapBytes - 0x10000u, "the total also counts the hole");
    }

    void fullHeapRefusesAndRecovers()
    {
        IopMemory memory;
        const uint32_t all = memory.allocate(kHeapBytes);
        require(all == IopMemory::HeapBase, "the whole heap in one block");
        require(memory.allocate(16u) == 0u, "nothing fits in a full heap");
        require(memory.maxFreeMemory() == 0u, "a full heap has no free block");
        require(memory.freeAllocation(all), "freed");
        require(memory.allocate(16u) == IopMemory::HeapBase, "the heap is usable again from its base");
    }
}

int main()
{
    const Test tests[] = {
        {"a freed block is handed out again", freedBlockIsReused},
        {"the heap survives load and unload cycles", heapSurvivesLoadAndUnloadCycles},
        {"free sizes count the holes", freeSizesCountTheHoles},
        {"a full heap refuses and recovers", fullHeapRefusesAndRecovers},
    };
    return run(tests);
}
