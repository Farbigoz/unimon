/*
 * Наблюдатель за сетевыми картами: опрос подменённым Lister в своём потоке,
 * сообщение только об изменениях.
 */

#include "unimon/io/adapterwatcher.h"

#include <QSignalSpy>
#include <QtTest>

#include <atomic>
#include <memory>

using namespace um;

namespace {

constexpr int kStepMs = 15;

/* Что вернёт подменённый Lister; меняется из потока теста, читается из потока опроса. */
struct Fake {
    QMutex mutex;
    QVector<NetAdapter> adapters;
    QString error;
    int delayMs = 0;
    std::atomic<int> calls{0};
    std::atomic<bool> inTestThread{false};
    QThread *testThread = QThread::currentThread();

    void set(const QVector<NetAdapter> &list, const QString &err = QString())
    {
        QMutexLocker lock(&mutex);

        adapters = list;
        error = err;
    }

    AdapterWatcher::Lister lister()
    {
        return [this](QString *err) {
            calls++;

            if (QThread::currentThread() == testThread) {
                inTestThread = true;
            }

            if (delayMs > 0) {
                QThread::msleep(static_cast<unsigned long>(delayMs));
            }

            QMutexLocker lock(&mutex);

            *err = error;

            return adapters;
        };
    }
};

NetAdapter adapter(const QString &id, const QString &description)
{
    return NetAdapter{id, description};
}

struct Fixture {
    Fake fake;
    std::unique_ptr<AdapterWatcher> watcher{new AdapterWatcher};
    std::unique_ptr<QSignalSpy> spy;

    Fixture()
    {
        watcher->setLister(fake.lister());
        watcher->setIntervalMs(kStepMs);
        spy.reset(new QSignalSpy(watcher.get(), &AdapterWatcher::adaptersChanged));
    }

    /* Ждёт несколько шагов опроса: нужно, когда проверяется, что сигнала нет. */
    static void waitSteps(const int steps = 8) { QTest::qWait(steps * kStepMs); }
};

} // namespace

class TestAdapterWatcher : public QObject
{
    Q_OBJECT

private slots:
    void firstResultIsAlwaysReported()
    {
        Fixture f;

        f.watcher->start();

        QVERIFY(f.spy->wait(2000));
        QCOMPARE(f.spy->count(), 1);
        QVERIFY(f.spy->at(0).at(0).value<QVector<NetAdapter>>().isEmpty());
        QVERIFY(f.spy->at(0).at(1).toString().isEmpty());
    }

    void firstResultCarriesList()
    {
        Fixture f;

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A")), adapter(QStringLiteral("b"), QStringLiteral("B"))},
                   QStringLiteral("предупреждение"));
        f.watcher->start();

        QVERIFY(f.spy->wait(2000));

        const auto list = f.spy->at(0).at(0).value<QVector<NetAdapter>>();

        QCOMPARE(list.size(), 2);
        QCOMPARE(list[1].id, QStringLiteral("b"));
        QCOMPARE(f.spy->at(0).at(1).toString(), QStringLiteral("предупреждение"));
    }

    void unchangedListIsNotReportedAgain()
    {
        Fixture f;

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A"))});
        f.watcher->start();

        QVERIFY(f.spy->wait(2000));
        f.waitSteps();

        QVERIFY(f.fake.calls > 2);
        QCOMPARE(f.spy->count(), 1);
    }

    void compositionChangeIsReported()
    {
        Fixture f;

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A"))});
        f.watcher->start();
        QVERIFY(f.spy->wait(2000));

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A")), adapter(QStringLiteral("b"), QStringLiteral("B"))});
        QTRY_COMPARE_WITH_TIMEOUT(f.spy->count(), 2, 2000);
        QCOMPARE(f.spy->at(1).at(0).value<QVector<NetAdapter>>().size(), 2);

        f.fake.set({});
        QTRY_COMPARE_WITH_TIMEOUT(f.spy->count(), 3, 2000);
        QVERIFY(f.spy->at(2).at(0).value<QVector<NetAdapter>>().isEmpty());
    }

    void descriptionChangeIsReported()
    {
        Fixture f;

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A"))});
        f.watcher->start();
        QVERIFY(f.spy->wait(2000));

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A2"))});
        QTRY_COMPARE_WITH_TIMEOUT(f.spy->count(), 2, 2000);
        QCOMPARE(f.spy->at(1).at(0).value<QVector<NetAdapter>>().at(0).description, QStringLiteral("A2"));
    }

    void idChangeIsReported()
    {
        Fixture f;

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A"))});
        f.watcher->start();
        QVERIFY(f.spy->wait(2000));

        f.fake.set({adapter(QStringLiteral("x"), QStringLiteral("A"))});
        QTRY_COMPARE_WITH_TIMEOUT(f.spy->count(), 2, 2000);
    }

    void orderChangeIsReported()
    {
        Fixture f;

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A")), adapter(QStringLiteral("b"), QStringLiteral("B"))});
        f.watcher->start();
        QVERIFY(f.spy->wait(2000));

        f.fake.set({adapter(QStringLiteral("b"), QStringLiteral("B")), adapter(QStringLiteral("a"), QStringLiteral("A"))});
        QTRY_COMPARE_WITH_TIMEOUT(f.spy->count(), 2, 2000);
        QCOMPARE(f.spy->at(1).at(0).value<QVector<NetAdapter>>().at(0).id, QStringLiteral("b"));
    }

    void errorOnlyChangeIsReported()
    {
        Fixture f;

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A"))});
        f.watcher->start();
        QVERIFY(f.spy->wait(2000));

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A"))}, QStringLiteral("сбой"));
        QTRY_COMPARE_WITH_TIMEOUT(f.spy->count(), 2, 2000);
        QCOMPARE(f.spy->at(1).at(1).toString(), QStringLiteral("сбой"));

        f.waitSteps();
        QCOMPARE(f.spy->count(), 2);

        f.fake.set({adapter(QStringLiteral("a"), QStringLiteral("A"))}, QStringLiteral("другой сбой"));
        QTRY_COMPARE_WITH_TIMEOUT(f.spy->count(), 3, 2000);
    }

    void listerRunsOutsideTestThread()
    {
        Fixture f;

        f.watcher->start();
        QVERIFY(f.spy->wait(2000));
        f.waitSteps(3);

        QVERIFY(f.fake.calls > 0);
        QVERIFY(!f.fake.inTestThread);
    }

    void destroyDuringLongPollWaits()
    {
        Fixture f;

        f.fake.delayMs = 200;
        f.watcher->start();

        /* Дожидаемся, что опрос уже начался, и убираем наблюдателя посреди него. */
        QTRY_VERIFY_WITH_TIMEOUT(f.fake.calls > 0, 2000);

        QElapsedTimer timer;

        timer.start();
        f.watcher.reset();

        /* Опрос не оборван: дождались его конца. */
        QVERIFY(timer.elapsed() >= 50);

        const int calls = f.fake.calls;

        QTest::qWait(100);
        QCOMPARE(f.fake.calls.load(), calls);
    }

    void destroyRightAfterStartDoesNotHang()
    {
        for (int i = 0; i < 20; i++) {
            Fixture f;

            f.watcher->start();
            f.watcher.reset();
        }
    }

    void destroyWithoutStart()
    {
        AdapterWatcher watcher;
    }

    void secondStartDoesNotAddSecondPoll()
    {
        Fixture f;

        f.fake.delayMs = 0;
        f.watcher->setIntervalMs(50);
        f.watcher->start();
        f.watcher->start();
        f.watcher->start();

        QVERIFY(f.spy->wait(2000));
        QVERIFY(f.fake.calls <= 2);

        /* Один опрос на шаг: за ~500 мс не больше 10-11 вызовов, у двух было бы около 20. */
        QTest::qWait(500);
        QVERIFY2(f.fake.calls <= 13, qPrintable(QString::number(f.fake.calls.load())));
        QCOMPARE(f.spy->count(), 1);
    }

    void defaultListerIsUsed()
    {
        /* Без setLister опрос идёт через HsrSource::listAdapters; результат зависит от машины. */
        AdapterWatcher watcher;
        QSignalSpy spy(&watcher, &AdapterWatcher::adaptersChanged);

        watcher.setIntervalMs(kStepMs);
        watcher.start();

        QVERIFY(spy.wait(10000));
        QCOMPARE(spy.count(), 1);
    }
};

QTEST_GUILESS_MAIN(TestAdapterWatcher)
#include "tst_adapterwatcher.moc"
