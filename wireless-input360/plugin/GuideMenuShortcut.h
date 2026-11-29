#ifndef GUIDE_MENU_SHORTCUT_H
#define GUIDE_MENU_SHORTCUT_H
#include <stdint.h>

namespace Wireless {
inline bool ForwardVirtualInput(bool guide, uint32_t mode, bool shortcut = false) {
    // Keep Guide ownership of normal mode0/1 input. The offhost exception is
    // limited to the explicit alias, whose output is fully neutralized.
    return !guide || (mode != 0 && mode != 1) || (mode == 0 && shortcut);
}
inline bool RemapGuideMenu(bool guide, uint32_t mode, uint16_t& buttons, uint8_t& left) {
    if (!guide || mode == 1 || !(buttons & 0x0020) || left < 128)
        return false;
    buttons = 0x0082; // Right-stick click plus D-pad Down.
    left = 0;
    return true;
}
}
#endif
