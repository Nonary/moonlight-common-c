#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "Limelight.h"

// Timing is offered by default. An explicit 0 opts out for this process.
static inline bool captureTimingRequested(void) {
    const char* value = getenv("MOONLIGHT_CAPTURE_TIMING");
    return !value || value[0] != '0' || value[1] != '\0';
}

typedef struct {
    int64_t offsetUs;
    uint64_t delayUs;
} CAPTURE_CLOCK_SAMPLE;

// Client clock = host clock + offset. The measured round trip bounds the
// error introduced by unequal one-way paths.
static inline bool captureClockSample(uint64_t clientSent, uint64_t hostReceived,
                                      uint64_t hostSent, uint64_t clientReceived,
                                      uint64_t maximumRoundTrip, CAPTURE_CLOCK_SAMPLE* sample) {
    if (!hostReceived || hostSent < hostReceived || hostSent > INT64_MAX ||
            clientReceived > INT64_MAX || clientReceived < clientSent ||
            clientReceived - clientSent >= maximumRoundTrip) {
        return false;
    }

    const uint64_t elapsed = clientReceived - clientSent;
    const uint64_t hostElapsed = hostSent - hostReceived;
    if (hostElapsed > elapsed) {
        return false;
    }

    sample->delayUs = elapsed - hostElapsed;
    const int64_t lowerOffset = (int64_t)clientSent - (int64_t)hostReceived;
    sample->offsetUs = lowerOffset + (int64_t)(sample->delayUs / 2);
    return true;
}

#define CAPTURE_CLOCK_REPLY_TIMEOUT_US 1000000
#define CAPTURE_CLOCK_WINDOW_US 2000000
#define CAPTURE_CLOCK_COLD_PERIOD_US 200000
#define CAPTURE_CLOCK_STEADY_PERIOD_US 500000
#define CAPTURE_CLOCK_COLD_PROBES 4
#define CAPTURE_CLOCK_DRIFT_PPM 500
#define CAPTURE_CLOCK_MAX_FRAME_AGE_US 5000000
#define CAPTURE_CLOCK_HISTORY 8

typedef struct {
    uint64_t clientReceivedUs;
    uint64_t hostReceivedUs;
    uint64_t hostSentUs;
    CAPTURE_CLOCK_SAMPLE sample;
} CAPTURE_CLOCK_OBSERVATION;

typedef struct {
    CAPTURE_CLOCK_OBSERVATION history[CAPTURE_CLOCK_HISTORY];
    unsigned int next;
    unsigned int coldProbes;
    uint64_t probeUs;
    uint64_t lastIssuedUs;
    uint64_t generation;
    bool pending;
    bool needsConfirmation;
} CAPTURE_CLOCK_TRACKER;

typedef struct {
    int64_t lower;
    int64_t upper;
} CAPTURE_CLOCK_INTERVAL;

static inline uint64_t captureClockDistance(uint64_t a, uint64_t b) {
    return a < b ? b - a : a - b;
}

static inline uint64_t captureClockDrift(uint64_t distance) {
    return (distance * CAPTURE_CLOCK_DRIFT_PPM + 999999) / 1000000;
}

static inline void captureClockReset(CAPTURE_CLOCK_TRACKER* tracker) {
    // Keep the send watermark so a late reply cannot match a reused echo.
    memset(tracker->history, 0, sizeof(tracker->history));
    tracker->next = tracker->coldProbes = 0;
    tracker->probeUs = 0;
    tracker->pending = tracker->needsConfirmation = false;
    ++tracker->generation;
}

static inline bool captureClockBeginProbe(CAPTURE_CLOCK_TRACKER* tracker, uint64_t nowUs) {
    if (tracker->probeUs && nowUs < tracker->probeUs) {
        captureClockReset(tracker);
    }
    if (!nowUs || nowUs <= tracker->lastIssuedUs) {
        return false;
    }
    const uint64_t age = nowUs - tracker->probeUs;
    if (tracker->pending && age < CAPTURE_CLOCK_REPLY_TIMEOUT_US) {
        return false;
    }
    const uint64_t period = tracker->coldProbes < CAPTURE_CLOCK_COLD_PROBES ?
        CAPTURE_CLOCK_COLD_PERIOD_US : CAPTURE_CLOCK_STEADY_PERIOD_US;
    if (tracker->probeUs && age < period) {
        return false;
    }
    if (tracker->coldProbes < CAPTURE_CLOCK_COLD_PROBES) {
        ++tracker->coldProbes;
    }
    tracker->lastIssuedUs = tracker->probeUs = nowUs;
    tracker->pending = true;
    return true;
}

static inline bool captureClockFresh(const CAPTURE_CLOCK_OBSERVATION* observation, uint64_t nowUs) {
    return observation->clientReceivedUs && nowUs >= observation->clientReceivedUs &&
        nowUs - observation->clientReceivedUs < CAPTURE_CLOCK_WINDOW_US;
}

static inline bool captureClockInterval(const CAPTURE_CLOCK_OBSERVATION* observation,
        uint64_t nowUs, uint64_t hostCaptureUs, CAPTURE_CLOCK_INTERVAL* interval) {
    uint64_t fromReceive, fromSend;
    if (hostCaptureUs) {
        fromReceive = captureClockDistance(hostCaptureUs, observation->hostReceivedUs);
        fromSend = captureClockDistance(hostCaptureUs, observation->hostSentUs);
        const uint64_t horizon = CAPTURE_CLOCK_WINDOW_US + CAPTURE_CLOCK_MAX_FRAME_AGE_US +
            CAPTURE_CLOCK_REPLY_TIMEOUT_US;
        if (fromReceive > horizon || fromSend > horizon) {
            return false;
        }
    }
    else {
        // Elapsed client time since the send bounds the time since either
        // host endpoint. Expand it for the fastest host permitted by the model.
        const uint64_t elapsed = nowUs - observation->clientReceivedUs +
            (observation->hostSentUs - observation->hostReceivedUs) + observation->sample.delayUs;
        const uint64_t minimumRate = 1000000 - CAPTURE_CLOCK_DRIFT_PPM;
        fromReceive = fromSend = (elapsed * 1000000 + minimumRate - 1) / minimumRate;
    }

    // Causality permits all of the transport delay in either direction.
    // Translate each endpoint under continuous clocks with at most 500 ppm
    // relative drift, plus a microsecond for timestamp quantization.
    const uint64_t delay = observation->sample.delayUs;
    const int64_t lowerAllowance = (int64_t)(delay / 2 + captureClockDrift(fromReceive) + 1);
    const int64_t upperAllowance = (int64_t)((delay + 1) / 2 + captureClockDrift(fromSend) + 1);
    const int64_t offset = observation->sample.offsetUs;
    if (offset < INT64_MIN + lowerAllowance || offset > INT64_MAX - upperAllowance) {
        return false;
    }
    interval->lower = offset - lowerAllowance;
    interval->upper = offset + upperAllowance;
    return true;
}

static inline bool captureClockSelect(const CAPTURE_CLOCK_TRACKER* tracker,
        uint64_t nowUs, uint64_t hostCaptureUs, LI_CAPTURE_CLOCK_ESTIMATE* estimate) {
    if (tracker->needsConfirmation) {
        return false;
    }
    uint64_t bestWidth = UINT64_MAX;
    uint64_t bestReceived = 0;
    for (unsigned int i = 0; i < CAPTURE_CLOCK_HISTORY; ++i) {
        const CAPTURE_CLOCK_OBSERVATION* observation = &tracker->history[i];
        CAPTURE_CLOCK_INTERVAL interval;
        if (!captureClockFresh(observation, nowUs) ||
                !captureClockInterval(observation, nowUs, hostCaptureUs, &interval)) {
            continue;
        }
        const uint64_t width = (uint64_t)(interval.upper - interval.lower);
        if (width < bestWidth || (width == bestWidth && observation->clientReceivedUs > bestReceived)) {
            bestWidth = width;
            bestReceived = observation->clientReceivedUs;
            estimate->offsetUs = interval.lower + (int64_t)(width / 2);
            estimate->uncertaintyUs = (width + 1) / 2;
            estimate->generation = tracker->generation;
        }
    }
    return bestReceived != 0;
}

static inline bool captureClockAccept(CAPTURE_CLOCK_TRACKER* tracker, uint64_t clientSentUs,
        uint64_t hostReceivedUs, uint64_t hostSentUs, uint64_t clientReceivedUs) {
    CAPTURE_CLOCK_OBSERVATION observation = {clientReceivedUs, hostReceivedUs, hostSentUs, {0, 0}};
    if (!tracker->pending || clientSentUs != tracker->probeUs ||
            !captureClockSample(clientSentUs, hostReceivedUs, hostSentUs, clientReceivedUs,
                                CAPTURE_CLOCK_REPLY_TIMEOUT_US, &observation.sample)) {
        return false;
    }
    CAPTURE_CLOCK_INTERVAL current;
    if (!captureClockInterval(&observation, clientReceivedUs, 0, &current)) {
        return false;
    }

    const unsigned int previousIndex = (tracker->next + CAPTURE_CLOCK_HISTORY - 1) % CAPTURE_CLOCK_HISTORY;
    const CAPTURE_CLOCK_OBSERVATION* previous = &tracker->history[previousIndex];
    CAPTURE_CLOCK_INTERVAL prior;
    const bool comparable = captureClockFresh(previous, clientReceivedUs) &&
        captureClockInterval(previous, clientReceivedUs, 0, &prior);
    // Compare at the same client instant so a large host step cannot evade
    // detection by putting the new host timestamp outside the old horizon.
    const bool disjoint = comparable && (current.upper < prior.lower || current.lower > prior.upper);
    if (disjoint || (previous->clientReceivedUs && !comparable)) {
        const bool requireConfirmation = disjoint || tracker->needsConfirmation;
        const unsigned int coldProbes = tracker->coldProbes;
        captureClockReset(tracker);
        tracker->coldProbes = coldProbes;
        tracker->probeUs = clientSentUs;
        tracker->needsConfirmation = requireConfirmation;
    }
    else if (comparable) {
        // Overlap can rule out this particular contradiction. It cannot prove
        // clock continuity, and these intervals are never intersected.
        tracker->needsConfirmation = false;
    }

    tracker->history[tracker->next] = observation;
    tracker->next = (tracker->next + 1) % CAPTURE_CLOCK_HISTORY;
    tracker->pending = false;
    return true;
}
