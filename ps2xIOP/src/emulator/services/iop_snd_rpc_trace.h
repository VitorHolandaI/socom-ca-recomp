#pragma once

#include <cstdint>

namespace ps2x::iop
{
    class IopHost;
}

namespace ps2x::iop::detail
{
    // PS2X_TRACE_SND_RPC: logs one call to 989snd (SID 0x123456) and, for the
    // command batch (fn 77), the commands that travel inside it.
    void traceSoundRpc(IopHost &host, uint32_t function, uint32_t sendAddress, uint32_t sendSize);
}
