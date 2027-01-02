#pragma once

#include "appinfo.h"

#include <QString>
#include <QStringList>
#include <QVector>

class HostedAppEngine
{
public:
    // Inspects a parsed DesktopAppInfo and detects whether it is a launcher-hosted
    // or wrapper-launched application (Steam game, Lutris, Heroic, Bottles, Prism
    // Launcher instance, browser Web App / PWA, standalone Wine shortcut, or URL
    // shortcut) rather than the parent launcher/runtime XBPS/Flatpak package itself.
    // Returns true and reclassifies `app` to AppOrigin::Hosted when matched.
    static bool detectAndClassify(DesktopAppInfo &app, const QString &homeDir = QString());

    // Resolves per-app files belonging to this hosted app: full game/app install
    // directory (e.g., steamapps/common/<installdir>), Proton/Wine AppData saves &
    // caches (dxvk/Temp), shader cache, Steam userdata/Workshop, Heroic/Lutris/
    // Bottles manifests & prefixes, Prism instances, and native/Flatpak PWA profiles.
    // Never includes the parent launcher's global directory (e.g. ~/.local/share/Steam).
    static void resolvePaths(DesktopAppInfo &app,
                             const QString &homeDir,
                             QVector<AppDataPath> &out);

    // Pure helper exposed for unit tests.
    struct LutrisGameMeta {
        QString yamlPath;
        QString installDir;
        QString winePrefix;
    };
    static LutrisGameMeta parseLutrisGameYaml(const QString &yamlContent, const QString &yamlPath);
};
