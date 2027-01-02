#include "singleinstance.h"

#include <QCoreApplication>
#include <QLocalServer>
#include <QSignalSpy>
#include <QUuid>
#include <QtTest>

class TestSingleInstance : public QObject
{
    Q_OBJECT

private slots:
    void testBlocksSecondInstanceAndSignalsActivation()
    {
        const QString name = QStringLiteral("nexoid-test-%1")
                                 .arg(QUuid::createUuid().toString(QUuid::Id128).left(12));

        SingleInstanceGuard primary(name);
        QSignalSpy spy(&primary, &SingleInstanceGuard::activationRequested);
        QVERIFY(primary.tryAcquire());
        QVERIFY(primary.isPrimary());

        SingleInstanceGuard secondary(name);
        QVERIFY(!secondary.tryAcquire());
        QVERIFY(!secondary.isPrimary());
        QCOMPARE(secondary.existingPid(), QCoreApplication::applicationPid());

        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 1000);
    }

    void testReleaseAllowsImmediateReacquireForRelaunch()
    {
        const QString name = QStringLiteral("nexoid-test-%1")
                                 .arg(QUuid::createUuid().toString(QUuid::Id128).left(12));

        SingleInstanceGuard primary(name);
        QVERIFY(primary.tryAcquire());
        primary.release();
        QVERIFY(!primary.isPrimary());

        SingleInstanceGuard relaunched(name);
        QVERIFY(relaunched.tryAcquire());
        QVERIFY(relaunched.isPrimary());
    }

    void testNotifyRunningInstanceTriggersSignal()
    {
        const QString name = QStringLiteral("nexoid-test-%1")
                                 .arg(QUuid::createUuid().toString(QUuid::Id128).left(12));

        SingleInstanceGuard primary(name);
        QSignalSpy spy(&primary, &SingleInstanceGuard::activationRequested);
        QVERIFY(primary.tryAcquire());

        SingleInstanceGuard secondary(name);
        QVERIFY(secondary.notifyRunningInstance());
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 1000);
    }

    void testDefaultServerNameIsNonEmptyAndStable()
    {
        const QString a = SingleInstanceGuard::defaultServerName();
        const QString b = SingleInstanceGuard::defaultServerName();
        QVERIFY(a.startsWith(QStringLiteral("nexoid-instance-")));
        QCOMPARE(a, b);
    }
};

QTEST_MAIN(TestSingleInstance)
#include "tst_singleinstance.moc"
