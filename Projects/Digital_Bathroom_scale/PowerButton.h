#pragma once
#include <stdint.h>

// Capture a full press even if it happens during a blocking HTTPS request.
// The caller disables interrupts around take(); edge() runs in the pin ISR.
class PowerButton {
    volatile bool down_=false;
    volatile bool counted_=false;
    volatile uint32_t pressedAt_=0;
    volatile uint8_t pending_=0;
public:
    void reset(bool down,uint32_t now) {
        down_=down;counted_=down;pressedAt_=now;pending_=0;
    }

    // Forced inline keeps this small ISR path in the callback's IRAM section.
    inline __attribute__((always_inline)) void edge(bool down,uint32_t now) {
        if(down==down_)return;
        down_=down;
        if(down){pressedAt_=now;counted_=false;}
        else if(!counted_ && now-pressedAt_>=40){
            if(pending_<255)pending_++;
            counted_=true;
        }
    }

    uint8_t take(uint32_t now) {
        if(down_ && !counted_ && now-pressedAt_>=40){
            if(pending_<255)pending_++;
            counted_=true;
        }
        const uint8_t count=pending_;pending_=0;
        return count;
    }
};
