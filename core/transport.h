// SPDX-License-Identifier: GPL-3.0-or-later
// The byte pipe to the keyboard. The real one is a hidraw node (device.h); tests use a fake.
// Boards talk through input/output reports or feature reports (Model::transport); a transport
// offers both, and the board's backend uses the kind its model says.
#pragma once

#include "frame.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akko {

class Transport {
public:
    virtual ~Transport() = default;

    // Throw away input reports that arrived before our request (stale answers, key events).
    virtual void drain() = 0;

    // Send one output report: report ID followed by the 63-byte frame.
    virtual void write(std::span<const std::uint8_t> report) = 0;

    // Wait up to timeoutMs for one input report. nullopt means nothing arrived in time.
    virtual std::optional<std::vector<std::uint8_t>> read(int timeoutMs) = 0;

    // Send one feature report (HIDIOCSFEATURE): reportId, then data. For a node without report
    // IDs, reportId is 0 and is not sent on the wire (so 64 data bytes make a 65-byte buffer).
    virtual void setFeature(std::uint8_t reportId, std::span<const std::uint8_t> data)
    {
        (void)reportId;
        (void)data;
        throw Error("this connection has no feature reports");
    }

    // Read one feature report (HIDIOCGFEATURE) of `length` data bytes: the data, report ID
    // stripped. It holds whatever the device has ready, which may be an older answer.
    virtual std::vector<std::uint8_t> getFeature(std::uint8_t reportId, std::size_t length)
    {
        (void)reportId;
        (void)length;
        throw Error("this connection has no feature reports");
    }
};

// One request and its answer over feature reports: setFeature(reportId, request padded with
// zeros to `length`), then getFeature until isAnswer() accepts what it reads, waiting delayMs
// before each read (the device needs a moment; a read too early returns the previous answer).
// Reads `reads` times per request and sends the request up to 1 + retries times. Returns the
// accepted answer (`length` bytes); throws Error("no response to <what>") otherwise. Timings
// are the backend's call: they aren't measured on any board yet.
std::vector<std::uint8_t> featureTransact(Transport &t, std::uint8_t reportId, std::span<const std::uint8_t> request,
                                          std::size_t length,
                                          const std::function<bool(std::span<const std::uint8_t>)> &isAnswer,
                                          const std::string &what, int delayMs, int reads, int retries);

}  // namespace akko
