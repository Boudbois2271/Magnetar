// SPDX-License-Identifier: GPL-3.0-or-later
// What the desktop is playing, for the Mural visualiser: the default output's monitor
// (@DEFAULT_MONITOR@ through libpulse-simple, served by pipewire-pulse), mono float samples at
// Visualiser::kRate, read on a thread of its own. When the default output changes, the capture
// reopens on the new one. Plain C++, no Qt.
#pragma once

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

class AudioCapture {
public:
    // Called on the capture thread with each block of samples.
    using Sink = std::function<void(std::span<const float>)>;
    // Called on the capture thread when the audio opens (true) or is lost (false).
    using Status = std::function<void(bool hearing)>;
    virtual ~AudioCapture() = default;  // stops the thread
};

using AudioCaptureFactory = std::function<std::unique_ptr<AudioCapture>(AudioCapture::Sink, AudioCapture::Status)>;

// Decides when a capture opened on @DEFAULT_MONITOR@ must reopen: fed the default sink's name
// each time the sound server reports a change of its defaults (which also fire for the default
// input), true when the default output is another sink than when the capture opened. A missing
// default ("") changes nothing: the capture reopens when a sink becomes the default again.
class DefaultSinkFollower {
public:
    bool update(std::string_view name)
    {
        if (name.empty() || name == m_name)
            return false;
        const bool first = m_name.empty();
        m_name = name;
        return !first;
    }

private:
    std::string m_name;  // the default sink the capture opened on
};

// The real thing. When the sound server can't be reached it says so and tries again every
// couple of seconds.
AudioCaptureFactory pulseCapture();
