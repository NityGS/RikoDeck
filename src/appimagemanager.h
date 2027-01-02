#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

#include <optional>

struct AppImageInspection {
    bool valid = false;
    QString error;
    QString sourcePath;
    QString fileName;
    qint64 fileSizeBytes = 0;
    QString sha256;
    int appImageType = 0; // 1 or 2
    QString name;
    QString genericName;
    QString genericNameEs;
    QString comment;
    QString commentEs;
    QString version;
    QString suggestedSlug;
    QString categories;
    QString startupWMClass;
    QString mimeType;
    QString execFieldCode;
    bool terminal = false;
    QByteArray iconBytes;
    QString iconExtension; // "png" or "svg"
};

struct InstalledAppImage {
    QString slug;
    QString rootDir;            // e.g. /nexoidappimg/obsidian
    QString appImagePath;       // e.g. /nexoidappimg/obsidian/obsidian.AppImage
    QString launcherScriptPath; // e.g. /nexoidappimg/obsidian/launch.sh
    QString metadataPath;       // e.g. /nexoidappimg/obsidian/nexoid-appimage.json
    QString iconPath;           // e.g. /nexoidappimg/obsidian/icon.png (or empty)
    QString desktopId;          // e.g. nexoid-appimage-obsidian
    QString desktopFilePath;    // e.g. ~/.local/share/applications/nexoid-appimage-obsidian.desktop
    QString name;
    QString comment;
    QString commentEs;
    QString version;
    QString categories;
    QString startupWMClass;
    QString mimeType;
    QString execFieldCode;
    bool terminal = false;
    bool isolateData = true;
    bool hasCustomIcon = false;
    bool updateDesktopEntryPref = true;
    bool updateIconPref = true;
    bool removeSourcePref = false;
    QString originalFileName;
    QString sourceDir;
    QString sha256;
    qint64 appImageSizeBytes = 0;
    qint64 dataSizeBytes = 0;
    bool dataSizeComputed = false;
    QString installedAtIso;
    QString updatedAtIso;
    bool commentBilingualChecked = false;
    bool binaryExists = false;
    bool desktopEntryExists = false;
};

struct AppImageInstallRequest {
    QString sourceAppImagePath;
    QString slug;
    QString name;
    QString comment;
    QString commentEs;
    QString version;
    QString categories;
    QString startupWMClass;
    QString mimeType;
    QString execFieldCode;
    bool terminal = false;
    bool isolateData = true;
    bool removeSourceAfterInstall = false;
    QString customIconPath;
    QByteArray extractedIconBytes;
    QString extractedIconExt;
};

struct AppImageUpdateRequest {
    QString slug;
    QString newAppImagePath;
    bool updateDesktopEntry = true;
    bool updateIcon = true;
    bool removeSourceAfterUpdate = false;
    bool persistUpdatePrefs = true;
    QString overrideName;
    QString overrideComment;
    QString overrideCommentEs;
    QString overrideVersion;
    QString overrideCategories;
    QString overrideStartupWMClass;
    QString overrideMimeType;
    QString overrideExecFieldCode;
    bool overrideTerminal = false;
    bool hasIsolateDataOverride = false;
    bool overrideIsolateData = true;
    QString customIconPath;
    QByteArray extractedIconBytes;
    QString extractedIconExt;
};

struct AppImageOperationResult {
    bool success = false;
    QString error;
    QString summary;
    QStringList logLines;
    InstalledAppImage record;
    bool desktopRefreshRecommended = false;
    QStringList detectedDesktopFiles;
};

class AppImageManager
{
public:
    static QString defaultRootDir();
    static QString desktopIdForSlug(const QString &slug);
    static QString metadataFileName();
    static QString launcherScriptFileName();

    explicit AppImageManager(const QString &rootDir = defaultRootDir(),
                             const QString &homeDir = QString());

    QString rootDir() const { return m_rootDir; }
    QString homeDir() const { return m_homeDir; }
    QString desktopApplicationsDir() const;

    bool rootDirExists() const;
    bool rootDirReady() const;
    bool initializeRootDir(const QString &sudoPassword,
                           QString *errorOut = nullptr,
                           QStringList *logLinesOut = nullptr) const;
    bool ensureDirectoryWritable(const QString &dirPath,
                                 const QString &sudoPassword,
                                 QString *errorOut = nullptr) const;

    static bool isValidAppImageFile(const QString &filePath,
                                    int *typeOut = nullptr,
                                    QString *errorOut = nullptr);
    static QString sanitizeSlug(const QString &raw);
    static QString inferNameFromFileName(const QString &fileName);
    static QString inferVersionFromFileName(const QString &fileName);
    struct TranslationResult {
        bool ok = false;
        QString text;
        QString detectedLang;
    };

    static QString sanitizeCategories(const QString &raw);
    static QStringList normalizeKdeCategories(const QString &raw);
    static QString detectDescriptionLanguage(const QString &text, const QString &fallbackLang = QStringLiteral("en"));
    static TranslationResult parseTranslateApiResponse(const QByteArray &json);
    static void populateBilingualComments(QString &commentEn,
                                          QString &commentEs,
                                          const QString &authorLang = QString(),
                                          bool allowNetwork = true);
    static QString localizedComment(const InstalledAppImage &info, const QString &languageCode);
    static QString computeSha256(const QString &filePath, QString *errorOut = nullptr);
    static AppImageInspection inspectAppImage(const QString &filePath,
                                              bool extractEmbeddedMetadata = true,
                                              bool autoTranslateComment = false);

    static QString generateLauncherScript(const QString &appRootDir,
                                          const QString &appImageFileName,
                                          bool isolateData);
    static QString generateDesktopEntry(const InstalledAppImage &info);
    static bool launchInstalled(const InstalledAppImage &info,
                                const QString &homeDir = QString(),
                                QString *errorOut = nullptr);

    QVector<InstalledAppImage> listInstalled() const;
    std::optional<InstalledAppImage> loadInstalled(const QString &slug) const;
    static std::optional<InstalledAppImage> loadFromAppRootDir(const QString &appRootDir,
                                                               const QString &homeDir = QString());

    AppImageOperationResult install(const AppImageInstallRequest &req,
                                    const QString &sudoPassword = QString()) const;
    AppImageOperationResult update(const AppImageUpdateRequest &req,
                                   const QString &sudoPassword = QString()) const;
    bool updateBilingualComments(const QString &slug,
                                 const QString &commentEn,
                                 const QString &commentEs) const;

private:
    static bool writeTextFileAtomic(const QString &path,
                                    const QString &content,
                                    bool executable,
                                    QString *errorOut);
    static bool writeBytesFileAtomic(const QString &path,
                                     const QByteArray &data,
                                     QString *errorOut);
    static bool copyFileWithPerms(const QString &srcPath,
                                  const QString &dstPath,
                                  bool executable,
                                  QString *errorOut,
                                  QString *sha256Out = nullptr);
    static bool saveMetadata(const InstalledAppImage &info, QString *errorOut);
    static bool saveIconForApp(const QString &appRootDir,
                               const QString &customIconPath,
                               const QByteArray &extractedBytes,
                               const QString &extractedExt,
                               QString *savedIconPathOut,
                               QString *errorOut);
    static bool runSudoCommand(const QString &program,
                               const QStringList &args,
                               const QString &sudoPassword,
                               QString *errorOut);
    static void refreshDesktopDatabase(const QString &desktopDir);
    static void rebuildKsycocaQuiet();

    QString m_rootDir;
    QString m_homeDir;
};
