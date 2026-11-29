#ifndef GUIDE_BUTTON_PULSE_H
#define GUIDE_BUTTON_PULSE_H
#include <stdint.h>

namespace Wireless {
class GuideButtonPulse {
    bool held_[4];
    uint32_t binding_[4];
    volatile int32_t pending_[4];
    static int32_t exchange(volatile int32_t* target, int32_t value) {
#ifdef _XBOX
        return InterlockedExchange((volatile LONG*)target, value);
#else
        return __atomic_exchange_n(target, value, __ATOMIC_SEQ_CST);
#endif
    }
    static bool consume(volatile int32_t* target, int32_t expected) {
#ifdef _XBOX
        return InterlockedCompareExchange((volatile LONG*)target,0,expected)==expected;
#else
        return __atomic_compare_exchange_n(target,&expected,0,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
#endif
    }
    static uint32_t token(unsigned user, unsigned generation) {
        return user<4 && generation && generation<=0x7fffff ? (generation<<3)|(user<<1)|1 : 0;
    }
public:
    GuideButtonPulse() {
        for (unsigned i=0;i<4;++i) { held_[i]=false;binding_[i]=0;pending_[i]=0; }
    }
    // Only the connection worker publishes reports and resets disconnected slots.
    // Input polling never interprets an old held report as a new press.
    void Report(unsigned slot, unsigned user, unsigned generation, bool down) {
        const uint32_t identity=token(user,generation);
        if (slot>=4 || !identity) return;
        if (binding_[slot]!=identity) {
            held_[slot]=false;binding_[slot]=identity;exchange(&pending_[slot],0);
        }
        const bool pressed=down&&!held_[slot];
        held_[slot]=down;
        if (pressed) exchange(&pending_[slot],(int32_t)identity);
    }
    void Reset(unsigned slot) {
        if (slot>=4) return;
        held_[slot]=false;binding_[slot]=0;exchange(&pending_[slot],0);
    }
    // Coalesce presses pending before a poll; concurrent consumers cannot
    // inject the same press twice. No lock is retained across the XAM call.
    bool Take(unsigned slot, unsigned user, unsigned generation) {
        const uint32_t identity=token(user,generation);
        return slot<4 && identity && consume(&pending_[slot],(int32_t)identity);
    }
};
}
#endif
