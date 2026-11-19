/*
 * Воспроизведение архива: состояние на позиции, таймлайн, перемотка и
 * воспроизведение с событиями. Файл собирается напрямую через Recorder, чтобы
 * время приёма каждой датаграммы было известно точно.
 */

#include "testcapture.h"
#include "testschema.h"

#include "unimon/engine/player.h"
#include "unimon/io/recorder.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace um;

namespace {

constexpr TimeUs kSec = 1000000;
constexpr TimeUs kStart = 5 * kSec; // начало записи по монотонным часам

const QString kState = QStringLiteral("3A/CH/STATE");
const QString kDevice = QStringLiteral("3A");

/*
 * Файл на 10 секунд:
 *   0 с     - схема;
 *   1 с     - STATE = 1;
 *   2 с     - STATE = 2, дальше устройство молчит;
 *   10 с    - STATE = 0, время устройства пошло с нуля (перезапуск).
 */
QString writeFile(const QString &path)
{
    Recorder recorder;
    QVector<Datagram> batch;
    uint16_t seq = 0;

    recorder.start(path, kStart);

    for (const testschema::Bytes &m : testschema::schemaMessages(3, seq, 1 * kSec)) {
        batch.append(testschema::datagram(m, kStart));
    }

    batch.append(testschema::datagram(testschema::channelMessage(3, seq++, 2 * kSec, 1, 1, 10), kStart + 1 * kSec));
    batch.append(testschema::datagram(testschema::channelMessage(3, seq++, 3 * kSec, 2, 1, 20), kStart + 2 * kSec));
    batch.append(testschema::datagram(testschema::channelMessage(3, 0, kSec / 2, 0, 1, 30), kStart + 10 * kSec));

    recorder.write(batch);
    recorder.stop();

    return path;
}

} // namespace

class TestPlayer : public QObject
{
    Q_OBJECT

private:
    /* Каждая проверка идёт дважды: файл целиком и по участкам (индекс, контрольные точки) - итог один. */
    static void setMode(Player &player)
    {
        QFETCH_GLOBAL(bool, byParts);

        player.setArchiveMode(byParts ? Player::ArchiveMode::ByParts : Player::ArchiveMode::Whole);
    }

private slots:
    void initTestCase_data()
    {
        QTest::addColumn<bool>("byParts");

        QTest::newRow("целиком") << false;
        QTest::newRow("по участкам") << true;
    }

    void stateAtPosition()
    {
        QTemporaryDir dir;
        Player player;
        QSignalSpy cleared(&player, &StateView::cleared);
        QSignalSpy added(&player, &StateView::signalAdded);
        QString error;

        setMode(player);

        QVERIFY2(player.open(writeFile(dir.filePath(QStringLiteral("p.umrec"))), &error), qPrintable(error));

        QCOMPARE(cleared.count(), 1);
        QCOMPARE(added.count(), testschema::kSignalCount);
        QCOMPARE(player.duration(), 10 * kSec);
        QCOMPARE(player.position(), TimeUs(0));
        QVERIFY(player.fileNote().isEmpty());

        /* До первого отсчёта значения нет, связь неизвестна... */
        QVERIFY(player.hasSignal(kState));
        QVERIFY(!player.value(kState).valid);

        player.seek(kSec + kSec / 2);
        QCOMPARE(player.value(kState).raw, qint64(1));
        QCOMPARE(player.value(kState).timeUs, 1 * kSec);
        QCOMPARE(player.value(kState).wallMs, player.originWallMs() + 1000);
        QCOMPARE(player.device(kDevice).link, LinkState::Live);

        player.seek(2 * kSec + kSec / 2);
        QCOMPARE(player.value(kState).raw, qint64(2));
        QCOMPARE(player.value(kState).enumName, QStringLiteral("tran"));

        /* Молчание дольше таймаута - связи нет. */
        player.seek(7 * kSec);
        QCOMPARE(player.device(kDevice).link, LinkState::Silent);
        QCOMPARE(player.device(kDevice).lastSeenUs, 2 * kSec);

        player.setLinkTimeoutMs(10000);
        QCOMPARE(player.device(kDevice).link, LinkState::Live);
        player.setLinkTimeoutMs(3000);

        player.seek(player.duration());
        QCOMPARE(player.value(kState).raw, qint64(0));
        QCOMPARE(player.device(kDevice).restarts, quint32(1));

        /* Назад - значение снова пропадает. */
        QSignalSpy values(&player, &StateView::valuesChanged);

        player.seek(0);
        QVERIFY(!player.value(kState).valid);
        QVERIFY(!values.isEmpty());

        /* За пределы файла позиция не уходит. */
        player.seek(-5);
        QCOMPARE(player.position(), TimeUs(0));
        player.seek(100 * kSec);
        QCOMPARE(player.position(), 10 * kSec);
    }

    void timelineAndNavigation()
    {
        QTemporaryDir dir;
        Player player;

        setMode(player);

        QVERIFY(player.open(writeFile(dir.filePath(QStringLiteral("p.umrec")))));

        const QVector<Player::DeviceTimeline> lines = player.timeline();

        QCOMPARE(lines.size(), 1);
        QCOMPARE(lines.first().device, kDevice);
        QCOMPARE(lines.first().reception.size(), 2);
        QCOMPARE(lines.first().reception.first().startUs, TimeUs(0)); // схема - тоже приём
        QCOMPARE(lines.first().reception.first().endUs, 2 * kSec);
        QCOMPARE(lines.first().restarts, QVector<TimeUs>({10 * kSec}));

        QCOMPARE(player.nextChange(kState, 0), 1 * kSec);
        QCOMPARE(player.nextChange(kState, 1 * kSec), 2 * kSec);
        QCOMPARE(player.nextChange(kState, 10 * kSec), TimeUs(-1));
        QCOMPARE(player.previousChange(kState, 2 * kSec), 1 * kSec);
        QCOMPARE(player.previousChange(kState, 1 * kSec), TimeUs(-1));
        QCOMPARE(player.nextChange(QStringLiteral("no/such/signal"), 0), TimeUs(-1));

        const QVector<Value> all = player.history(kState, 0, 10 * kSec);

        QCOMPARE(all.size(), 3);
        QCOMPARE(all.at(0).raw, qint64(1));
        QCOMPARE(all.at(2).raw, qint64(0));

        /* Значение на начало промежутка и смены в нём. */
        const QVector<Value> part = player.history(kState, kSec + kSec / 2, 5 * kSec);

        QCOMPARE(part.size(), 2);
        QCOMPARE(part.at(0).timeUs, 1 * kSec);
        QCOMPARE(player.history(kState, 0, 10 * kSec, 1).size(), 1);
    }

    void playReportsRestart()
    {
        QTemporaryDir dir;
        Player player;
        QSignalSpy restarts(&player, &StateView::deviceRestarted);
        QSignalSpy playing(&player, &Player::playingChanged);
        QSignalSpy finished(&player, &Player::finished);
        QSignalSpy positions(&player, &Player::positionChanged);

        setMode(player);

        QVERIFY(player.open(writeFile(dir.filePath(QStringLiteral("p.umrec")))));

        /* Перемотка через перезапуск его не сообщает. */
        player.seek(player.duration());
        player.seek(0);
        QCOMPARE(restarts.count(), 0);

        player.setSpeed(50);
        player.play();
        QVERIFY(player.isPlaying());

        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);

        QVERIFY(!player.isPlaying());
        QCOMPARE(player.position(), player.duration());
        QCOMPARE(playing.count(), 2);
        QCOMPARE(restarts.count(), 1);
        QCOMPARE(restarts.first().at(0).toString(), kDevice);
        QCOMPARE(restarts.first().at(1).value<TimeUs>(), 10 * kSec);
        QVERIFY(positions.count() > 2);

        /* С конца - сначала. */
        player.play();
        QVERIFY(player.position() < player.duration());
        player.pause();
    }

    void badFileKeepsCurrent()
    {
        QTemporaryDir dir;
        Player player;
        QString error;
        const QString junk = dir.filePath(QStringLiteral("junk.umrec"));
        QFile f(junk);

        setMode(player);

        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("not a capture");
        f.close();

        QVERIFY(player.open(writeFile(dir.filePath(QStringLiteral("p.umrec")))));
        QVERIFY(!player.open(junk, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(player.isOpen());
        QVERIFY(player.hasSignal(kState));

        player.close();
        QVERIFY(!player.isOpen());
        QVERIFY(player.signalPaths().isEmpty());
    }

    void severalFilesAsOne()
    {
        using testcapture::kStep;
        using testcapture::kWall;
        using testcapture::writeCapture;

        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        const QString overlap = dir.filePath(QStringLiteral("overlap.umrec"));
        const QString adc = testcapture::kAdc;
        const QString device = testcapture::kDevice;
        testcapture::Stream stream;
        Player player;
        QString error;

        setMode(player);

        /* Архив нарезан хостом: b начат там, где кончился a; схема - только в a. */
        QVERIFY(writeCapture(a, kStart, kWall, stream.schema(kStart, kSec) + stream.data(kStart, kStart + 10 * kSec, kSec)));
        QVERIFY(writeCapture(b, kStart + 10 * kSec, kWall + 10001,
                             stream.data(kStart + 10 * kSec, kStart + 20 * kSec, 11 * kSec)));

        MarkStore marks;

        marks.add(Mark());
        marks.setNote(QStringLiteral("стенд 2"));
        QVERIFY(marks.save(MarkStore::markFileFor(a)));

        Mark late;

        late.start = 2 * kSec;
        late.text = QStringLiteral("в b");
        marks.clear();
        marks.add(late);
        QVERIFY(marks.save(MarkStore::markFileFor(b)));

        QVERIFY2(player.open(QStringList{b, a}, &error), qPrintable(error));
        QCOMPARE(player.files(), QStringList({a, b}));
        QCOMPARE(player.file(), a);
        QCOMPARE(player.duration(), 19 * kSec + 9 * kStep);
        QCOMPARE(player.originWallMs(), kWall);
        QVERIFY2(player.fileNote().isEmpty(), qPrintable(player.fileNote()));

        player.seek(15 * kSec);
        QCOMPARE(player.value(adc).raw, qint64(150));
        QCOMPARE(player.value(adc).timeUs, 15 * kSec);
        QCOMPARE(player.device(device).link, LinkState::Live);
        QCOMPARE(player.device(device).restarts, quint32(0));

        const QVector<Player::DeviceTimeline> timeline = player.timeline();

        QCOMPARE(timeline.size(), 1);
        QCOMPARE(timeline[0].reception.size(), 1);
        QVERIFY(timeline[0].restarts.isEmpty());

        /* Метки обоих файлов на общей оси, описание - одного файла. */
        QCOMPARE(player.marks().size(), 2);
        QCOMPARE(player.marks()[1].start, 12 * kSec);
        QCOMPARE(player.marks()[1].text, QStringLiteral("в b"));
        QVERIFY(player.marks()[0].id != player.marks()[1].id);
        QCOMPARE(player.note(), QStringLiteral("стенд 2"));

        /* Перекрывающиеся файлы не открываются, открытый архив остаётся. */
        QVERIFY(writeCapture(overlap, kStart + 2 * kSec, kWall + 2000, stream.data(kStart + 2 * kSec, kStart + 3 * kSec, kSec)));
        QVERIFY(!player.open(QStringList{a, overlap}, &error));
        QVERIFY2(error.contains(QStringLiteral("перекрываются")), qPrintable(error));
        QCOMPARE(player.files(), QStringList({a, b}));
    }

    void exportCsv()
    {
        QTemporaryDir dir;
        Player player;
        QString error;
        const QString csv = dir.filePath(QStringLiteral("p.csv"));
        CsvExportOptions options;

        setMode(player);

        options.signalPaths = QStringList({kState});
        options.form = CsvForm::Long;
        options.timeMode = TimeMode::Pc;
        options.bom = false;

        /* Без открытого файла - ошибка, файла нет. */
        QVERIFY(!player.exportCsv(csv, options, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFile::exists(csv));

        QVERIFY(player.open(writeFile(dir.filePath(QStringLiteral("p.umrec")))));
        QVERIFY2(player.exportCsv(csv, options, &error), qPrintable(error));

        QFile file(csv);

        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("time, s;signal;value;unit\r\n"
                                            "1,000000;3A/CH/STATE;recv;\r\n"
                                            "2,000000;3A/CH/STATE;tran;\r\n"
                                            "10,000000;3A/CH/STATE;idle;\r\n"));
        file.close();

        /* Отмена: файл не меняется. */
        QVERIFY(!player.exportCsv(csv, options, &error, [](qint64, qint64) { return false; }));
        QVERIFY(!error.isEmpty());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().startsWith("time, s;"));
    }
};

QTEST_MAIN(TestPlayer)
#include "tst_player.moc"
