#include "MiniTest.h"
#include "ps2x/iop/iop_cycle_batch.h"

void register_ps2_iop_cycle_batch_tests()
{
    MiniTest::Case("PS2IopCycleBatch", [](TestCase &tc)
    {
        tc.Run("cycles wait for the batch size and none are lost", [](TestCase &t)
        {
            ps2x::iop::IopCycleBatch batch(100u);
            t.IsTrue(batch.add(60u) == 0u, "still filling");
            t.IsTrue(batch.add(50u) == 110u, "runs everything collected");
            t.IsTrue(batch.add(30u) == 0u && batch.take() == 30u && batch.take() == 0u, "flush");
        });

        tc.Run("size zero runs every report at once", [](TestCase &t)
        {
            ps2x::iop::IopCycleBatch batch(0u);
            t.IsTrue(batch.add(7u) == 7u, "no batching");
        });
    });
}
