#pragma once
#include <stdint.h>
#include <math.h>

struct FeedingResult { float duration_s = 0; float grams = 0; };

// Hardware-independent session rules; millis subtraction also handles rollover.
class FeedingSession {
public:
    enum State { IDLE, ACTIVE, SETTLING };
    State state = IDLE;
    bool armed = false;
    bool invalid = false;
    uint32_t started = 0, lastSeen = 0;
    float startWeight = 0;

    void cancel() { state = IDLE; armed = false; invalid = false; }
    bool busy() const { return state != IDLE; }
    bool tick(uint32_t now, bool present, bool weightReady, float stableWeight,
              uint32_t stableAt, bool blocked, float minimumGrams,
              uint32_t inactivity, uint32_t settleTimeout, uint32_t maxSession,
              FeedingResult &result) {
        if (blocked) { cancel(); return false; }
        if (state == IDLE) {
            if (!present) armed = true;
            if (present && armed && weightReady && isfinite(stableWeight)) {
                state = ACTIVE; started = lastSeen = now;
                startWeight = stableWeight; invalid = false; armed = false;
            }
            return false;
        }
        if (now - started > maxSession) { cancel(); return false; }
        if (weightReady && stableWeight > startWeight + minimumGrams) invalid = true;
        if (present) { lastSeen = now; state = ACTIVE; return false; }
        if (now - lastSeen < inactivity) return false;
        state = SETTLING;
        // An end weight must come from AFTER the last presence sample.
        if (weightReady && int32_t(stableAt - lastSeen) > 0) {
            const float used = startWeight - stableWeight;
            const uint32_t elapsed = lastSeen - started;
            const bool ate = !invalid && used >= minimumGrams && elapsed > 0;
            if (ate) { result.duration_s = elapsed / 1000.0f; result.grams = used; }
            state = IDLE; armed = true;
            return ate;
        }
        if (now - lastSeen > inactivity + settleTimeout) cancel();
        return false;
    }
};
