// SPDX-License-Identifier: GPL-3.0-or-later
// What the desktop is playing, for the Mural visualiser, through the sound server's PulseAudio
// API (libpulse, served by pipewire-pulse): mono float samples at Visualiser::kRate, read on a
// thread of its own. It follows one target: an audio device (the default output, a named output
// through its monitor, or an input such as a microphone) or one app's sound (a stream it plays,
// whatever output that stream goes to). While it runs it also lists the devices and the apps
// playing, for the page's drop-down list, and follows them as they come and go. Plain C++, no Qt.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// What to listen to. Device: `key` is a sink (output) or source (input) name, "" for the default
// output. App: `key` is the app's name as its streams give it (application.name: "Firefox", a
// Wine game's own name), else its process binary; "" for none chosen yet.
struct AudioTarget {
    enum Kind { Device, App } kind = Device;
    std::string key;
    bool operator==(const AudioTarget &) const = default;
};

// A choice for the drop-down list.
struct AudioSource {
    std::string key, label;
    bool input = false;  // a device that records (a microphone), not an output
    bool operator==(const AudioSource &) const = default;
};

struct AudioLists {
    std::vector<AudioSource> devices;  // outputs, then inputs (no monitors: an output stands for its own)
    std::vector<AudioSource> apps;     // one per app, however many streams it plays
    bool operator==(const AudioLists &) const = default;
};

// What the sound server reported, as the capture sees it.
struct AudioSnapshot {
    struct Sink {
        std::uint32_t index;
        std::string name, description, monitor;  // monitor: the source that hears it
    };
    struct Source {
        std::string name, description;
        bool monitor = false;  // a sink's monitor
    };
    struct Stream {  // a sink input: something an app plays
        std::uint32_t index, sink;
        std::string key, label;
        bool corked = false;  // paused
    };
    std::string defaultSink;
    std::vector<Sink> sinks;
    std::vector<Source> sources;
    std::vector<Stream> streams;
};

// Where to record: from `source`, only `stream`'s sound if it is set. An empty source = nothing
// to record (the device isn't there, the app isn't playing).
struct AudioChoice {
    static constexpr std::uint32_t kNoStream = UINT32_MAX;
    std::string source;
    std::uint32_t stream = kNoStream;
    bool operator==(const AudioChoice &) const = default;
};

// Where the target is now. nullopt = keep recording where it was: the default output, for a
// moment without one (the old default went, no new one yet). An app playing several streams is
// followed on one: one that isn't paused, the newest first.
std::optional<AudioChoice> chooseCapture(const AudioTarget &target, const AudioSnapshot &snapshot);
// The drop-down lists, in the order the server gave, apps sorted by label.
AudioLists audioLists(const AudioSnapshot &snapshot);

class AudioCapture {
public:
    // Called on the capture thread with each block of samples.
    using Sink = std::function<void(std::span<const float>)>;
    // Called on the capture thread when the target opens (true) or is lost (false). Following an
    // app that isn't playing counts as open: that is silence, not a fault.
    using Status = std::function<void(bool hearing)>;
    // Called on the capture thread with the devices and apps, each time they change.
    using Listing = std::function<void(AudioLists)>;
    virtual ~AudioCapture() = default;  // stops the thread
};

using AudioCaptureFactory = std::function<std::unique_ptr<AudioCapture>(AudioTarget, AudioCapture::Sink,
                                                                          AudioCapture::Status, AudioCapture::Listing)>;

// The real thing. When the sound server can't be reached it says so and tries again every
// couple of seconds.
AudioCaptureFactory pulseCapture();
