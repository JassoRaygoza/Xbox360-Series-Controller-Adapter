#include "../plugin/GuideMenuShortcut.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

int main() {
    const uint16_t back = 0x0020, start = 0x0010;
    uint16_t buttons;
    uint8_t trigger;
    unsigned checks = 0;
    for (unsigned mode = 0; mode < 4; ++mode) {
        buttons = back; trigger = 255;
        assert(!Wireless::RemapGuideMenu(false, mode, buttons, trigger));
        assert(buttons == back && trigger == 255); ++checks;

        buttons = start | back; trigger = 0;
        assert(!Wireless::RemapGuideMenu(true, mode, buttons, trigger));
        assert(buttons == (start | back) && trigger == 0); ++checks;

        buttons = back; trigger = 127;
        assert(!Wireless::RemapGuideMenu(true, mode, buttons, trigger));
        assert(buttons == back && trigger == 127); ++checks;

        buttons = 0; trigger = 255;
        assert(!Wireless::RemapGuideMenu(true, mode, buttons, trigger));
        assert(buttons == 0 && trigger == 255); ++checks;

        buttons = back; trigger = 128;
        const bool mapped = Wireless::RemapGuideMenu(true, mode, buttons, trigger);
        assert(mapped == (mode != 1));
        assert(buttons == (mode == 1 ? back : 0x0082));
        assert(trigger == (mode == 1 ? 128 : 0)); ++checks;
    }
    assert(Wireless::ForwardVirtualInput(false, 0)); ++checks;
    assert(Wireless::ForwardVirtualInput(false, 1)); ++checks;
    assert(!Wireless::ForwardVirtualInput(true, 0)); ++checks;
    assert(Wireless::ForwardVirtualInput(true, 0, true)); ++checks;
    assert(!Wireless::ForwardVirtualInput(true, 1, true)); ++checks;
    assert(!Wireless::ForwardVirtualInput(true, 1)); ++checks;
    assert(Wireless::ForwardVirtualInput(true, 2)); ++checks;
    buttons = 0x1000 | back; trigger = 255;
    assert(Wireless::RemapGuideMenu(true, 0, buttons, trigger));
    assert(buttons == 0x0082 && trigger == 0); ++checks;
    printf("%u guide input checks passed\n", checks);
}
