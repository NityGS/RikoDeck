#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace UiSound
{
enum class Cue {
    Question,
    Warning,
    Error,
    Information,
    Message,
    Success,
    Failure,
    Login,
};

// Silence prepended to every cue. PipeWire may drop the first ~100-180 ms of a freshly
// started stream (graph wake-up / suspended sink resume / link race); the Ocean cues only
// have ~65-95 ms of natural silence, so without padding the cut lands mid-waveform.
constexpr int kLeadInMs = 200;
// First-run login cue often plays while the audio sink is still SUSPENDED right after launch.
constexpr int kLoginLeadInMs = 260;

QString cueFileName(Cue cue);
QString fallbackCueFileName(Cue cue);
int leadInMsFor(Cue cue);
QString resolveSoundPath(const QString &fileName, const QStringList &extraDataDirs = {});
QString resolveCuePath(Cue cue, const QStringList &extraDataDirs = {});

// Builds a 32-bit float WAV with `leadInMs` of digital silence before the given samples.
QByteArray buildLeadInWav(const QVector<float> &interleaved, int channels, int sampleRate, int leadInMs);

// Decodes `sourcePath` (via the system libsndfile, loaded at runtime) and writes a padded WAV
// into `cacheDir`. Reuses an up-to-date cached file. Returns the padded path, or empty on failure.
QString preparePaddedCue(const QString &sourcePath, const QString &cacheDir, int leadInMs = kLeadInMs);

void setMuted(bool muted);
bool isMuted();
void clearCachedPaths();
void preload();
void shutdown();
void play(Cue cue, bool triggerPreload = true);
}
