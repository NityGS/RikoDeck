#include "uisound.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLibrary>
#include <QMetaObject>
#include <QPointer>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QtEndian>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <utility>

namespace UiSound
{
namespace
{
// Short interactive UI cues uploaded to PulseAudio/PipeWire sample cache for instant replay.
// Cue::Login is intentionally excluded: it only plays once on first launch and streams directly
// via paplay/pw-play so a suspended PipeWire sink wakes cleanly instead of dropping scache IPC.
constexpr Cue kPreloadCues[] = {
    Cue::Question,
    Cue::Warning,
    Cue::Error,
    Cue::Information,
    Cue::Message,
    Cue::Success,
    Cue::Failure,
};

struct PreloadState {
    bool preloadStarted = false;
    bool preloadAttempted = false;
    bool muted = false;
    std::atomic<bool> shuttingDown{false};
    std::atomic<quint64> cacheGeneration{0};
    QPointer<QCoreApplication> quitHookApp;
    QPointer<QThread> prepThread;
    QVector<QPointer<QProcess>> activeProcesses;
    QHash<int, QString> sampleNames;
    QHash<int, QString> playablePaths;
};

PreloadState &preloadState()
{
    static PreloadState state;
    return state;
}

bool isShuttingDown()
{
    return QCoreApplication::closingDown()
        || preloadState().shuttingDown.load(std::memory_order_relaxed)
        || !QCoreApplication::instance();
}

void ensureQuitHook()
{
    QCoreApplication *app = QCoreApplication::instance();
    if (!app) {
        return;
    }
    PreloadState &state = preloadState();
    if (state.quitHookApp != app) {
        state.quitHookApp = app;
        state.shuttingDown.store(false, std::memory_order_relaxed);
        QObject::connect(app, &QCoreApplication::aboutToQuit, app, []() {
            shutdown();
        });
    }
}

void trackProcess(QProcess *process)
{
    if (!process) {
        return;
    }
    PreloadState &state = preloadState();
    state.activeProcesses.append(process);
    QObject::connect(process, &QObject::destroyed, process, [process]() {
        preloadState().activeProcesses.removeAll(process);
    });
}

QStringList soundDataDirs(const QStringList &extraDataDirs)
{
    QStringList roots;
    auto appendRoot = [&roots](const QString &dir) {
        if (dir.trimmed().isEmpty()) {
            return;
        }
        const QString clean = QDir::cleanPath(dir);
        if (!roots.contains(clean)) {
            roots.append(clean);
        }
    };

    for (const QString &dir : extraDataDirs) {
        appendRoot(dir);
    }

    const QString appDir = qEnvironmentVariable("APPDIR");
    if (!appDir.isEmpty()) {
        appendRoot(appDir + QStringLiteral("/usr/share"));
    }

    const QString xdgDataDirs = QString::fromLocal8Bit(qgetenv("XDG_DATA_DIRS"));
    const QStringList parsedDirs = xdgDataDirs.isEmpty()
        ? QStringList{QStringLiteral("/usr/local/share"), QStringLiteral("/usr/share")}
        : xdgDataDirs.split(QLatin1Char(':'), Qt::SkipEmptyParts);
    for (const QString &dir : parsedDirs) {
        appendRoot(dir);
    }

    appendRoot(QStringLiteral("/usr/local/share"));
    appendRoot(QStringLiteral("/usr/share"));
    return roots;
}

const QString &pactlExecutable()
{
    static const QString executable = QStandardPaths::findExecutable(QStringLiteral("pactl"));
    return executable;
}

QString sampleNameFor(Cue cue)
{
    QString base = cueFileName(cue);
    if (base.endsWith(QStringLiteral(".oga"))) {
        base.chop(4);
    }
    return QStringLiteral("nexoid-ui-") + base;
}

// Minimal runtime binding to libsndfile (mirrors stable SF_INFO ABI).
struct SfInfo {
    std::int64_t frames = 0;
    int samplerate = 0;
    int channels = 0;
    int format = 0;
    int sections = 0;
    int seekable = 0;
};

struct SndfileApi {
    using SfOpen = void *(*)(const char *, int, SfInfo *);
    using SfReadfFloat = std::int64_t (*)(void *, float *, std::int64_t);
    using SfClose = int (*)(void *);

    QLibrary lib{QStringLiteral("sndfile"), 1};
    SfOpen sfOpen = nullptr;
    SfReadfFloat sfReadfFloat = nullptr;
    SfClose sfClose = nullptr;
    bool ok = false;

    SndfileApi()
    {
        if (lib.load()) {
            sfOpen = reinterpret_cast<SfOpen>(lib.resolve("sf_open"));
            sfReadfFloat = reinterpret_cast<SfReadfFloat>(lib.resolve("sf_readf_float"));
            sfClose = reinterpret_cast<SfClose>(lib.resolve("sf_close"));
            ok = (sfOpen != nullptr && sfReadfFloat != nullptr && sfClose != nullptr);
        }
    }
};

bool decodeWithSndfile(const QString &path, QVector<float> *interleaved, int *channels, int *sampleRate)
{
    constexpr int kSfmRead = 0x10;
    constexpr std::int64_t kChunkFrames = 4096;
    constexpr int kMaxSeconds = 10;

    static SndfileApi api;
    if (!api.ok) {
        return false;
    }

    SfInfo info;
    void *handle = api.sfOpen(QFile::encodeName(path).constData(), kSfmRead, &info);
    if (!handle) {
        return false;
    }
    if (info.channels < 1 || info.channels > 8 || info.samplerate < 8000 || info.samplerate > 384000) {
        api.sfClose(handle);
        return false;
    }

    const std::int64_t maxFrames = std::int64_t(info.samplerate) * kMaxSeconds;
    QVector<float> out;
    out.reserve(int(qMin<std::int64_t>(info.frames > 0 ? info.frames : kChunkFrames, maxFrames)) * info.channels);
    QVector<float> chunk(int(kChunkFrames) * info.channels);
    std::int64_t total = 0;
    while (total < maxFrames) {
        const std::int64_t want = qMin(kChunkFrames, maxFrames - total);
        const std::int64_t got = api.sfReadfFloat(handle, chunk.data(), want);
        if (got <= 0) {
            break;
        }
        const qsizetype count = static_cast<qsizetype>(got) * info.channels;
        const qsizetype prev = out.size();
        out.resize(prev + count);
        std::memcpy(out.data() + prev, chunk.constData(), static_cast<std::size_t>(count) * sizeof(float));
        total += got;
    }
    api.sfClose(handle);
    if (out.isEmpty()) {
        return false;
    }

    *interleaved = std::move(out);
    *channels = info.channels;
    *sampleRate = info.samplerate;
    return true;
}

QString paddedCacheDir()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (base.isEmpty()) {
        return {};
    }
    return base + QStringLiteral("/nexoid/sounds");
}

QString playablePathFor(Cue cue)
{
    PreloadState &state = preloadState();
    const int key = static_cast<int>(cue);
    const auto it = state.playablePaths.constFind(key);
    if (it != state.playablePaths.constEnd()) {
        return it.value();
    }

    const QString source = resolveCuePath(cue);
    QString playable = source;
    if (!source.isEmpty()) {
        const QString cacheDir = paddedCacheDir();
        if (!cacheDir.isEmpty()) {
            const QString padded = preparePaddedCue(source, cacheDir, leadInMsFor(cue));
            if (!padded.isEmpty()) {
                playable = padded;
            }
        }
    }
    if (!playable.isEmpty()) {
        state.playablePaths.insert(key, playable);
    }
    return playable;
}

struct PlayerCandidate {
    QString executable;
    QStringList args;
};

void runPlayerChain(const QVector<PlayerCandidate> &candidates, int index)
{
    if (index < 0 || index >= candidates.size() || isShuttingDown()) {
        return;
    }
    ensureQuitHook();
    const PlayerCandidate &cand = candidates.at(index);
    auto *process = new QProcess(QCoreApplication::instance());
    trackProcess(process);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardOutputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());

    auto handled = std::make_shared<bool>(false);
    auto advance = [process, candidates, index, handled](bool shouldFallback) {
        if (*handled) {
            return;
        }
        *handled = true;
        process->deleteLater();
        if (shouldFallback && !isShuttingDown()) {
            runPlayerChain(candidates, index + 1);
        }
    };

    QObject::connect(process, &QProcess::finished, process,
                     [advance](int exitCode, QProcess::ExitStatus status) {
                         const bool shouldFallback = (status == QProcess::NormalExit && exitCode != 0);
                         advance(shouldFallback);
                     });
    QObject::connect(process, &QProcess::errorOccurred, process,
                     [advance](QProcess::ProcessError error) {
                         if (error == QProcess::FailedToStart) {
                             advance(true);
                         }
                     });
    process->start(cand.executable, cand.args);
}

void playDirect(Cue cue)
{
    const QString soundPath = playablePathFor(cue);
    if (soundPath.isEmpty()) {
        return;
    }

    static const QString paplay = QStandardPaths::findExecutable(QStringLiteral("paplay"));
    static const QString pwPlay = QStandardPaths::findExecutable(QStringLiteral("pw-play"));
    static const QString ffplay = QStandardPaths::findExecutable(QStringLiteral("ffplay"));
    static const QString canberra = QStandardPaths::findExecutable(QStringLiteral("canberra-gtk-play"));

    QVector<PlayerCandidate> candidates;
    candidates.reserve(4);
    if (!paplay.isEmpty()) {
        candidates.append({paplay, {QStringLiteral("--client-name=Nexoid"), soundPath}});
    }
    if (!pwPlay.isEmpty()) {
        candidates.append({pwPlay, {soundPath}});
    }
    if (!ffplay.isEmpty()) {
        candidates.append({ffplay,
                           {QStringLiteral("-nodisp"), QStringLiteral("-autoexit"),
                            QStringLiteral("-loglevel"), QStringLiteral("quiet"), soundPath}});
    }
    if (!canberra.isEmpty()) {
        candidates.append({canberra, {QStringLiteral("-f"), soundPath}});
    }

    runPlayerChain(candidates, 0);
}

void playCachedSample(const QString &pactl, const QString &sampleName, Cue cue)
{
    if (isShuttingDown()) {
        return;
    }
    ensureQuitHook();
    auto *process = new QProcess(QCoreApplication::instance());
    trackProcess(process);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardOutputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());

    auto handled = std::make_shared<bool>(false);
    auto finish = [process, cue, handled](bool shouldFallback) {
        if (*handled) {
            return;
        }
        *handled = true;
        if (shouldFallback && !isShuttingDown()) {
            preloadState().sampleNames.remove(static_cast<int>(cue));
            playDirect(cue);
        }
        process->deleteLater();
    };

    QObject::connect(process, &QProcess::finished, process,
                     [finish](int exitCode, QProcess::ExitStatus status) {
                         const bool shouldFallback = (status == QProcess::NormalExit && exitCode != 0);
                         finish(shouldFallback);
                     });
    QObject::connect(process, &QProcess::errorOccurred, process,
                     [finish](QProcess::ProcessError error) {
                         if (error == QProcess::FailedToStart) {
                             finish(true);
                         }
                     });
    process->start(pactl, {QStringLiteral("play-sample"), sampleName});
}

void uploadNextAsync(int index, const std::shared_ptr<int> &uploadedCount)
{
    PreloadState &state = preloadState();
    constexpr int kCount = static_cast<int>(std::size(kPreloadCues));
    if (index >= kCount || isShuttingDown()) {
        state.preloadStarted = false;
        state.preloadAttempted = true;
        return;
    }

    const QString &pactl = pactlExecutable();
    if (pactl.isEmpty()) {
        state.preloadStarted = false;
        state.preloadAttempted = true;
        return;
    }

    const Cue cue = kPreloadCues[index];
    const QString soundPath = playablePathFor(cue);
    if (soundPath.isEmpty()) {
        uploadNextAsync(index + 1, uploadedCount);
        return;
    }

    const QString sampleName = sampleNameFor(cue);
    auto *process = new QProcess(QCoreApplication::instance());
    trackProcess(process);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardOutputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());

    auto handled = std::make_shared<bool>(false);
    auto finish = [process, cue, sampleName, index, uploadedCount, handled](bool ok) {
        if (*handled) {
            return;
        }
        *handled = true;
        if (ok) {
            preloadState().sampleNames.insert(static_cast<int>(cue), sampleName);
            ++(*uploadedCount);
        }
        process->deleteLater();
        if (!isShuttingDown()) {
            uploadNextAsync(index + 1, uploadedCount);
        }
    };

    QObject::connect(process, &QProcess::finished, process,
                     [finish](int exitCode, QProcess::ExitStatus status) {
                         finish(status == QProcess::NormalExit && exitCode == 0);
                     });
    QObject::connect(process, &QProcess::errorOccurred, process,
                     [finish](QProcess::ProcessError error) {
                         if (error == QProcess::FailedToStart) {
                             finish(false);
                         }
                     });
    process->start(pactl, {QStringLiteral("upload-sample"), soundPath, sampleName});
}
} // namespace

QString cueFileName(Cue cue)
{
    switch (cue) {
    case Cue::Question:
        return QStringLiteral("dialog-question.oga");
    case Cue::Warning:
        return QStringLiteral("dialog-warning.oga");
    case Cue::Error:
        return QStringLiteral("dialog-error.oga");
    case Cue::Information:
        return QStringLiteral("dialog-information.oga");
    case Cue::Message:
        return QStringLiteral("message-new-instant.oga");
    case Cue::Success:
        return QStringLiteral("completion-success.oga");
    case Cue::Failure:
        return QStringLiteral("completion-fail.oga");
    case Cue::Login:
        return QStringLiteral("desktop-login.oga");
    }
    return {};
}

QString fallbackCueFileName(Cue cue)
{
    switch (cue) {
    case Cue::Question:
        return QStringLiteral("window-question.oga");
    case Cue::Success:
        return QStringLiteral("complete.oga");
    case Cue::Failure:
        return QStringLiteral("dialog-error.oga");
    case Cue::Login:
        return QStringLiteral("service-login.oga");
    case Cue::Warning:
    case Cue::Error:
    case Cue::Information:
    case Cue::Message:
        return {};
    }
    return {};
}

int leadInMsFor(Cue cue)
{
    return cue == Cue::Login ? kLoginLeadInMs : kLeadInMs;
}

QString resolveSoundPath(const QString &fileName, const QStringList &extraDataDirs)
{
    if (fileName.isEmpty() || QFileInfo(fileName).fileName() != fileName) {
        return {};
    }

    const QStringList roots = soundDataDirs(extraDataDirs);
    const QStringList themes = {QStringLiteral("ocean"), QStringLiteral("freedesktop")};
    for (const QString &theme : themes) {
        for (const QString &root : roots) {
            const QString candidate = QDir(root).filePath(
                QStringLiteral("sounds/%1/stereo/%2").arg(theme, fileName));
            const QFileInfo info(candidate);
            if (info.exists() && info.isFile()) {
                return info.absoluteFilePath();
            }
        }
    }
    return {};
}

QString resolveCuePath(Cue cue, const QStringList &extraDataDirs)
{
    const QString primary = resolveSoundPath(cueFileName(cue), extraDataDirs);
    if (!primary.isEmpty()) {
        return primary;
    }
    const QString fallback = fallbackCueFileName(cue);
    if (!fallback.isEmpty()) {
        return resolveSoundPath(fallback, extraDataDirs);
    }
    return {};
}

QByteArray buildLeadInWav(const QVector<float> &interleaved, int channels, int sampleRate, int leadInMs)
{
    if (channels < 1 || sampleRate < 1 || leadInMs < 0) {
        return {};
    }
    const qint64 padSamples = qint64(sampleRate) * leadInMs / 1000 * channels;
    const qint64 padBytes = padSamples * qint64(sizeof(float));
    const qint64 dataBytes = (padSamples + interleaved.size()) * qint64(sizeof(float));
    if (dataBytes > 0x7fff0000) {
        return {};
    }

    QByteArray wav;
    wav.reserve(int(44 + dataBytes));
    auto put32 = [&wav](quint32 v) {
        const quint32 le = qToLittleEndian(v);
        wav.append(reinterpret_cast<const char *>(&le), 4);
    };
    auto put16 = [&wav](quint16 v) {
        const quint16 le = qToLittleEndian(v);
        wav.append(reinterpret_cast<const char *>(&le), 2);
    };

    wav.append("RIFF", 4);
    put32(quint32(36 + dataBytes));
    wav.append("WAVE", 4);
    wav.append("fmt ", 4);
    put32(16);
    put16(3); // WAVE_FORMAT_IEEE_FLOAT
    put16(quint16(channels));
    put32(quint32(sampleRate));
    put32(quint32(sampleRate * channels * 4));
    put16(quint16(channels * 4));
    put16(32);
    wav.append("data", 4);
    put32(quint32(dataBytes));

    if (padBytes > 0) {
        wav.append(int(padBytes), '\0');
    }
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    if (!interleaved.isEmpty()) {
        wav.append(reinterpret_cast<const char *>(interleaved.constData()),
                   int(interleaved.size() * qint64(sizeof(float))));
    }
#else
    for (float sample : interleaved) {
        quint32 bits;
        std::memcpy(&bits, &sample, sizeof(bits));
        put32(bits);
    }
#endif
    return wav;
}

QString preparePaddedCue(const QString &sourcePath, const QString &cacheDir, int leadInMs)
{
    const QFileInfo source(sourcePath);
    if (!source.isFile() || cacheDir.isEmpty()) {
        return {};
    }

    const QString target = QDir(cacheDir).filePath(
        QStringLiteral("%1-lead%2ms.wav").arg(source.completeBaseName()).arg(leadInMs));
    const QFileInfo cached(target);
    if (cached.isFile() && cached.size() > 44 && cached.lastModified() >= source.lastModified()) {
        return cached.absoluteFilePath();
    }

    QVector<float> samples;
    int channels = 0;
    int sampleRate = 0;
    if (!decodeWithSndfile(source.absoluteFilePath(), &samples, &channels, &sampleRate)) {
        return {};
    }
    const QByteArray wav = buildLeadInWav(samples, channels, sampleRate, leadInMs);
    if (wav.isEmpty() || !QDir().mkpath(cacheDir)) {
        return {};
    }

    QSaveFile out(target);
    if (!out.open(QIODevice::WriteOnly) || out.write(wav) != wav.size() || !out.commit()) {
        return {};
    }
    return QFileInfo(target).absoluteFilePath();
}

void preload()
{
    PreloadState &state = preloadState();
    if (state.preloadAttempted || state.preloadStarted || state.muted) {
        return;
    }

    if (pactlExecutable().isEmpty()) {
        state.preloadAttempted = true;
        return;
    }

    QCoreApplication *app = QCoreApplication::instance();
    if (!app) {
        return;
    }

    state.preloadStarted = true;
    const QString cacheDir = paddedCacheDir();
    const quint64 gen = state.cacheGeneration.load(std::memory_order_relaxed);
    QPointer<QCoreApplication> appGuard(app);

    // Decode/pad any uncached cues off the GUI thread, then upload samples asynchronously via pactl.
    QThread *prepThread = QThread::create([appGuard, cacheDir, gen]() {
        QHash<int, QString> prepared;
        for (const Cue cue : kPreloadCues) {
            if (!appGuard || preloadState().cacheGeneration.load(std::memory_order_relaxed) != gen) {
                return;
            }
            const QString source = resolveCuePath(cue);
            QString playable = source;
            if (!source.isEmpty() && !cacheDir.isEmpty()) {
                const QString padded = preparePaddedCue(source, cacheDir, kLeadInMs);
                if (!padded.isEmpty()) {
                    playable = padded;
                }
            }
            if (!playable.isEmpty()) {
                prepared.insert(static_cast<int>(cue), playable);
            }
        }
        if (!appGuard) {
            return;
        }
        QMetaObject::invokeMethod(
            appGuard,
            [prepared = std::move(prepared), gen]() {
                PreloadState &st = preloadState();
                if (st.cacheGeneration.load(std::memory_order_relaxed) != gen) {
                    st.preloadStarted = false;
                    return;
                }
                for (auto it = prepared.constBegin(); it != prepared.constEnd(); ++it) {
                    st.playablePaths.insert(it.key(), it.value());
                }
                if (st.muted) {
                    st.preloadStarted = false;
                    return;
                }
                uploadNextAsync(0, std::make_shared<int>(0));
            },
            Qt::QueuedConnection);
    });
    state.prepThread = prepThread;
    QObject::connect(prepThread, &QThread::finished, prepThread, &QObject::deleteLater);
    QObject::connect(app, &QCoreApplication::aboutToQuit, app, []() {
        PreloadState &st = preloadState();
        st.cacheGeneration.fetch_add(1, std::memory_order_relaxed);
        if (st.prepThread && st.prepThread->isRunning()) {
            st.prepThread->wait(1500);
        }
    });
    prepThread->start();
}

void setMuted(bool muted)
{
    preloadState().muted = muted;
}

bool isMuted()
{
    return preloadState().muted;
}

void clearCachedPaths()
{
    PreloadState &st = preloadState();
    st.cacheGeneration.fetch_add(1, std::memory_order_relaxed);
    st.playablePaths.clear();
    st.sampleNames.clear();
    st.preloadStarted = false;
    st.preloadAttempted = false;
}

void shutdown()
{
    PreloadState &st = preloadState();
    st.shuttingDown.store(true, std::memory_order_relaxed);
    st.cacheGeneration.fetch_add(1, std::memory_order_relaxed);
    const QVector<QPointer<QProcess>> procs = st.activeProcesses;
    st.activeProcesses.clear();
    for (const QPointer<QProcess> &proc : procs) {
        if (!proc) {
            continue;
        }
        proc->blockSignals(true);
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(300);
        }
        proc->deleteLater();
    }
    if (st.prepThread && st.prepThread->isRunning()) {
        st.prepThread->wait(1500);
    }
}

void play(Cue cue, bool triggerPreload)
{
    ensureQuitHook();
    PreloadState &state = preloadState();
    if (state.muted || isShuttingDown()) {
        return;
    }

    // Stream the first-launch login chime directly so PipeWire wakes a suspended sink cleanly
    // instead of risking silent drops in pipewire-pulse's fire-and-forget sample cache.
    if (cue == Cue::Login) {
        playDirect(cue);
        return;
    }

    if (triggerPreload && !state.preloadAttempted && !state.preloadStarted) {
        preload();
    }

    const QString sampleName = state.sampleNames.value(static_cast<int>(cue));
    if (!sampleName.isEmpty()) {
        const QString &pactl = pactlExecutable();
        if (!pactl.isEmpty()) {
            playCachedSample(pactl, sampleName, cue);
            return;
        }
    }
    playDirect(cue);
}
} // namespace UiSound
