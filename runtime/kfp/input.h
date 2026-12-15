#pragma once
// Host input provider for XamInput*. Headless build: pad 0 connected, nothing pressed.
// The Android/PC front ends replace input.cpp with a real backend.
#include <cstdint>
#include <xbox.h>

namespace kfp::input
{
    bool IsConnected(uint32_t userIndex);
    // Fills `pad` in host byte order; bump `packet` when the state changes.
    void GetState(uint32_t userIndex, uint32_t& packet, XAMINPUT_GAMEPAD& pad);
    void SetVibration(uint32_t userIndex, uint16_t left, uint16_t right);
}
