#include <stdafx.h>
#include "input.h"

namespace kfp::input
{
    bool IsConnected(uint32_t userIndex) { return userIndex == 0; }

    void GetState(uint32_t, uint32_t& packet, XAMINPUT_GAMEPAD& pad)
    {
        packet = 0;
        memset(&pad, 0, sizeof(pad));
    }

    void SetVibration(uint32_t, uint16_t, uint16_t) {}
}
