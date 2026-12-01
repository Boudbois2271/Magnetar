// SPDX-License-Identifier: GPL-3.0-or-later
// The Mural audio visualiser, for QML as `mural`: while on, what the desktop plays lights the
// board as spectrum bars (Mural frames, 08 04, streamed by the device worker between actions).
// Nothing is stored on the board: when it stops (off, or the app quits) the board goes back to
// its own effect. The settings are app preferences, kept in the settings file (QSettings), on/off
// included, so the visualiser comes back with the app. The board shows Mural frames as sent, so
// the bars follow its brightness (Lighting): dimmer with it, dark with the lights off. The
// background has its own brightness, but goes dark with the lights off too.
// A board without Mural frames but with an on-board music visualiser (the TAC75 HE v1) gets the
// bars as band levels instead (bandLevels(), Board::streamBands) and draws them itself, in its
// own rainbow: colour and background don't apply there.
#pragma once

#include "audio_capture.h"
#include "visualiser.h"

#include <QObject>
#include <QSettings>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <memory>

class Backend;

class MuralController : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool on READ on WRITE setOn NOTIFY settingsChanged)
    Q_PROPERTY(bool rainbow READ rainbow WRITE setRainbow NOTIFY settingsChanged)
    Q_PROPERTY(QString color READ color WRITE setColor NOTIFY settingsChanged)
    // Under the bars: every key this colour at this brightness (0…maxBrightness, the board's
    // scale), where no bar lights it.
    Q_PROPERTY(bool background READ background WRITE setBackground NOTIFY settingsChanged)
    Q_PROPERTY(QString backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY settingsChanged)
    Q_PROPERTY(int backgroundBrightness READ backgroundBrightness WRITE setBackgroundBrightness NOTIFY settingsChanged)
    // The desktop's audio is open (false while off, or when the sound server can't be reached).
    Q_PROPERTY(bool hearing READ hearing NOTIFY hearingChanged)
    // What is being sent: key id (string) → "#rrggbb", every key while on, empty while off.
    Q_PROPERTY(QVariantMap colors READ colors NOTIFY colorsChanged)
    // The spectrum the bars come from: Visualiser::kBands heights, 0…1 (1 = all six rows), low
    // notes first; empty while off. Not dimmed by the board's brightness. Follows every new
    // spectrum (~47 a second), not the preview's tick.
    Q_PROPERTY(QVariantList levels READ levels NOTIFY levelsChanged)
    // The app draws that spectrum as a curve over its keyboard drawings (nothing sent).
    Q_PROPERTY(bool curve READ curve WRITE setCurve NOTIFY settingsChanged)
    // What it listens to: an audio device (false) or an app's sound (true), each with its own
    // choice, kept in the settings file.
    Q_PROPERTY(bool followApp READ followApp WRITE setFollowApp NOTIFY settingsChanged)
    // The choices for that kind: [{key, label, input}] (input: a device that records). Devices start with the default output (key "",
    // the page names it); the saved choice is listed even while it isn't there (unplugged, the
    // app not playing). Filled while on, as the sound server reports them.
    Q_PROPERTY(QVariantList sources READ sources NOTIFY sourcesChanged)
    // The saved choice's place in `sources`; -1 = no app chosen yet.
    Q_PROPERTY(int sourceIndex READ sourceIndex NOTIFY sourcesChanged)

public:
    MuralController(Backend &backend, const QString &settingsFile, AudioCaptureFactory audio = pulseCapture(),
                    QObject *parent = nullptr);
    ~MuralController() override;

    bool on() const { return m_on; }
    void setOn(bool on);
    // An effect as the Lighting page lists them (and as effect keys send them): 0–19 the board's,
    // which stops the visualiser, 20 the visualiser.
    void selectEffect(int effect);
    bool rainbow() const { return m_settings.rainbow; }
    void setRainbow(bool on);
    QString color() const;
    void setColor(const QString &color);  // ignored if it isn't a colour
    bool background() const { return m_settings.background; }
    void setBackground(bool on);
    QString backgroundColor() const;
    void setBackgroundColor(const QString &color);  // ignored if it isn't a colour
    int backgroundBrightness() const { return m_backgroundBrightness; }
    void setBackgroundBrightness(int level);  // clamped to 0…maxBrightness
    bool hearing() const { return m_hearing; }
    QVariantMap colors() const { return m_colors; }
    QVariantList levels() const { return m_levels; }
    bool curve() const { return m_curve; }
    void setCurve(bool on);
    bool followApp() const { return m_target.kind == AudioTarget::App; }
    void setFollowApp(bool on);
    QVariantList sources() const;
    int sourceIndex() const;
    Q_INVOKABLE void chooseSource(int index);  // an index in `sources`

    // How often the page's preview follows, and how long without samples counts as silence
    // (a suspended output sends none).
    static constexpr int kTickMs = 50;
    static constexpr int kSilentAfterMs = 150;

signals:
    void settingsChanged();
    void hearingChanged();
    void colorsChanged();
    void levelsChanged();
    void sourcesChanged();

private:
    struct Shared;
    void apply();  // starts or stops capture and streaming to match m_on
    void startCapture();  // (again) on m_target
    std::vector<AudioSource> choices() const;  // `sources`, as AudioSource
    void changed();  // stores the settings and hands them to the visualiser
    void tick();
    void updateLevels();  // the visualiser's levels into m_levels
    void followBoard();  // the board's brightness into the colours
    int maxLevel() const;  // the board's brightness scale, at least 1
    // m_settings as the board shows them (an on-board visualiser has its own colours).
    VisualiserSettings shownSettings() const;

    Backend &m_backend;
    AudioCaptureFactory m_audio;
    QSettings m_file;
    bool m_on = false;
    VisualiserSettings m_settings;
    int m_backgroundBrightness = 10;  // m_settings.backgroundLevel on the board's scale
    bool m_hearing = false;
    QVariantMap m_colors;
    QVariantList m_levels;
    bool m_curve = true;
    AudioTarget m_target;          // what the capture follows
    AudioSource m_device, m_app;   // the saved choice of each kind, with its label
    AudioLists m_lists;            // what the sound server has now
    double m_brightness = 1;
    unsigned m_shown = 0;  // sequence number of the colours in m_colors
    QTimer m_tick;
    std::shared_ptr<Shared> m_shared;     // with the capture thread and the device worker
    std::unique_ptr<AudioCapture> m_capture;  // last: stopped first
};
