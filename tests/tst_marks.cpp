#include "unimon/core/marks.h"

#include <QJsonArray>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace um;

class TestMarks : public QObject
{
    Q_OBJECT

private slots:
    void addSortsAndNumbers()
    {
        MarkStore store;
        QSignalSpy changed(&store, &MarkStore::changed);
        Mark late;
        Mark early;

        late.start = 500;
        late.end = 900; // у точки конец приравнивается к началу
        early.interval = true;
        early.start = 300;
        early.end = 100; // концы интервала ставятся по возрастанию

        const int a = store.add(late);
        const int b = store.add(early);

        QCOMPARE(a, 1);
        QCOMPARE(b, 2);
        QCOMPARE(changed.count(), 2);
        QCOMPARE(store.marks().size(), 2);
        QCOMPARE(store.marks()[0].id, b);
        QCOMPARE(store.marks()[0].start, TimeUs(100));
        QCOMPARE(store.marks()[0].end, TimeUs(300));
        QCOMPARE(store.marks()[0].duration(), TimeUs(200));
        QCOMPARE(store.marks()[1].end, TimeUs(500));
        QCOMPARE(store.find(a)->start, TimeUs(500));
        QVERIFY(!store.find(99));

        /* Номер удалённой метки не выдаётся заново. */
        QVERIFY(store.remove(a));
        QVERIFY(!store.remove(a));
        QCOMPARE(store.add(late), 3);
    }

    void updateAndRemoveByAuthor()
    {
        MarkStore store;
        Mark mark;

        mark.start = 10;

        const int user = store.add(mark);

        mark.author = MarkAuthor::Agent;
        store.add(mark);
        store.add(mark);

        QSignalSpy changed(&store, &MarkStore::changed);
        Mark edited = *store.find(user);

        /* То же самое - не изменение. */
        QVERIFY(store.update(edited));
        QCOMPARE(changed.count(), 0);

        edited.text = QStringLiteral("описание");
        edited.start = 50;
        edited.visible = false;
        QVERIFY(store.update(edited));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(store.marks().last().id, user);
        QCOMPARE(store.find(user)->end, TimeUs(50));
        QVERIFY(!store.find(user)->visible);

        edited.id = 77;
        QVERIFY(!store.update(edited));

        QCOMPARE(store.removeByAuthor(MarkAuthor::Agent), 2);
        QCOMPARE(store.removeByAuthor(MarkAuthor::Agent), 0);
        QCOMPARE(store.marks().size(), 1);
        QCOMPARE(changed.count(), 2);

        store.setNote(QStringLiteral("стенд"));
        store.setNote(QStringLiteral("стенд"));
        QCOMPARE(changed.count(), 3);
        QVERIFY(!store.isEmpty());
        store.clear();
        QVERIFY(store.isEmpty());
        QCOMPARE(store.add(mark), 1);
    }

    void fileRoundTrip()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        MarkStore store;
        Mark point;
        Mark interval;

        point.start = 4360123000LL;
        point.signal = QStringLiteral("UTR 5/A/K_OK/STATE");
        point.text = QStringLiteral("залипание");
        interval.interval = true;
        interval.start = 100;
        interval.end = 400;
        interval.author = MarkAuthor::Agent;
        interval.visible = false;
        store.add(point);
        store.add(interval);
        store.remove(store.add(point));
        store.setNote(QStringLiteral("на 01:10 выдернули кабель"));

        const QString path = MarkStore::markFileFor(dir.filePath(QStringLiteral("захват.umrec")));
        QString error;

        QVERIFY(path.endsWith(QStringLiteral("захват.umrec.marks.json")));
        QVERIFY2(store.save(path, &error), qPrintable(error));

        MarkStore loaded;

        QVERIFY2(loaded.load(path, &error), qPrintable(error));
        QVERIFY(loaded.marks() == store.marks());
        QCOMPARE(loaded.note(), store.note());

        /* Счётчик номеров тоже сохраняется: номер удалённой третьей метки не выдаётся. */
        QCOMPARE(loaded.add(point), 4);
    }

    void badFilesAreRejectedAndHandEditsTolerated()
    {
        MarkStore store;
        Mark mark;
        QString error;

        store.add(mark);

        /* Не тот формат и более новая версия: содержимое остаётся прежним. */
        QVERIFY(!store.fromJson(QJsonObject{{QStringLiteral("format"), QStringLiteral("что-то")}}, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!store.fromJson(QJsonObject{{QStringLiteral("format"), QStringLiteral("unimon-marks")},
                                            {QStringLiteral("version"), 99}},
                                &error));
        QCOMPARE(store.marks().size(), 1);
        QVERIFY(!store.load(QStringLiteral("нет такого файла.json"), &error));

        /* Повтор номера и метка без номера пропускаются; nextId меньше занятых номеров исправляется. */
        QJsonArray marks;

        marks.append(QJsonObject{{QStringLiteral("id"), 5}, {QStringLiteral("startUs"), 10.0}});
        marks.append(QJsonObject{{QStringLiteral("id"), 5}, {QStringLiteral("startUs"), 20.0}});
        marks.append(QJsonObject{{QStringLiteral("startUs"), 30.0}});
        marks.append(QJsonObject{{QStringLiteral("id"), 2},
                                 {QStringLiteral("kind"), QStringLiteral("interval")},
                                 {QStringLiteral("startUs"), 9.0},
                                 {QStringLiteral("endUs"), 3.0},
                                 {QStringLiteral("author"), QStringLiteral("agent")}});

        QVERIFY(store.fromJson(QJsonObject{{QStringLiteral("format"), QStringLiteral("unimon-marks")},
                                           {QStringLiteral("version"), 1},
                                           {QStringLiteral("nextId"), 1},
                                           {QStringLiteral("marks"), marks}},
                               &error));
        QCOMPARE(store.marks().size(), 2);
        QCOMPARE(store.marks()[0].id, 2);
        QCOMPARE(store.marks()[0].start, TimeUs(3));
        QVERIFY(store.marks()[0].author == MarkAuthor::Agent);
        QVERIFY(store.marks()[0].visible);
        QCOMPARE(store.add(mark), 6);
    }

    void referencesReadLikeText()
    {
        Mark point;

        point.id = 3;
        point.start = TimeUs(4360) * 1000000 + 123000;
        point.signal = QStringLiteral("UTR 5/A/K_OK/STATE");
        point.text = QStringLiteral("залипание");
        QCOMPARE(markReference(point),
                 QStringLiteral("метка 3: момент 1:12:40.123000, сигнал UTR 5/A/K_OK/STATE - залипание"));

        Mark interval;

        interval.id = 4;
        interval.interval = true;
        interval.start = 2000000;
        interval.end = 2300000;
        QCOMPARE(markReference(interval), QStringLiteral("метка 4: интервал 2.000000 - 2.300000 (300 мс)"));

        QCOMPARE(momentReference(1500000, QString()), QStringLiteral("момент 1.500000"));
        QCOMPARE(momentReference(1500000, QStringLiteral("a/b/c")), QStringLiteral("момент 1.500000, сигнал a/b/c"));
    }
};

QTEST_GUILESS_MAIN(TestMarks)
#include "tst_marks.moc"
