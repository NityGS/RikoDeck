#pragma once

#include "xbpsinstallhistory.h"
#include "xbpsrepoengine.h"

#include <QAbstractTableModel>
#include <QColor>
#include <QFont>
#include <QHash>
#include <QIcon>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QVector>

class XbpsCatalogModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column {
        ColPackage = 0,
        ColVersion = 1,
        ColRepo = 2,
        ColStatus = 3,
        ColDescription = 4,
        ColCount = 5
    };

    struct PaletteColors {
        QColor normal;
        QColor positive;
        QColor warning;
        QColor critical;
        QColor info;
        QColor muted;
        QColor brandAccent;
        QColor multilibAccent;
    };

    explicit XbpsCatalogModel(const PaletteColors &colors, QObject *parent = nullptr);

    void setPackages(QVector<XbpsPackageEntry> packages);
    const XbpsPackageEntry *entryAt(int row) const;
    int totalCount() const { return m_packages.size(); }

    QStringList checkedPackages() const;
    int checkedCount() const { return m_checkedNames.size(); }
    int autoDependencyCount() const { return m_autoDepNames.size(); }
    int totalSelectedCount() const { return m_checkedNames.size() + m_autoDepNames.size(); }
    bool isExplicitlyChecked(const QString &name) const { return m_checkedNames.contains(name); }
    bool isAutoDependency(const QString &name) const { return m_autoDepNames.contains(name); }
    bool isSelectedOrDependency(const QString &name) const
    {
        return m_checkedNames.contains(name) || m_autoDepNames.contains(name);
    }
    void setAutoDependencies(const QSet<QString> &deps);
    void clearChecked();

    QStringList removeCheckedPackages() const;
    int removeCheckedCount() const { return m_removeCheckedNames.size(); }
    int autoRemoveDependencyCount() const { return m_autoRemoveDepNames.size(); }
    int totalRemoveSelectedCount() const { return m_removeCheckedNames.size() + m_autoRemoveDepNames.size(); }
    bool isExplicitlyMarkedForRemoval(const QString &name) const { return m_removeCheckedNames.contains(name); }
    bool isAutoRemoveDependency(const QString &name) const { return m_autoRemoveDepNames.contains(name); }
    bool isMarkedForRemovalOrDep(const QString &name) const
    {
        return m_removeCheckedNames.contains(name) || m_autoRemoveDepNames.contains(name);
    }
    void setAutoRemoveDependencies(const QSet<QString> &deps);
    void clearRemoveChecked();
    void setAllowProtectedRemoval(bool allow);
    bool isPackageProtected(const QString &name) const;

    void setNexoidInstalledRecords(const QHash<QString, NexoidInstalledRecord> &records);
    bool isInstalledByNexoid(const QString &name) const { return m_nexoidInstalled.contains(name); }
    QString nexoidInstalledAtIso(const QString &name) const;
    int nexoidInstalledCount() const;

    void retranslate();

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;

signals:
    void checkedPackagesChanged();
    void removeCheckedPackagesChanged();

private:
    QColor repoColor(const QString &repoLabel) const;
    void rebuildProtectedFlags();
    void recomputeNexoidInstalledCount();

    PaletteColors m_colors;
    QIcon m_pkgIcon;
    QIcon m_installedIcon;
    QFont m_boldFont;
    QVector<XbpsPackageEntry> m_packages;
    QVector<quint8> m_protectedFlags;
    int m_nexoidInstalledCount = 0;
    QSet<QString> m_checkedNames;
    QSet<QString> m_autoDepNames;
    QSet<QString> m_removeCheckedNames;
    QSet<QString> m_autoRemoveDepNames;
    QHash<QString, NexoidInstalledRecord> m_nexoidInstalled;
    bool m_allowProtectedRemoval = false;
};

class XbpsFilterProxyModel final : public QSortFilterProxyModel
{
    Q_OBJECT

public:
    explicit XbpsFilterProxyModel(QObject *parent = nullptr);

    void setSourceModel(QAbstractItemModel *sourceModel) override;
    void setSearchText(const QString &text);
    void setRepoUrlFilter(const QString &repoUrl);
    void setStatusFilter(const QString &status);
    void setHideDevLib(bool hide);
    void setOnlyNexoidInstalled(bool only);
    void refreshFilter();

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;

private:
    enum class StatusMode {
        All,
        Available,
        Installed,
        Selected,
        InstalledSelected,
    };

    const XbpsCatalogModel *m_catalogModel = nullptr;
    QString m_searchText;
    QString m_repoUrlFilter = QStringLiteral("all");
    QString m_statusFilter = QStringLiteral("all");
    StatusMode m_statusMode = StatusMode::All;
    bool m_filterByRepo = false;
    bool m_searchMatchesNexoid = false;
    bool m_searchMatchesConflict = false;
    bool m_searchMatchesExplicit = false;
    bool m_hideDevLib = false;
    bool m_onlyNexoidInstalled = false;
};
