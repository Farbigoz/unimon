/*
 * Запись архива в папку (ArchiveFolder): нарезка по размеру и по границам
 * периода местного времени, имена частей, самодостаточность частей и их
 * склейка в один захват, кольцо по объёму и возрасту, безопасность удаления,
 * сторож свободного места в режимах Stop и Ring и у одиночного файла.
 *
 * Календарь и свободное место подставляются (setClock, setFreeSpaceQuery), таймер
 * выключен: проверки зовутся напрямую (poll), ждать часами не нужно.
 */

#include "testcapture.h"

#include "unimon/core/marks.h"
#include "unimon/engine/player.h"
#include "unimon/io/archivefolder.h"
#include "unimon/io/archivewriter.h"

#include <QDateTime>
#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace um;

namespace {

const QString kState = QStringLiteral("3A/CH/STATE");
const QString kAdc = QStringLiteral("3A/CH/ADC");
const QString kDevice = QStringLiteral("3A");

/* Местное время как мс от 1970: календарь для подстановки. */
qint64 localMs(const int y, const int mo, const int d, const int h, const int mi, const int s, const int ms = 0)
{
    return QDateTime(QDate(y, mo, d), QTime(h, mi, s, ms)).toMSecsSinceEpoch();
}

/* Поток устройства 3 со временем приёма "сейчас" по монотонным часам; время устройства идёт вровень. */
struct Feed {
    uint16_t seq = 0;
    int counter = 0;
    TimeUs base = monoNowUs();

    uint64_t dev(const TimeUs pc) const { return static_cast<uint64_t>(1000000 + pc - base); }

    QVector<Datagram> schema()
    {
        const TimeUs pc = monoNowUs();
        QVector<Datagram> out;

        for (const testschema::Bytes &m : testschema::schemaMessages(3, seq, dev(pc))) {
            out.append(testschema::datagram(m, pc));
        }

        return out;
    }

    QVector<Datagram> data(const int n = 1)
    {
        QVector<Datagram> out;

        for (int i = 0; i < n; i++) {
            const TimeUs pc = monoNowUs();

            out.append(testschema::datagram(testschema::channelMessage(3, seq++, dev(pc), static_cast<uint64_t>(counter % 3), 1,
                                                                       counter),
                                            pc));
            counter++;
        }

        return out;
    }
};

/* Запись в папку с подставленными часами и местом; таймер выключен. */
struct Rig {
    ArchiveWriter writer;
    ArchiveFolder folder{&writer};
    qint64 clockMs = localMs(2026, 11, 19, 10, 20, 30);
    qint64 freeBytes = 1000 * kGiB;

    Rig()
    {
        folder.setPollIntervalMs(0);
        folder.setClock([this] { return clockMs; });
        folder.setFreeSpaceQuery([this](const QString &) { return freeBytes; });
    }
};

ArchiveFolderOptions folderOptions(const QString &dir)
{
    ArchiveFolderOptions o;

    o.folder = dir;
    o.partSeconds = 0;
    o.maxPartBytes = 0;

    return o;
}

/* Готовая часть архива: файл захвата с заданным началом по календарю и nData датаграммами. */
QString makePart(const QDir &dir, const QString &name, const qint64 startWallMs, const int nData = 50)
{
    testcapture::Stream stream;
    QVector<Datagram> batch = stream.schema(0, 0);

    batch += stream.data(0, nData * testcapture::kStep, 0);

    const QString path = dir.filePath(name);

    /* Без сжатия: размеры частей в тестах кольца - как у несжатого потока. */
    return testcapture::writeCapture(path, 0, startWallMs, batch, RecordCodec::None) ? path : QString();
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);

    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool setModified(const QString &path, const qint64 ms)
{
    QFile file(path);

    return file.open(QIODevice::ReadWrite) && file.setFileTime(QDateTime::fromMSecsSinceEpoch(ms), QFileDevice::FileModificationTime);
}

QStringList names(const QStringList &paths)
{
    QStringList out;

    for (const QString &path : paths) {
        out.append(QFileInfo(path).fileName());
    }

    return out;
}

qint64 folderBytes(const QString &dir)
{
    qint64 total = 0;

    for (const QFileInfo &info : QDir(dir).entryInfoList(QDir::Files)) {
        total += info.size();
    }

    return total;
}

} // namespace

class TestArchiveFolder : public QObject
{
    Q_OBJECT

private slots:
    void rotationBySizeKeepsEveryDatagramOnce()
    {
        QTemporaryDir dir;
        Rig rig;
        Feed feed;
        ArchiveFolderOptions options = folderOptions(dir.path());
        QString error;

        options.maxPartBytes = 3000;

        QSignalSpy started(&rig.folder, &ArchiveFolder::partStarted);
        QSignalSpy closed(&rig.folder, &ArchiveFolder::partClosed);

        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        QVERIFY(rig.folder.isFolder());
        QCOMPARE(started.count(), 1);

        const int schemaMessages = feed.schema().size();

        feed.seq = 0;
        rig.folder.write(feed.schema());

        constexpr int kData = 300;

        for (int i = 0; i < kData; i++) {
            rig.folder.write(feed.data());
        }

        const QStringList parts = rig.folder.parts();

        rig.folder.close();

        QVERIFY2(parts.size() >= 4, qPrintable(parts.join(' ')));
        QCOMPARE(started.count(), parts.size());
        QCOMPARE(closed.count(), parts.size());
        QCOMPARE(archiveParts(dir.path()), parts);

        /*
         * Предел - по несжатому объёму начатого блока: часть режется, когда записи
         * доросли до предела, и превышает его не больше чем на одну пачку (здесь
         * пачка - одна датаграмма). На диске сжатая часть меньше.
         */
        for (int i = 0; i + 1 < parts.size(); i++) {
            RecordReader reader;
            qint64 raw = 0;

            QVERIFY(reader.open(parts[i]));

            for (const RecordBlock &block : reader.blocks()) {
                raw += block.rawBytes;
            }

            QVERIFY2(raw >= options.maxPartBytes - 100 && raw < options.maxPartBytes + 100, qPrintable(QString::number(raw)));
            QVERIFY(QFileInfo(parts[i]).size() < options.maxPartBytes + 200);
        }

        /* Каждая часть самодостаточна: схемы в её начале, она разбирается сама по себе, со всеми своими данными. */
        quint64 alone = 0;

        for (const QString &part : parts) {
            Player player;

            QVERIFY2(player.open(part, &error), qPrintable(error));
            QVERIFY2(player.hasSignal(kState), qPrintable(part));
            QVERIFY(player.fileNote().isEmpty());
            alone += player.device(kDevice).packets;
        }

        QCOMPARE(alone, quint64(kData + schemaMessages));

        /* Все части - один захват: каждая датаграмма ровно один раз, ни разрыва, ни перезапуска. */
        Player player;

        QVERIFY2(player.open(parts, &error), qPrintable(error));
        QCOMPARE(player.files(), parts);
        QCOMPARE(player.history(kAdc, 0, player.duration(), kData + 10).size(), kData);
        QCOMPARE(player.device(kDevice).restarts, quint32(0));
        QCOMPARE(player.device(kDevice).lostPackets, quint64(0));
        QCOMPARE(player.device(kDevice).packets, quint64(kData + schemaMessages));
        QCOMPARE(player.timeline().size(), 1);
        QCOMPARE(player.timeline().first().reception.size(), 1);
    }

    void rotationAtPeriodBoundaries()
    {
        QTemporaryDir dir;
        Rig rig;
        Feed feed;
        ArchiveFolderOptions options = folderOptions(dir.path());
        QString error;

        options.partSeconds = 3600;
        rig.clockMs = localMs(2026, 11, 19, 13, 59, 58, 400);

        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        rig.folder.write(feed.schema());
        rig.folder.write(feed.data());

        /* Первая часть короче: кончается на ближайшей границе часа. */
        rig.clockMs = localMs(2026, 11, 19, 13, 59, 59, 999);
        rig.folder.write(feed.data());
        QCOMPARE(rig.folder.parts().size(), 1);

        rig.clockMs = localMs(2026, 11, 19, 14, 0, 0, 20);
        rig.folder.write(feed.data());
        QCOMPARE(names(rig.folder.parts()),
                 QStringList({"unimon_2026-11-19_13-59-58.umrec", "unimon_2026-11-19_14-00-00.umrec"}));

        /* Следующая граница - через час; без данных часть кончается по проверке таймера. */
        rig.clockMs = localMs(2026, 11, 19, 14, 59, 59);
        rig.folder.poll();
        QCOMPARE(rig.folder.parts().size(), 2);

        rig.clockMs = localMs(2026, 11, 19, 15, 0, 3);
        rig.folder.poll();
        QCOMPARE(names(rig.folder.parts()).last(), QStringLiteral("unimon_2026-11-19_15-00-03.umrec"));
        QCOMPARE(rig.folder.status().fileStartMs, rig.clockMs);

        rig.folder.write(feed.data());
        rig.folder.close();

        /* Нарезка по времени тоже ничего не теряет. */
        Player player;

        QVERIFY2(player.open(archiveParts(dir.path()), &error), qPrintable(error));
        QCOMPARE(player.history(kAdc, 0, player.duration()).size(), 4);
        QCOMPARE(player.device(kDevice).restarts, quint32(0));

        /* 15 минут - границы чч:00, чч:15...; период, не делящий сутки, обрывается в полночь. */
        QTemporaryDir dir2;

        options.folder = dir2.path();
        options.partSeconds = 15 * 60;
        rig.clockMs = localMs(2026, 11, 19, 14, 7, 0);
        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        rig.clockMs = localMs(2026, 11, 19, 14, 14, 59);
        rig.folder.poll();
        QCOMPARE(rig.folder.parts().size(), 1);
        rig.clockMs = localMs(2026, 11, 19, 14, 15, 0);
        rig.folder.poll();
        QCOMPARE(rig.folder.parts().size(), 2);
        rig.folder.close();

        QTemporaryDir dir3;

        options.folder = dir3.path();
        options.partSeconds = 7 * 3600;
        rig.clockMs = localMs(2026, 11, 19, 23, 30, 0);
        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        rig.clockMs = localMs(2026, 11, 19, 23, 59, 59);
        rig.folder.poll();
        QCOMPARE(rig.folder.parts().size(), 1);
        rig.clockMs = localMs(2026, 11, 20, 0, 0, 1);
        rig.folder.poll();
        QCOMPARE(names(rig.folder.parts()).last(), QStringLiteral("unimon_2026-11-20_00-00-01.umrec"));
        rig.folder.close();
    }

    void namesAndCollisionSuffix()
    {
        QTemporaryDir dir;
        Rig rig;
        ArchiveFolderOptions options = folderOptions(dir.path());
        QString error;

        options.prefix = QStringLiteral("stand2");
        rig.clockMs = localMs(2026, 11, 19, 9, 5, 7);

        for (int i = 0; i < 3; i++) {
            QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
            QTest::qWait(2); // начала записи различимы по календарю
        }

        rig.folder.close();

        QCOMPARE(names(archiveParts(dir.path(), QStringLiteral("stand2"))),
                 QStringList({"stand2_2026-11-19_09-05-07.umrec", "stand2_2026-11-19_09-05-07_2.umrec",
                              "stand2_2026-11-19_09-05-07_3.umrec"}));
        QCOMPARE(archivePrefixes(dir.path()), QStringList({"stand2"}));

        /* Номер удалённой части новой не достаётся: имена идут по порядку времени. */
        QVERIFY(QFile::remove(dir.filePath(QStringLiteral("stand2_2026-11-19_09-05-07_2.umrec"))));
        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        QCOMPARE(QFileInfo(rig.folder.status().file).fileName(), QStringLiteral("stand2_2026-11-19_09-05-07_4.umrec"));
        rig.folder.close();

        /* Папка создаётся сама; плохая приставка и отрицательный предел - ошибка. */
        options.folder = dir.filePath(QStringLiteral("new/deeper"));
        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        QVERIFY(QFileInfo(options.folder).isDir());
        rig.folder.close();

        options.prefix = QStringLiteral("a/b");
        QVERIFY(!rig.folder.start(options, monoNowUs(), &error));
        QVERIFY(error.contains(QStringLiteral("приставка")));
        QVERIFY(!rig.writer.isRecording());

        options.prefix = QStringLiteral("unimon");
        options.folder.clear();
        QVERIFY(!rig.folder.start(options, monoNowUs(), &error));
        QVERIFY(!rig.folder.isFolder());
    }

    void noteGoesIntoEveryPart()
    {
        QTemporaryDir dir;
        Rig rig;
        Feed feed;
        ArchiveFolderOptions options = folderOptions(dir.path());
        QString error;

        options.maxPartBytes = 1500;
        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        rig.folder.write(feed.schema());
        QVERIFY(rig.folder.setNote(QStringLiteral("стенд 2"), &error));

        for (int i = 0; i < 60; i++) {
            rig.folder.write(feed.data());
        }

        const QStringList parts = rig.folder.parts();

        rig.folder.close();
        QVERIFY(parts.size() >= 2);

        for (const QString &part : parts) {
            MarkStore marks;

            QVERIFY2(marks.load(MarkStore::markFileFor(part), &error), qPrintable(part + ": " + error));
            QCOMPARE(marks.note(), QStringLiteral("стенд 2"));
        }

        /* Одно описание у всех частей показывается один раз, а не строкой на часть. */
        Player player;

        QVERIFY2(player.open(parts, &error), qPrintable(error));
        QCOMPARE(player.note(), QStringLiteral("стенд 2"));
    }

    void ringByBytesDeletesOldestOnlyAndTheirMarks()
    {
        QTemporaryDir dir;
        const QDir d(dir.path());
        const qint64 day = 24LL * 3600 * 1000;
        const qint64 t0 = localMs(2026, 1, 10, 10, 0, 0);
        const QString p1 = makePart(d, "unimon_2026-01-10_10-00-00.umrec", t0);
        const QString p2 = makePart(d, "unimon_2026-01-11_10-00-00.umrec", t0 + day);
        const QString p3 = makePart(d, "unimon_2026-01-12_10-00-00_2.umrec", t0 + 2 * day);
        const QString p4 = makePart(d, "unimon_2026-01-13_10-00-00.umrec", t0 + 3 * day);

        QVERIFY(!p1.isEmpty() && !p2.isEmpty() && !p3.isEmpty() && !p4.isEmpty());

        /* Метки частей и чужое: оно не удаляется никогда. */
        for (const QString &part : {p1, p2, p3, p4}) {
            QVERIFY(writeFile(MarkStore::markFileFor(part), "{}"));
        }

        const QStringList foreign = {
            d.filePath("notes.txt"),
            d.filePath("unimon_garbage.umrec"),
            d.filePath("unimon_2020-01-01_00-00-00.umrec"), // имя по образцу, но не захват
            d.filePath("unimon_2020-01-01_00-00-00.umrec.bak"),
            d.filePath("UNIMONX_2020-01-01_00-00-00.umrec"),
        };

        for (const QString &path : foreign) {
            QVERIFY(writeFile(path, QByteArray(5000, 'x')));
        }

        const QString otherPrefix = makePart(d, "other_2020-01-01_00-00-00.umrec", t0 - 100 * day);
        const QString sub = d.filePath("unimon_2020-01-02_00-00-00.umrec");

        QVERIFY(d.mkdir("unimon_2020-01-02_00-00-00.umrec")); // каталог с именем части
        QVERIFY(!otherPrefix.isEmpty());

        const qint64 partBytes = QFileInfo(p1).size();

        Rig rig;
        Feed feed;
        ArchiveFolderOptions options = folderOptions(dir.path());
        QString error;
        QSignalSpy deleted(&rig.folder, &ArchiveFolder::partDeleted);

        options.limit = ArchiveLimit::Ring;
        options.ringMaxBytes = 2 * partBytes + 2000; // две старые части и начало текущей

        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));

        /* Старт соблюдает предел сразу: ушли две самые старые, вместе с метками. */
        QCOMPARE(deleted.count(), 2);
        QCOMPARE(deleted[0][0].toString(), p1);
        QCOMPARE(deleted[1][0].toString(), p2);
        QVERIFY(!QFileInfo::exists(p1) && !QFileInfo::exists(MarkStore::markFileFor(p1)));
        QVERIFY(!QFileInfo::exists(p2) && !QFileInfo::exists(MarkStore::markFileFor(p2)));
        QVERIFY(QFileInfo::exists(p3) && QFileInfo::exists(MarkStore::markFileFor(p3)));

        const QString current = rig.folder.status().file;

        QCOMPARE(rig.folder.parts(), QStringList({p3, p4, current}));
        QCOMPARE(rig.folder.status().parts, 3);

        /* Текущая часть растёт - на проверке уходят следующие по старшинству; текущая - никогда. */
        rig.folder.write(feed.schema());

        for (int i = 0; i < 400; i++) {
            rig.folder.write(feed.data());
        }

        /* Объём текущей части - вместе с несжатым начатым блоком. */
        QVERIFY(rig.writer.size() > options.ringMaxBytes);
        rig.folder.poll();
        QCOMPARE(deleted.count(), 4);
        QVERIFY(!QFileInfo::exists(p3) && !QFileInfo::exists(p4));
        QVERIFY(QFileInfo::exists(current));
        QCOMPARE(rig.folder.parts(), QStringList({current}));
        QVERIFY(rig.writer.isRecording());

        rig.folder.poll();
        QCOMPARE(deleted.count(), 4);
        rig.folder.close();

        for (const QString &path : foreign) {
            QVERIFY2(QFileInfo::exists(path), qPrintable(path));
            QCOMPARE(QFileInfo(path).size(), qint64(5000));
        }

        QVERIFY(QFileInfo::exists(otherPrefix));
        QVERIFY(QFileInfo(sub).isDir());
    }

    void ringByDaysDeletesExpiredParts()
    {
        QTemporaryDir dir;
        const QDir d(dir.path());
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 day = 24LL * 3600 * 1000;
        const QString old10 = makePart(d, "unimon_2026-11-01_00-00-00.umrec", now - 10 * day);
        const QString old5 = makePart(d, "unimon_2026-11-06_00-00-00.umrec", now - 5 * day);
        const QString old1 = makePart(d, "unimon_2026-11-10_00-00-00.umrec", now - 1 * day);

        QVERIFY(setModified(old10, now - 10 * day + 3600000));
        QVERIFY(setModified(old5, now - 5 * day + 3600000));
        QVERIFY(setModified(old1, now - 1 * day + 3600000));
        QVERIFY(writeFile(MarkStore::markFileFor(old10), "{}"));

        Rig rig;
        ArchiveFolderOptions options = folderOptions(dir.path());
        QString error;
        QSignalSpy deleted(&rig.folder, &ArchiveFolder::partDeleted);

        rig.clockMs = now;
        options.limit = ArchiveLimit::Ring;
        options.ringMaxBytes = 0;
        options.ringMaxDays = 3;

        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        QCOMPARE(deleted.count(), 2);
        QVERIFY(!QFileInfo::exists(old10) && !QFileInfo::exists(MarkStore::markFileFor(old10)));
        QVERIFY(!QFileInfo::exists(old5));
        QVERIFY(QFileInfo::exists(old1));

        /* Прошли ещё сутки с лишним: на проверке уходит и третья. */
        rig.clockMs = now + 2 * day + 2 * 3600000;
        rig.folder.poll();
        QCOMPARE(deleted.count(), 3);
        QVERIFY(!QFileInfo::exists(old1));
        QVERIFY(rig.writer.isRecording());
        rig.folder.close();

        /* Без кольца (Stop) пределы не действуют: старое не удаляется. */
        const QString kept = makePart(d, "unimon_2026-10-01_00-00-00.umrec", now - 50 * day);

        QVERIFY(setModified(kept, now - 50 * day));
        options.limit = ArchiveLimit::Stop;
        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        rig.folder.poll();
        QVERIFY(QFileInfo::exists(kept));
        rig.folder.close();
    }

    void freeSpaceGuardInStopMode()
    {
        QTemporaryDir dir;
        Rig rig;
        Feed feed;
        ArchiveFolderOptions options = folderOptions(dir.path());
        QString error;
        QSignalSpy low(&rig.folder, &ArchiveFolder::spaceLow);
        QSignalSpy state(&rig.folder, &ArchiveFolder::stateChanged);
        QSignalSpy closed(&rig.folder, &ArchiveFolder::partClosed);

        /* Меньше минимума - не начинается. */
        rig.freeBytes = kGiB;
        QVERIFY(!rig.folder.start(options, monoNowUs(), &error));
        QVERIFY2(error.contains(QStringLiteral("меньше минимума 2 ГБ")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("запись не начата")), qPrintable(error));
        QVERIFY(!rig.writer.isRecording());
        QVERIFY(archiveParts(dir.path()).isEmpty());

        /* Меньше порога предупреждения - сигнал сразу и один раз. */
        rig.freeBytes = 3 * kGiB;
        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        QCOMPARE(low.count(), 1);
        QCOMPARE(low[0][0].toLongLong(), 3 * kGiB);
        QVERIFY(rig.folder.status().spaceLow);
        rig.folder.write(feed.schema());
        rig.folder.poll();
        rig.folder.poll();
        QCOMPARE(low.count(), 1);

        /* Место освободилось - предупреждение снова взведено; кончается опять - снова сигнал. */
        rig.freeBytes = 8 * kGiB;
        rig.folder.poll();
        QVERIFY(!rig.folder.status().spaceLow);
        QCOMPARE(rig.folder.status().freeBytes, 8 * kGiB);
        rig.freeBytes = 6 * kGiB;
        rig.folder.poll();
        QCOMPARE(low.count(), 2);

        /* Меньше минимума - запись останавливается с понятной ошибкой. */
        const QString part = rig.folder.status().file;

        state.clear();
        rig.freeBytes = kGiB + 512 * 1024 * 1024;
        rig.folder.poll();
        QVERIFY(!rig.writer.isRecording());
        QVERIFY(!rig.folder.isFolder());
        QCOMPARE(state.count(), 1);
        QCOMPARE(state[0][0].toBool(), false);
        QCOMPARE(state[0][1].toString(), part);

        const QString stop = state[0][2].toString();

        QVERIFY2(stop.contains(QStringLiteral("свободно 1.5 ГБ - меньше минимума 2 ГБ")), qPrintable(stop));
        QVERIFY2(stop.contains(QStringLiteral("запись остановлена")), qPrintable(stop));
        QCOMPARE(closed.count(), 1);

        /* Остановленная запись дальше ничего не пишет и сама не возобновляется. */
        rig.freeBytes = 100 * kGiB;
        rig.folder.write(feed.data());
        rig.folder.poll();
        QVERIFY(!rig.writer.isRecording());
        QCOMPARE(archiveParts(dir.path()).size(), 1);
    }

    void freeSpaceGuardInRingMode()
    {
        QTemporaryDir dir;
        const QDir d(dir.path());
        const qint64 day = 24LL * 3600 * 1000;
        const qint64 t0 = localMs(2026, 1, 10, 10, 0, 0);
        QStringList old;

        for (int i = 0; i < 4; i++) {
            old.append(makePart(d, QStringLiteral("unimon_2026-01-1%1_10-00-00.umrec").arg(i), t0 + i * day, 200));
            QVERIFY(!old.last().isEmpty());
        }

        QVERIFY(writeFile(d.filePath("keep.txt"), QByteArray(20000, 'k')));

        const qint64 partBytes = QFileInfo(old.first()).size();
        Rig rig;
        Feed feed;
        ArchiveFolderOptions options = folderOptions(dir.path());
        QString error;
        QSignalSpy deleted(&rig.folder, &ArchiveFolder::partDeleted);
        QSignalSpy state(&rig.folder, &ArchiveFolder::stateChanged);

        /* Свободное место - то, что осталось на "диске" после файлов папки. */
        qint64 capacity = 0;

        rig.folder.setFreeSpaceQuery([&](const QString &) { return capacity - folderBytes(dir.path()); });

        options.limit = ArchiveLimit::Ring;
        options.ringMaxBytes = 0;
        options.minFreeBytes = 10 * partBytes; // "свободно" ниже не уходит в минус: минус - "неизвестно"
        options.warnFreeBytes = options.minFreeBytes;

        /* Чтобы набрать минимум, нужно убрать две самые старые части. */
        capacity = folderBytes(dir.path()) + options.minFreeBytes - partBytes - partBytes / 2;
        QVERIFY2(rig.folder.start(options, monoNowUs(), &error), qPrintable(error));
        QCOMPARE(deleted.count(), 2);
        QCOMPARE(deleted[0][0].toString(), old[0]);
        QCOMPARE(deleted[1][0].toString(), old[1]);
        QVERIFY(rig.folder.status().freeBytes >= options.minFreeBytes);

        /* Места мало, а старых частей не осталось: удаляется всё старое, затем запись останавливается. */
        rig.folder.write(feed.schema());
        capacity = folderBytes(dir.path()) + options.minFreeBytes - 3 * partBytes;
        rig.folder.poll();
        QCOMPARE(deleted.count(), 4);
        QVERIFY(!rig.writer.isRecording());
        QVERIFY(!state.isEmpty());

        const QString stop = state.last()[2].toString();

        QVERIFY2(stop.contains(QStringLiteral("старых частей архива для удаления не осталось")), qPrintable(stop));
        QVERIFY(QFileInfo::exists(d.filePath("keep.txt")));
        QCOMPARE(archiveParts(dir.path()).size(), 1); // осталась только бывшая текущая
    }

    void singleFileGuard()
    {
        QTemporaryDir dir;
        Rig rig;
        Feed feed;
        const QString path = dir.filePath(QStringLiteral("capture.umrec"));
        QString error;
        QSignalSpy low(&rig.folder, &ArchiveFolder::spaceLow);
        QSignalSpy state(&rig.folder, &ArchiveFolder::stateChanged);

        rig.folder.setSpaceLimits(kGiB, 3 * kGiB);

        rig.freeBytes = kGiB / 2;
        QVERIFY(!rig.folder.openFile(path, monoNowUs(), &error));
        QVERIFY2(error.contains(QStringLiteral("меньше минимума 1 ГБ")), qPrintable(error));
        QVERIFY(!QFileInfo::exists(path));

        rig.freeBytes = 2 * kGiB;
        QVERIFY2(rig.folder.openFile(path, monoNowUs(), &error), qPrintable(error));
        QVERIFY(!rig.folder.isFolder());
        QCOMPARE(low.count(), 1);
        QCOMPARE(rig.folder.status().file, path);
        QVERIFY(rig.folder.status().folder.isEmpty());

        rig.folder.write(feed.schema());
        rig.folder.write(feed.data(5));
        rig.folder.poll();
        QCOMPARE(low.count(), 1);

        state.clear();
        rig.freeBytes = kGiB - 1;
        rig.folder.poll();
        QVERIFY(!rig.writer.isRecording());
        QCOMPARE(state.count(), 1);
        QCOMPARE(state[0][1].toString(), path);
        QVERIFY(state[0][2].toString().contains(QStringLiteral("запись остановлена")));

        /* Записанное до остановки цело. */
        Player player;

        QVERIFY2(player.open(path, &error), qPrintable(error));
        QCOMPARE(player.history(kAdc, 0, player.duration()).size(), 5);

        /* Неизвестное место (-1) записи не мешает. */
        rig.freeBytes = -1;
        QVERIFY2(rig.folder.openFile(path, monoNowUs(), &error), qPrintable(error));
        rig.folder.poll();
        QVERIFY(rig.writer.isRecording());
        rig.folder.close();
    }
};

QTEST_MAIN(TestArchiveFolder)
#include "tst_archivefolder.moc"
