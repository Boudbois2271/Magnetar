// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_capture.h"

#include "visualiser.h"

#include <pulse/context.h>
#include <pulse/introspect.h>
#include <pulse/proplist.h>
#include <pulse/rtclock.h>
#include <pulse/stream.h>
#include <pulse/subscribe.h>
#include <pulse/thread-mainloop.h>
#include <pulse/timeval.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <strings.h>
#include <thread>
#include <vector>

std::optional<AudioChoice> chooseCapture(const AudioTarget &target, const AudioSnapshot &snapshot)
{
    const auto sinkByName = [&](const std::string &name) {
        return std::find_if(snapshot.sinks.begin(), snapshot.sinks.end(), [&](const auto &s) { return s.name == name; });
    };
    if (target.kind == AudioTarget::Device) {
        if (target.key.empty()) {
            const auto sink = sinkByName(snapshot.defaultSink);
            if (snapshot.defaultSink.empty() || sink == snapshot.sinks.end())
                return std::nullopt;
            return AudioChoice{sink->monitor};
        }
        if (const auto sink = sinkByName(target.key); sink != snapshot.sinks.end())
            return AudioChoice{sink->monitor};
        for (const auto &source : snapshot.sources)
            if (source.name == target.key)
                return AudioChoice{source.name};
        return AudioChoice{};
    }
    const AudioSnapshot::Stream *best = nullptr;
    for (const auto &stream : snapshot.streams) {
        if (target.key.empty() || stream.key != target.key)
            continue;
        if (!best || (best->corked && !stream.corked) || (best->corked == stream.corked && stream.index > best->index))
            best = &stream;
    }
    if (!best)
        return AudioChoice{};
    for (const auto &sink : snapshot.sinks)
        if (sink.index == best->sink)
            return AudioChoice{sink.monitor, best->index};
    return AudioChoice{};
}

AudioLists audioLists(const AudioSnapshot &snapshot)
{
    AudioLists lists;
    for (const auto &sink : snapshot.sinks)
        lists.devices.push_back({sink.name, sink.description.empty() ? sink.name : sink.description});
    for (const auto &source : snapshot.sources)
        if (!source.monitor)
            lists.devices.push_back({source.name, source.description.empty() ? source.name : source.description, true});
    std::set<std::string> seen;
    for (const auto &stream : snapshot.streams)
        if (seen.insert(stream.key).second)
            lists.apps.push_back({stream.key, stream.label});
    std::stable_sort(lists.apps.begin(), lists.apps.end(), [](const auto &a, const auto &b) {
        return strcasecmp(a.label.c_str(), b.label.c_str()) < 0;
    });
    return lists;
}

namespace {

class PulseCapture;

// One connection to the sound server, its callbacks all on the mainloop's thread, one at a time.
// It reads what the server has (default output, sinks, sources, app streams) whenever it changes,
// and keeps one record stream on whatever chooseCapture says. The connection lost, `failed` is
// called and the owner starts a new one later.
class Session {
public:
    Session(AudioTarget target, AudioCapture::Sink &sink, AudioCapture::Status &status,
            AudioCapture::Listing &listing, std::function<void()> failed)
        : target_(std::move(target)), sink_(sink), status_(status), listing_(listing), failed_(std::move(failed))
    {
        loop_ = pa_threaded_mainloop_new();
        if (!loop_ || !(context_ = pa_context_new(pa_threaded_mainloop_get_api(loop_), "Magnetar"))) {
            failed_();
            return;
        }
        pa_context_set_state_callback(context_, &Session::onContextState, this);
        if (pa_context_connect(context_, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0 || pa_threaded_mainloop_start(loop_) < 0)
            failed_();
    }

    ~Session()
    {
        if (!loop_)
            return;
        pa_threaded_mainloop_stop(loop_);  // no callback runs after this
        closeStream();
        if (retry_)
            pa_threaded_mainloop_get_api(loop_)->time_free(retry_);
        if (context_) {
            pa_context_disconnect(context_);
            pa_context_unref(context_);
        }
        pa_threaded_mainloop_free(loop_);
    }

    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

private:
    static void onContextState(pa_context *c, void *self)
    {
        auto *s = static_cast<Session *>(self);
        switch (pa_context_get_state(c)) {
        case PA_CONTEXT_READY:
            pa_context_set_subscribe_callback(c, &Session::onEvent, self);
            if (pa_operation *o = pa_context_subscribe(c, pa_subscription_mask_t(PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SOURCE
                                                                                  | PA_SUBSCRIPTION_MASK_SINK_INPUT | PA_SUBSCRIPTION_MASK_SERVER),
                                                       nullptr, nullptr))
                pa_operation_unref(o);
            s->refresh();
            break;
        case PA_CONTEXT_FAILED:
        case PA_CONTEXT_TERMINATED:
            s->failed_();
            break;
        default:
            break;
        }
    }

    static void onEvent(pa_context *, pa_subscription_event_type_t, uint32_t, void *self)
    {
        static_cast<Session *>(self)->refresh();  // only the facilities subscribed to come here
    }

    // Reads everything again; an event during a read reads again once it is done.
    void refresh()
    {
        if (pending_) {
            dirty_ = true;
            return;
        }
        next_ = {};
        pending_ = 4;
        const auto run = [this](pa_operation *o) {
            if (o)
                pa_operation_unref(o);
            else
                done();
        };
        run(pa_context_get_server_info(context_, &Session::onServer, this));
        run(pa_context_get_sink_info_list(context_, &Session::onSink, this));
        run(pa_context_get_source_info_list(context_, &Session::onSource, this));
        run(pa_context_get_sink_input_info_list(context_, &Session::onStream, this));
    }

    static void onServer(pa_context *, const pa_server_info *info, void *self)
    {
        auto *s = static_cast<Session *>(self);
        if (info && info->default_sink_name)
            s->next_.defaultSink = info->default_sink_name;
        s->done();
    }

    static void onSink(pa_context *, const pa_sink_info *info, int eol, void *self)
    {
        auto *s = static_cast<Session *>(self);
        if (eol)
            return s->done();
        s->next_.sinks.push_back({info->index, info->name ? info->name : "", info->description ? info->description : "",
                                  info->monitor_source_name ? info->monitor_source_name : ""});
    }

    static void onSource(pa_context *, const pa_source_info *info, int eol, void *self)
    {
        auto *s = static_cast<Session *>(self);
        if (eol)
            return s->done();
        s->next_.sources.push_back({info->name ? info->name : "", info->description ? info->description : "",
                                    info->monitor_of_sink != PA_INVALID_INDEX});
    }

    static void onStream(pa_context *, const pa_sink_input_info *info, int eol, void *self)
    {
        auto *s = static_cast<Session *>(self);
        if (eol)
            return s->done();
        const auto prop = [&](const char *key) -> std::string {
            const char *v = info->proplist ? pa_proplist_gets(info->proplist, key) : nullptr;
            return v ? v : "";
        };
        const std::string binary = prop(PA_PROP_APPLICATION_PROCESS_BINARY), name = prop(PA_PROP_APPLICATION_NAME);
        const std::string fallback = info->name ? info->name : "";
        // By name first: every Wine game's binary is wine64-preloader.
        const std::string key = !name.empty() ? name : !binary.empty() ? binary : fallback;
        if (key.empty())
            return;
        s->next_.streams.push_back({info->index, info->sink, key, key, info->corked != 0});
    }

    void done()
    {
        if (--pending_ > 0)
            return;
        if (std::exchange(dirty_, false))
            return refresh();
        snapshot_ = std::move(next_);
        AudioLists lists = audioLists(snapshot_);
        if (!listed_ || lists != lists_) {
            listed_ = true;
            lists_ = lists;
            listing_(std::move(lists));
        }
        reconcile();
    }

    // Records where the target is now, if that isn't where it records already.
    void reconcile()
    {
        const auto want = chooseCapture(target_, snapshot_);
        // Without a stream current_ is empty: nothing to record, already said so.
        if (!want || (*want == current_ && (stream_ || reported_)))
            return;
        closeStream();
        current_ = *want;
        if (current_.source.empty()) {
            report(target_.kind == AudioTarget::App);  // an app not playing is silence
            return;
        }
        const pa_sample_spec spec{PA_SAMPLE_FLOAT32NE, Visualiser::kRate, 1};
        stream_ = pa_stream_new(context_, "Mural visualiser", &spec, nullptr);
        if (!stream_)
            return streamLost();
        if (current_.stream != AudioChoice::kNoStream)
            pa_stream_set_monitor_stream(stream_, current_.stream);
        pa_stream_set_state_callback(stream_, &Session::onStreamState, this);
        pa_stream_set_read_callback(stream_, &Session::onRead, this);
        // Small fragments, so the bars keep up with the sound.
        const std::uint32_t block = Visualiser::kHop * sizeof(float);
        const pa_buffer_attr attr{std::uint32_t(-1), std::uint32_t(-1), std::uint32_t(-1), std::uint32_t(-1), block};
        // Never moved by the server: when the target moves, the snapshot says so and this reopens.
        if (pa_stream_connect_record(stream_, current_.source.c_str(), &attr,
                                     pa_stream_flags_t(PA_STREAM_ADJUST_LATENCY | PA_STREAM_DONT_MOVE)) < 0)
            streamLost();
    }

    static void onStreamState(pa_stream *stream, void *self)
    {
        auto *s = static_cast<Session *>(self);
        switch (pa_stream_get_state(stream)) {
        case PA_STREAM_READY:
            s->report(true);
            break;
        case PA_STREAM_FAILED:
        case PA_STREAM_TERMINATED:
            s->streamLost();
            break;
        default:
            break;
        }
    }

    static void onRead(pa_stream *stream, size_t, void *self)
    {
        auto *s = static_cast<Session *>(self);
        const void *data = nullptr;
        size_t bytes = 0;
        while (pa_stream_peek(stream, &data, &bytes) >= 0 && bytes > 0) {
            const std::size_t count = bytes / sizeof(float);
            if (data) {
                const auto *samples = static_cast<const float *>(data);
                s->pending_samples_.insert(s->pending_samples_.end(), samples, samples + count);
            } else {
                s->pending_samples_.insert(s->pending_samples_.end(), count, 0.f);  // a hole: silence
            }
            pa_stream_drop(stream);
        }
        // To the visualiser in blocks of its hop, as libpulse-simple used to give them.
        std::size_t used = 0;
        while (s->pending_samples_.size() - used >= std::size_t(Visualiser::kHop)) {
            s->sink_(std::span<const float>(s->pending_samples_.data() + used, Visualiser::kHop));
            used += Visualiser::kHop;
        }
        s->pending_samples_.erase(s->pending_samples_.begin(), s->pending_samples_.begin() + std::ptrdiff_t(used));
    }

    // The stream broke (its device went, the server refused it): says so and looks again in a
    // couple of seconds, unless an event comes first.
    void streamLost()
    {
        closeStream();
        current_ = {};
        report(false);
        if (!retry_)
            retry_ = pa_context_rttime_new(context_, pa_rtclock_now() + 2 * PA_USEC_PER_SEC, &Session::onRetry, this);
    }

    static void onRetry(pa_mainloop_api *api, pa_time_event *event, const struct timeval *, void *self)
    {
        auto *s = static_cast<Session *>(self);
        api->time_free(event);
        s->retry_ = nullptr;
        s->refresh();
    }

    void closeStream()
    {
        if (!stream_)
            return;
        pa_stream_set_state_callback(stream_, nullptr, nullptr);
        pa_stream_set_read_callback(stream_, nullptr, nullptr);
        pa_stream_disconnect(stream_);
        pa_stream_unref(stream_);
        stream_ = nullptr;
        pending_samples_.clear();
    }

    void report(bool hearing)
    {
        if (reported_ && hearing == hearing_)
            return;
        reported_ = true;
        hearing_ = hearing;
        status_(hearing);
    }

    AudioTarget target_;
    AudioCapture::Sink &sink_;
    AudioCapture::Status &status_;
    AudioCapture::Listing &listing_;
    std::function<void()> failed_;
    pa_threaded_mainloop *loop_ = nullptr;
    pa_context *context_ = nullptr;
    pa_stream *stream_ = nullptr;
    pa_time_event *retry_ = nullptr;
    int pending_ = 0;     // reads not answered yet
    bool dirty_ = false;  // an event came during them
    AudioSnapshot next_, snapshot_;
    AudioLists lists_;
    bool listed_ = false;
    AudioChoice current_;  // where the stream records
    bool reported_ = false, hearing_ = false;
    std::vector<float> pending_samples_;
};

class PulseCapture : public AudioCapture {
public:
    PulseCapture(AudioTarget target, Sink sink, Status status, Listing listing)
        : target_(std::move(target)), sink_(std::move(sink)), status_(std::move(status)), listing_(std::move(listing)),
          thread_([this] { run(); })
    {
    }

    ~PulseCapture() override
    {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }

private:
    void run()
    {
        while (true) {
            {
                {
                    std::lock_guard lock(mutex_);
                    failed_ = false;
                }
                Session session(target_, sink_, status_, listing_, [this] {
                    {
                        std::lock_guard lock(mutex_);
                        failed_ = true;
                    }
                    wake_.notify_all();
                });
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] { return stop_ || failed_; });
                if (stop_)
                    return;
            }
            status_(false);
            std::unique_lock lock(mutex_);
            if (wake_.wait_for(lock, std::chrono::seconds(2), [this] { return stop_; }))
                return;
        }
    }

    AudioTarget target_;
    Sink sink_;
    Status status_;
    Listing listing_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    bool failed_ = false;  // the session lost the server
    std::thread thread_;  // last, so it starts after everything it uses exists
};

}  // namespace

AudioCaptureFactory pulseCapture()
{
    return [](AudioTarget target, AudioCapture::Sink sink, AudioCapture::Status status,
              AudioCapture::Listing listing) -> std::unique_ptr<AudioCapture> {
        return std::make_unique<PulseCapture>(std::move(target), std::move(sink), std::move(status), std::move(listing));
    };
}
