// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_capture.h"

#include "visualiser.h"

#include <pulse/context.h>
#include <pulse/error.h>
#include <pulse/introspect.h>
#include <pulse/simple.h>
#include <pulse/subscribe.h>
#include <pulse/thread-mainloop.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace {

// Calls `changed` (on a thread of its own) when the default output stops being the sink it was
// when the watch started. libpulse-simple can't say this, so a context of the async API listens
// to the server's events (PA_SUBSCRIPTION_MASK_SERVER: its defaults changed) and reads the
// default sink's name each time. No server: nothing happens, the capture's own retry covers it.
class DefaultSinkWatch {
public:
    explicit DefaultSinkWatch(std::function<void()> changed) : changed_(std::move(changed))
    {
        loop_ = pa_threaded_mainloop_new();
        if (!loop_)
            return;
        context_ = pa_context_new(pa_threaded_mainloop_get_api(loop_), "Magnetar");
        if (!context_)
            return;
        pa_context_set_state_callback(context_, &DefaultSinkWatch::onState, this);
        if (pa_context_connect(context_, nullptr, PA_CONTEXT_NOFLAGS, nullptr) >= 0)
            pa_threaded_mainloop_start(loop_);
    }

    ~DefaultSinkWatch()
    {
        if (!loop_)
            return;
        pa_threaded_mainloop_stop(loop_);  // no callback runs after this
        if (context_) {
            pa_context_disconnect(context_);
            pa_context_unref(context_);
        }
        pa_threaded_mainloop_free(loop_);
    }

    DefaultSinkWatch(const DefaultSinkWatch &) = delete;
    DefaultSinkWatch &operator=(const DefaultSinkWatch &) = delete;

private:
    // The callbacks below run on the mainloop's thread, one at a time.
    static void onState(pa_context *c, void *self)
    {
        if (pa_context_get_state(c) != PA_CONTEXT_READY)
            return;
        pa_context_set_subscribe_callback(c, &DefaultSinkWatch::onEvent, self);
        if (pa_operation *o = pa_context_subscribe(c, PA_SUBSCRIPTION_MASK_SERVER, nullptr, nullptr))
            pa_operation_unref(o);
        askDefault(c, self);  // the sink the capture opened on
    }

    static void onEvent(pa_context *c, pa_subscription_event_type_t type, uint32_t, void *self)
    {
        if ((type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) == PA_SUBSCRIPTION_EVENT_SERVER)
            askDefault(c, self);
    }

    static void askDefault(pa_context *c, void *self)
    {
        if (pa_operation *o = pa_context_get_server_info(c, &DefaultSinkWatch::onServerInfo, self))
            pa_operation_unref(o);
    }

    static void onServerInfo(pa_context *, const pa_server_info *info, void *self)
    {
        auto *watch = static_cast<DefaultSinkWatch *>(self);
        if (info && watch->follower_.update(info->default_sink_name ? info->default_sink_name : ""))
            watch->changed_();
    }

    std::function<void()> changed_;
    DefaultSinkFollower follower_;
    pa_threaded_mainloop *loop_ = nullptr;
    pa_context *context_ = nullptr;
};

class PulseCapture : public AudioCapture {
public:
    PulseCapture(Sink sink, Status status) : sink_(std::move(sink)), status_(std::move(status)), thread_([this] { run(); }) {}

    ~PulseCapture() override
    {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();  // a read returns within one block (~21 ms)
    }

private:
    void run()
    {
        const pa_sample_spec spec{PA_SAMPLE_FLOAT32NE, Visualiser::kRate, 1};
        // Small fragments, so the bars keep up with the sound and stopping is quick.
        const std::uint32_t block = Visualiser::kHop * sizeof(float);
        const pa_buffer_attr attr{std::uint32_t(-1), std::uint32_t(-1), std::uint32_t(-1), std::uint32_t(-1), block};
        std::vector<float> buffer(Visualiser::kHop);
        while (!stopping()) {
            int error = 0;
            reopen_ = false;
            pa_simple *s = pa_simple_new(nullptr, "Magnetar", PA_STREAM_RECORD, "@DEFAULT_MONITOR@",
                                         "Mural visualiser", &spec, nullptr, &attr, &error);
            if (s) {
                status_(true);
                {
                    // @DEFAULT_MONITOR@ is resolved once, here: another default output reopens.
                    DefaultSinkWatch watch([this] { reopen_ = true; });
                    while (!stopping() && !reopen_ && pa_simple_read(s, buffer.data(), block, &error) >= 0)
                        sink_(buffer);
                }
                pa_simple_free(s);
            }
            if (stopping())
                return;
            if (reopen_)
                continue;  // on the new default output at once, still hearing
            status_(false);
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::seconds(2), [this] { return stop_; });
        }
    }

    bool stopping()
    {
        std::lock_guard lock(mutex_);
        return stop_;
    }

    Sink sink_;
    Status status_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::atomic<bool> reopen_ = false;  // the default output changed: set by the watch's thread
    std::thread thread_;  // last, so it starts after everything it uses exists
};

}  // namespace

AudioCaptureFactory pulseCapture()
{
    return [](AudioCapture::Sink sink, AudioCapture::Status status) -> std::unique_ptr<AudioCapture> {
        return std::make_unique<PulseCapture>(std::move(sink), std::move(status));
    };
}
