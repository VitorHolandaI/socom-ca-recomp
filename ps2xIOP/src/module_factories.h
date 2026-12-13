#pragma once

#include "iop_service.h"

namespace ps2x::iop::detail
{
    std::unique_ptr<IopService> createDbcmanService(IopHost &host);
    std::unique_ptr<IopService> createCdvdFsvService(IopHost &host);
    std::unique_ptr<IopService> createFileioService(IopHost &host);
    std::unique_ptr<IopService> createLgaudService(IopHost &host);
    std::unique_ptr<IopService> createLibSdService(IopHost &host);
    std::unique_ptr<IopService> createLoadfileService(IopHost &host);
    std::unique_ptr<IopService> createMcservService(IopHost &host);
}
