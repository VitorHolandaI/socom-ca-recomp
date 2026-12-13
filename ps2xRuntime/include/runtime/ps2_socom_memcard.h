#pragma once

#include "runtime/ps2_memcard_image.h"

#include <cstdint>
#include <memory>

class PS2Runtime;
struct R5900Context;

// Replaces the raw-card layer of SOCOM CA's libmc2 (SCUS-97545) with a host
// file; the card filesystem stays the game's own. Needs PS2X_MC_IMAGE=<file>.
// Example: PS2_REGISTER_GAME_OVERRIDE(..., &ps2_socom_memcard::install)
namespace ps2_socom_memcard
{
    void install(PS2Runtime &runtime);
    void setCard(std::unique_ptr<MemcardImage> card);

    void createSocket(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void deleteSocket(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void isConnected(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void cardSpec(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void checkNewCard(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void readClock(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void readPages(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void writePages(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void eraseBlock(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
}
