#include "xbpscatalogmodel.h"

#include "uninstallengine.h"

#include <QBrush>
#include <QFont>

#include <algorithm>
#include <utility>

XbpsCatalogModel::XbpsCatalogModel(const PaletteColors &colors, QObject *parent)
    : QAbstractTableModel(parent)
    , m_colors(colors)
    , m_pkgIcon(QIcon::fromTheme(QStringLiteral("package-x-generic")))
    , m_installedIcon(QIcon::fromTheme(QStringLiteral("dialog-ok-apply")))
{
    m_boldFont.setBold(true);
}

void XbpsCatalogModel::setPackages(QVector<XbpsPackageEntry> packages)
{
    beginResetModel();
    m_packages = std::move(packages);
    rebuildProtectedFlags();
    recomputeNexoidInstalledCount();

    // Prune checked names that changed installation status or disappeared from the catalog.
    QSet<QString> availableNames;
    QSet<QString> installedNames;
    availableNames.reserve(m_packages.size());
    for (const XbpsPackageEntry &e : m_packages) {
        if (e.installed) {
            installedNames.insert(e.name);
        } else {
            availableNames.insert(e.name);
        }
    }
    for (auto it = m_checkedNames.begin(); it != m_checkedNames.end();) {
        if (!availableNames.contains(*it)) {
            it = m_checkedNames.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_autoDepNames.begin(); it != m_autoDepNames.end();) {
        if (!availableNames.contains(*it) || m_checkedNames.contains(*it)) {
            it = m_autoDepNames.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_removeCheckedNames.begin(); it != m_removeCheckedNames.end();) {
        if (!installedNames.contains(*it)) {
            it = m_removeCheckedNames.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_autoRemoveDepNames.begin(); it != m_autoRemoveDepNames.end();) {
        if (!installedNames.contains(*it) || m_removeCheckedNames.contains(*it)) {
            it = m_autoRemoveDepNames.erase(it);
        } else {
            ++it;
        }
    }
    endResetModel();
    emit checkedPackagesChanged();
    emit removeCheckedPackagesChanged();
}

const XbpsPackageEntry *XbpsCatalogModel::entryAt(int row) const
{
    if (row < 0 || row >= m_packages.size()) {
        return nullptr;
    }
    return &m_packages.at(row);
}

QStringList XbpsCatalogModel::checkedPackages() const
{
    QStringList out = m_checkedNames.values();
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        return QString::compare(a, b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

void XbpsCatalogModel::setAutoDependencies(const QSet<QString> &deps)
{
    QSet<QString> filtered;
    filtered.reserve(deps.size());
    for (const QString &d : deps) {
        if (!m_checkedNames.contains(d)) {
            filtered.insert(d);
        }
    }
    if (filtered == m_autoDepNames) {
        return;
    }
    m_autoDepNames = std::move(filtered);
    if (!m_packages.isEmpty()) {
        emit dataChanged(index(0, ColPackage),
                         index(m_packages.size() - 1, ColStatus),
                         {Qt::CheckStateRole, Qt::DisplayRole, Qt::ForegroundRole, Qt::FontRole, Qt::ToolTipRole});
    }
}

void XbpsCatalogModel::clearChecked()
{
    if (m_checkedNames.isEmpty() && m_autoDepNames.isEmpty()) {
        return;
    }
    m_checkedNames.clear();
    m_autoDepNames.clear();
    if (!m_packages.isEmpty()) {
        emit dataChanged(index(0, ColPackage),
                         index(m_packages.size() - 1, ColStatus),
                         {Qt::CheckStateRole, Qt::DisplayRole, Qt::ForegroundRole, Qt::FontRole, Qt::ToolTipRole});
    }
    emit checkedPackagesChanged();
}

QStringList XbpsCatalogModel::removeCheckedPackages() const
{
    QStringList out = m_removeCheckedNames.values();
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        return QString::compare(a, b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

void XbpsCatalogModel::setAutoRemoveDependencies(const QSet<QString> &deps)
{
    QSet<QString> filtered;
    filtered.reserve(deps.size());
    for (const QString &d : deps) {
        if (!m_removeCheckedNames.contains(d)) {
            filtered.insert(d);
        }
    }
    if (filtered == m_autoRemoveDepNames) {
        return;
    }
    m_autoRemoveDepNames = std::move(filtered);
    if (!m_packages.isEmpty()) {
        emit dataChanged(index(0, ColPackage),
                         index(m_packages.size() - 1, ColStatus),
                         {Qt::CheckStateRole, Qt::DisplayRole, Qt::ForegroundRole, Qt::FontRole, Qt::ToolTipRole});
    }
}

void XbpsCatalogModel::clearRemoveChecked()
{
    if (m_removeCheckedNames.isEmpty() && m_autoRemoveDepNames.isEmpty()) {
        return;
    }
    m_removeCheckedNames.clear();
    m_autoRemoveDepNames.clear();
    if (!m_packages.isEmpty()) {
        emit dataChanged(index(0, ColPackage),
                         index(m_packages.size() - 1, ColStatus),
                         {Qt::CheckStateRole, Qt::DisplayRole, Qt::ForegroundRole, Qt::FontRole, Qt::ToolTipRole});
    }
    emit removeCheckedPackagesChanged();
}

void XbpsCatalogModel::setAllowProtectedRemoval(bool allow)
{
    if (m_allowProtectedRemoval == allow) {
        return;
    }
    m_allowProtectedRemoval = allow;
    rebuildProtectedFlags();
    if (!allow) {
        bool removedAny = false;
        for (auto it = m_removeCheckedNames.begin(); it != m_removeCheckedNames.end();) {
            if (isPackageProtected(*it)) {
                it = m_removeCheckedNames.erase(it);
                removedAny = true;
            } else {
                ++it;
            }
        }
        if (removedAny) {
            emit removeCheckedPackagesChanged();
        }
    }
    if (!m_packages.isEmpty()) {
        emit dataChanged(index(0, ColPackage),
                         index(m_packages.size() - 1, ColStatus),
                         {Qt::CheckStateRole, Qt::DisplayRole, Qt::ForegroundRole, Qt::FontRole, Qt::ToolTipRole});
    }
}

bool XbpsCatalogModel::isPackageProtected(const QString &name) const
{
    return UninstallEngine::isProtectedPackageName(name, m_allowProtectedRemoval);
}

void XbpsCatalogModel::rebuildProtectedFlags()
{
    m_protectedFlags.resize(m_packages.size());
    for (int i = 0; i < m_packages.size(); ++i) {
        const XbpsPackageEntry &e = m_packages.at(i);
        m_protectedFlags[i] = (e.installed && UninstallEngine::isProtectedPackageName(e.name, m_allowProtectedRemoval))
            ? 1
            : 0;
    }
}

void XbpsCatalogModel::recomputeNexoidInstalledCount()
{
    int count = 0;
    for (const XbpsPackageEntry &e : m_packages) {
        if (e.installed && m_nexoidInstalled.contains(e.name)) {
            ++count;
        }
    }
    m_nexoidInstalledCount = count;
}

void XbpsCatalogModel::setNexoidInstalledRecords(const QHash<QString, NexoidInstalledRecord> &records)
{
    m_nexoidInstalled = records;
    recomputeNexoidInstalledCount();
    if (!m_packages.isEmpty()) {
        emit dataChanged(index(0, ColPackage),
                         index(m_packages.size() - 1, ColStatus),
                         {Qt::DisplayRole, Qt::ForegroundRole, Qt::FontRole, Qt::ToolTipRole});
    }
}

QString XbpsCatalogModel::nexoidInstalledAtIso(const QString &name) const
{
    const auto it = m_nexoidInstalled.constFind(name);
    return it != m_nexoidInstalled.constEnd() ? it.value().installedAtIso : QString();
}

int XbpsCatalogModel::nexoidInstalledCount() const
{
    return m_nexoidInstalledCount;
}

void XbpsCatalogModel::retranslate()
{
    emit headerDataChanged(Qt::Horizontal, 0, ColCount - 1);
    if (!m_packages.isEmpty()) {
        emit dataChanged(index(0, 0),
                         index(m_packages.size() - 1, ColCount - 1),
                         {Qt::DisplayRole, Qt::ToolTipRole});
    }
}

int XbpsCatalogModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_packages.size();
}

int XbpsCatalogModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : ColCount;
}

QColor XbpsCatalogModel::repoColor(const QString &repoLabel) const
{
    if (repoLabel == QLatin1String("current")) {
        return m_colors.info;
    }
    if (repoLabel == QLatin1String("nonfree")) {
        return m_colors.brandAccent;
    }
    if (repoLabel == QLatin1String("multilib")) {
        return m_colors.multilibAccent;
    }
    if (repoLabel == QLatin1String("multilib/nonfree")) {
        return m_colors.critical;
    }
    return m_colors.positive;
}

QVariant XbpsCatalogModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_packages.size()) {
        return {};
    }

    // Fast-path exit for unhandled Qt view roles (SizeHintRole, BackgroundRole, TextAlignmentRole, etc.).
    if (role != Qt::DisplayRole
        && role != Qt::DecorationRole
        && role != Qt::CheckStateRole
        && role != Qt::ForegroundRole
        && role != Qt::FontRole
        && role != Qt::ToolTipRole) {
        return {};
    }

    const XbpsPackageEntry &e = m_packages.at(index.row());
    const int col = index.column();

    if (role == Qt::DecorationRole) {
        return col == ColPackage ? QVariant(e.installed ? m_installedIcon : m_pkgIcon) : QVariant();
    }

    if (role == Qt::DisplayRole && col != ColStatus) {
        switch (col) {
        case ColPackage:
            return e.name;
        case ColVersion:
            return e.version;
        case ColRepo:
            return e.repoLabel;
        case ColDescription:
            return e.shortDesc;
        default:
            return {};
        }
    }

    if (role == Qt::ForegroundRole && col != ColStatus) {
        if (col == ColRepo) {
            return QBrush(repoColor(e.repoLabel));
        }
        if (col == ColVersion || col == ColDescription) {
            return QBrush(m_colors.muted);
        }
        return {};
    }

    if (role == Qt::FontRole && col != ColStatus) {
        return col == ColRepo ? QVariant(m_boldFont) : QVariant();
    }

    if (role == Qt::CheckStateRole && col != ColPackage) {
        return {};
    }

    if (role == Qt::ToolTipRole && col == ColRepo) {
        return e.repoUrl;
    }

    const bool explicitSel = !e.installed && m_checkedNames.contains(e.name);
    const bool autoDep = !e.installed && !explicitSel && m_autoDepNames.contains(e.name);
    const bool explicitRem = e.installed && m_removeCheckedNames.contains(e.name);
    const bool autoRemDep = e.installed && !explicitRem && m_autoRemoveDepNames.contains(e.name);
    const bool protectedPkg = e.installed && (index.row() < m_protectedFlags.size()
                                            ? m_protectedFlags.at(index.row()) != 0
                                            : isPackageProtected(e.name));
    const bool hasDepConflict = e.installed && !e.requiredBy.isEmpty();
    const bool fromNexoid = e.installed && m_nexoidInstalled.contains(e.name);

    if (role == Qt::DisplayRole) {
        if (e.installed) {
            if (explicitRem) {
                return tr("Remove");
            }
            if (autoRemDep) {
                return tr("Unused dep");
            }
            if (protectedPkg) {
                return tr("Protected");
            }
            if (hasDepConflict) {
                return tr("Dependency conflict");
            }
            if (fromNexoid) {
                return tr("Installed (Nexoid)");
            }
            if (e.explicitInstall) {
                return tr("Installed · Explicit");
            }
            return tr("Installed");
        }
        if (explicitSel) {
            return tr("Selected");
        }
        if (autoDep) {
            return tr("Dependency");
        }
        return tr("Available");
    }

    if (role == Qt::CheckStateRole) {
        if (e.installed) {
            if (protectedPkg) {
                return {};
            }
            return (explicitRem || autoRemDep) ? Qt::Checked : Qt::Unchecked;
        }
        return (explicitSel || autoDep) ? Qt::Checked : Qt::Unchecked;
    }

    if (role == Qt::ForegroundRole) {
        if (e.installed) {
            if (explicitRem) {
                return QBrush(m_colors.critical);
            }
            if (autoRemDep) {
                return QBrush(m_colors.warning);
            }
            if (protectedPkg) {
                return QBrush(m_colors.muted);
            }
            if (hasDepConflict) {
                return QBrush(m_colors.critical);
            }
            if (fromNexoid) {
                return QBrush(m_colors.brandAccent);
            }
            return QBrush(m_colors.positive);
        }
        if (explicitSel) {
            return QBrush(m_colors.info);
        }
        if (autoDep) {
            return QBrush(m_colors.brandAccent);
        }
        return QBrush(m_colors.muted);
    }

    if (role == Qt::FontRole) {
        if (e.installed || explicitSel || autoDep) {
            return m_boldFont;
        }
        return {};
    }

    if (role == Qt::ToolTipRole) {
        QString tip = QStringLiteral("%1 (%2)\n%3\n%4")
                          .arg(e.pkgver, e.repoLabel, e.repoUrl, e.shortDesc);
        if (autoDep) {
            tip += QStringLiteral("\n\n") + tr("Automatically selected as a required dependency.");
        } else if (autoRemDep) {
            tip += QStringLiteral("\n\n") + tr("Unused dependency that will also be removed (-R).");
        } else if (protectedPkg) {
            tip += QStringLiteral("\n\n") + tr("Protected system/driver package (unlock in Settings → Danger Zone).");
        }
        if (hasDepConflict) {
            QStringList shown = e.requiredBy.mid(0, 5);
            QString reqList = shown.join(QStringLiteral(", "));
            if (e.requiredBy.size() > 5) {
                reqList += tr(" (+%1 more)").arg(e.requiredBy.size() - 5);
            }
            tip += QStringLiteral("\n\n")
                + tr("Dependency conflict if removed alone — required by: %1").arg(reqList);
        }
        if (fromNexoid) {
            const QString when = XbpsInstallHistory::formatDisplayDate(nexoidInstalledAtIso(e.name));
            tip += QStringLiteral("\n\n")
                + (when.isEmpty()
                       ? tr("Installed via Nexoid.")
                       : tr("Installed via Nexoid on %1.").arg(when));
        } else if (e.installed && e.explicitInstall) {
            tip += QStringLiteral("\n\n") + tr("Explicitly installed package (xbps-query -m).");
        }
        return tip;
    }

    return {};
}

QVariant XbpsCatalogModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return {};
    }
    switch (section) {
    case ColPackage:
        return tr("Package");
    case ColVersion:
        return tr("Version");
    case ColRepo:
        return tr("Repository");
    case ColStatus:
        return tr("Status");
    case ColDescription:
        return tr("Description");
    default:
        return {};
    }
}

Qt::ItemFlags XbpsCatalogModel::flags(const QModelIndex &index) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_packages.size()) {
        return Qt::NoItemFlags;
    }
    const XbpsPackageEntry &e = m_packages.at(index.row());
    const bool protectedRow = (index.row() < m_protectedFlags.size())
        ? (m_protectedFlags.at(index.row()) != 0)
        : isPackageProtected(e.name);
    Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (index.column() == ColPackage) {
        if (!e.installed) {
            if (m_checkedNames.contains(e.name) || !m_autoDepNames.contains(e.name)) {
                f |= Qt::ItemIsUserCheckable;
            }
        } else if (!protectedRow) {
            if (m_removeCheckedNames.contains(e.name) || !m_autoRemoveDepNames.contains(e.name)) {
                f |= Qt::ItemIsUserCheckable;
            }
        }
    }
    return f;
}

bool XbpsCatalogModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (!index.isValid() || index.column() != ColPackage || role != Qt::CheckStateRole) {
        return false;
    }
    if (index.row() < 0 || index.row() >= m_packages.size()) {
        return false;
    }
    const XbpsPackageEntry &e = m_packages.at(index.row());
    const bool check = (value.toInt() == Qt::Checked);

    if (e.installed) {
        const bool protectedRow = (index.row() < m_protectedFlags.size())
            ? (m_protectedFlags.at(index.row()) != 0)
            : isPackageProtected(e.name);
        if (protectedRow) {
            return false;
        }
        if (!m_removeCheckedNames.contains(e.name) && m_autoRemoveDepNames.contains(e.name)) {
            return false;
        }
        if (check) {
            m_removeCheckedNames.insert(e.name);
            m_autoRemoveDepNames.remove(e.name);
        } else {
            m_removeCheckedNames.remove(e.name);
        }
        emit dataChanged(index,
                         this->index(index.row(), ColStatus),
                         {Qt::CheckStateRole, Qt::DisplayRole, Qt::ForegroundRole, Qt::FontRole});
        emit removeCheckedPackagesChanged();
        return true;
    }

    if (!m_checkedNames.contains(e.name) && m_autoDepNames.contains(e.name)) {
        return false;
    }

    if (check) {
        m_checkedNames.insert(e.name);
        m_autoDepNames.remove(e.name);
    } else {
        m_checkedNames.remove(e.name);
    }
    emit dataChanged(index,
                     this->index(index.row(), ColStatus),
                     {Qt::CheckStateRole, Qt::DisplayRole, Qt::ForegroundRole, Qt::FontRole});
    emit checkedPackagesChanged();
    return true;
}

XbpsFilterProxyModel::XbpsFilterProxyModel(QObject *parent)
    : QSortFilterProxyModel(parent)
{
    setDynamicSortFilter(false);
    setSortCaseSensitivity(Qt::CaseInsensitive);
}

void XbpsFilterProxyModel::setSourceModel(QAbstractItemModel *sourceModel)
{
    m_catalogModel = qobject_cast<const XbpsCatalogModel *>(sourceModel);
    QSortFilterProxyModel::setSourceModel(sourceModel);
}

void XbpsFilterProxyModel::setSearchText(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (m_searchText == trimmed) {
        return;
    }
    const bool matchesNexoid = !trimmed.isEmpty() && QStringLiteral("nexoid").contains(trimmed, Qt::CaseInsensitive);
    const bool matchesConflict = !trimmed.isEmpty()
        && QStringLiteral("dependency conflict").contains(trimmed, Qt::CaseInsensitive);
    const bool matchesExplicit = !trimmed.isEmpty()
        && (QStringLiteral("explicit").contains(trimmed, Qt::CaseInsensitive)
            || QStringLiteral("explícito").contains(trimmed, Qt::CaseInsensitive)
            || QStringLiteral("explicito").contains(trimmed, Qt::CaseInsensitive));
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    m_searchText = trimmed;
    m_searchMatchesNexoid = matchesNexoid;
    m_searchMatchesConflict = matchesConflict;
    m_searchMatchesExplicit = matchesExplicit;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    m_searchText = trimmed;
    m_searchMatchesNexoid = matchesNexoid;
    m_searchMatchesConflict = matchesConflict;
    m_searchMatchesExplicit = matchesExplicit;
    invalidateFilter();
#endif
}

void XbpsFilterProxyModel::setRepoUrlFilter(const QString &repoUrl)
{
    if (m_repoUrlFilter == repoUrl) {
        return;
    }
    const bool byRepo = (repoUrl != QLatin1String("all"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    m_repoUrlFilter = repoUrl;
    m_filterByRepo = byRepo;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    m_repoUrlFilter = repoUrl;
    m_filterByRepo = byRepo;
    invalidateFilter();
#endif
}

void XbpsFilterProxyModel::setStatusFilter(const QString &status)
{
    if (m_statusFilter == status) {
        return;
    }
    StatusMode mode = StatusMode::All;
    if (status == QLatin1String("selected")) {
        mode = StatusMode::Selected;
    } else if (status == QLatin1String("installed_selected")) {
        mode = StatusMode::InstalledSelected;
    } else if (status == QLatin1String("available")) {
        mode = StatusMode::Available;
    } else if (status == QLatin1String("installed")) {
        mode = StatusMode::Installed;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    m_statusFilter = status;
    m_statusMode = mode;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    m_statusFilter = status;
    m_statusMode = mode;
    invalidateFilter();
#endif
}

void XbpsFilterProxyModel::setHideDevLib(bool hide)
{
    if (m_hideDevLib == hide) {
        return;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    m_hideDevLib = hide;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    m_hideDevLib = hide;
    invalidateFilter();
#endif
}

void XbpsFilterProxyModel::setOnlyNexoidInstalled(bool only)
{
    if (m_onlyNexoidInstalled == only) {
        return;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    m_onlyNexoidInstalled = only;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    m_onlyNexoidInstalled = only;
    invalidateFilter();
#endif
}

void XbpsFilterProxyModel::refreshFilter()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    invalidateFilter();
#endif
}

bool XbpsFilterProxyModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const
{
    Q_UNUSED(sourceParent);
    const XbpsCatalogModel *model = m_catalogModel;
    if (!model) {
        return true;
    }
    const XbpsPackageEntry *e = model->entryAt(sourceRow);
    if (!e) {
        return false;
    }

    if (m_statusMode == StatusMode::Selected) {
        if (e->installed || !model->isSelectedOrDependency(e->name)) {
            return false;
        }
    } else if (m_statusMode == StatusMode::InstalledSelected) {
        if (!e->installed || !model->isMarkedForRemovalOrDep(e->name)) {
            return false;
        }
        if (m_onlyNexoidInstalled && !model->isInstalledByNexoid(e->name)) {
            return false;
        }
    } else if (m_onlyNexoidInstalled) {
        if (!e->installed || !model->isInstalledByNexoid(e->name)) {
            return false;
        }
    } else {
        if (m_hideDevLib && e->isDevOrLib) {
            return false;
        }
        if (m_statusMode == StatusMode::Available && e->installed) {
            return false;
        }
        if (m_statusMode == StatusMode::Installed && !e->installed) {
            return false;
        }
    }
    if (m_filterByRepo && e->repoUrl != m_repoUrlFilter) {
        return false;
    }
    if (!m_searchText.isEmpty()) {
        const bool matchNexoidTag = m_searchMatchesNexoid && e->installed && model->isInstalledByNexoid(e->name);
        const bool matchConflictTag = m_searchMatchesConflict && e->installed && !e->requiredBy.isEmpty();
        const bool matchExplicitTag = m_searchMatchesExplicit && e->installed && e->explicitInstall
            && !model->isInstalledByNexoid(e->name);
        if (!e->name.contains(m_searchText, Qt::CaseInsensitive)
            && !e->shortDesc.contains(m_searchText, Qt::CaseInsensitive)
            && !e->repoLabel.contains(m_searchText, Qt::CaseInsensitive)
            && !matchNexoidTag
            && !matchConflictTag
            && !matchExplicitTag) {
            return false;
        }
    }
    return true;
}
