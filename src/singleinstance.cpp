#include "singleinstance.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QStandardPaths>
#include <QThread>

#include <unistd.h>

namespace
{
enum class ProbeResult {
    NotifiedExisting,
    StaleOrMissing,
    BusyTimeout,
};

QByteArray buildActivatePayload()
{
    const QByteArray token = qgetenv("XDG_ACTIVATION_TOKEN").trimmed();
    bool validToken = !token.isEmpty() && token.size() <= 512;
    for (const char ch : token) {
        if (ch < 0x21 || ch > 0x7e) {
            validToken = false;
            break;
        }
    }
    if (validToken) {
        return QByteArrayLiteral("ACTIVATE ") + token + '\n';
    }
    return QByteArrayLiteral("ACTIVATE\n");
}

ProbeResult notifyExistingInstance(const QString &serverName)
{
    QLocalSocket socket;
    socket.connectToServer(serverName, QIODevice::WriteOnly);
    if (!socket.waitForConnected(250)) {
        return (socket.error() == QLocalSocket::SocketTimeoutError)
            ? ProbeResult::BusyTimeout
            : ProbeResult::StaleOrMissing;
    }
    socket.write(buildActivatePayload());
    socket.flush();
    socket.waitForBytesWritten(250);
    socket.disconnectFromServer();
    return ProbeResult::NotifiedExisting;
}
} // namespace

SingleInstanceGuard::SingleInstanceGuard(const QString &serverName, QObject *parent)
    : QObject(parent)
    , m_serverName(serverName.trimmed().isEmpty() ? defaultServerName() : serverName.trimmed())
    , m_lockFilePath(QDir(QDir::tempPath()).filePath(m_serverName + QStringLiteral(".lock")))
{
}

SingleInstanceGuard::~SingleInstanceGuard()
{
    release();
}

QString SingleInstanceGuard::defaultServerName()
{
    // Scope per user + config location so normal desktop sessions allow only one
    // Nexoid instance while isolated test environments (custom XDG_CONFIG_HOME)
    // stay independent from a live desktop instance.
    const QString configBase = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString uid = QString::number(static_cast<qulonglong>(::getuid()));
    const QByteArray digest = QCryptographicHash::hash(
                                  (uid + QLatin1Char('|') + QDir::cleanPath(configBase)).toUtf8(),
                                  QCryptographicHash::Sha256)
                                  .toHex()
                                  .left(16);
    return QStringLiteral("nexoid-instance-") + QString::fromLatin1(digest);
}

bool SingleInstanceGuard::tryAcquire()
{
    if (isPrimary()) {
        return true;
    }

    m_existingPid = 0;

    if (!m_lockFile) {
        m_lockFile = std::make_unique<QLockFile>(m_lockFilePath);
        // 0 disables time-based staleness so long-running sessions stay locked,
        // while Qt still verifies PID liveness on Linux and auto-cleans locks
        // left behind by crashed processes.
        m_lockFile->setStaleLockTime(0);
    }

    if (!m_lockFile->tryLock(0)) {
        qint64 pid = 0;
        if (m_lockFile->getLockInfo(&pid, nullptr, nullptr) && pid > 0) {
            m_existingPid = pid;
        }
        // Retry briefly in case the winning process just acquired the lock
        // milliseconds ago and is about to start listening on QLocalServer.
        for (int attempt = 0; attempt < 5; ++attempt) {
            const ProbeResult probe = notifyExistingInstance(m_serverName);
            if (probe == ProbeResult::NotifiedExisting || probe == ProbeResult::BusyTimeout) {
                return false;
            }
            QThread::msleep(50);
        }
        return false;
    }

    // Lock acquired atomically: check once for a live listener without lock
    // (e.g. an older binary still running during an in-place upgrade).
    const ProbeResult probe = notifyExistingInstance(m_serverName);
    if (probe == ProbeResult::NotifiedExisting || probe == ProbeResult::BusyTimeout) {
        m_lockFile->unlock();
        return false;
    }

    QLocalServer::removeServer(m_serverName);

    if (!m_server) {
        m_server = new QLocalServer(this);
        m_server->setSocketOptions(QLocalServer::UserAccessOption);
        connect(m_server, &QLocalServer::newConnection, this, &SingleInstanceGuard::handleIncomingConnection);
    }

    if (m_server->listen(m_serverName)) {
        return true;
    }

    m_lockFile->unlock();
    notifyExistingInstance(m_serverName);
    return false;
}

bool SingleInstanceGuard::notifyRunningInstance() const
{
    return notifyExistingInstance(m_serverName) == ProbeResult::NotifiedExisting;
}

void SingleInstanceGuard::release()
{
    if (m_server && m_server->isListening()) {
        m_server->close();
        QLocalServer::removeServer(m_serverName);
    }
    if (m_lockFile && m_lockFile->isLocked()) {
        m_lockFile->unlock();
    }
}

bool SingleInstanceGuard::isPrimary() const
{
    return m_server && m_server->isListening() && m_lockFile && m_lockFile->isLocked();
}

QString SingleInstanceGuard::serverName() const
{
    return m_serverName;
}

void SingleInstanceGuard::handleIncomingConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QLocalSocket *client = m_server->nextPendingConnection();
        if (!client) {
            continue;
        }
        connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
        if (client->bytesAvailable() == 0 && client->state() == QLocalSocket::ConnectedState) {
            client->waitForReadyRead(100);
        }
        const QByteArray payload = client->readAll().trimmed();
        if (client->state() == QLocalSocket::UnconnectedState) {
            client->deleteLater();
        } else {
            client->disconnectFromServer();
        }

        QString token;
        if (payload.startsWith("ACTIVATE ")) {
            token = QString::fromLatin1(payload.mid(9).trimmed());
        }
        emit activationRequested(token);
    }
}
