#pragma once

#include <QObject>
#include <QString>

#include <memory>

class QLocalServer;
class QLockFile;

class SingleInstanceGuard : public QObject
{
    Q_OBJECT

public:
    explicit SingleInstanceGuard(const QString &serverName = defaultServerName(), QObject *parent = nullptr);
    ~SingleInstanceGuard() override;

    static QString defaultServerName();

    // Tries to become the primary instance using an atomic PID lock file plus
    // a local IPC socket. Returns true if acquired.
    // Returns false if another live instance is already running (and pings it
    // to bring its window to the front, forwarding XDG_ACTIVATION_TOKEN if present).
    bool tryAcquire();

    // Sends an activation ping to an already-running primary instance.
    bool notifyRunningInstance() const;

    // Releases the lock file and local server so a relaunched instance (for
    // example after an in-app update) can acquire cleanly without racing.
    void release();

    bool isPrimary() const;
    QString serverName() const;
    qint64 existingPid() const { return m_existingPid; }

signals:
    void activationRequested(const QString &activationToken = QString());

private:
    void handleIncomingConnection();

    QString m_serverName;
    QString m_lockFilePath;
    std::unique_ptr<QLockFile> m_lockFile;
    QLocalServer *m_server = nullptr;
    qint64 m_existingPid = 0;
};
