/*
 * Пример программы-хоста на unimon::engine.
 *
 *   unimon_host_example live --udp 12345 [--archive D:/arch] [--split-min 60] [--watch 3A/CH/STATE ...]
 *   unimon_host_example live --udp 12345 --folder D:/arch [--ring-gb 100] [--ring-days 30]
 *   unimon_host_example play D:/arch/run_2026-11-19_14-00-00.umrec [D:/arch/run_2026-11-19_15-00-00.umrec ...] [--speed 10]
 *
 * live - живой приём: печатает состояние связи, перезапуски и значения
 *        отслеживаемых сигналов, пишет архив; при потере связи ставит метку в
 *        архив (журнал ведёт хост, не библиотека). Архив --archive хост нарезает
 *        по времени сам, своим таймером; архив --folder нарезает библиотека:
 *        часовые части, кольцо по объёму и возрасту, остановка или удаление
 *        старых частей, когда кончается место.
 * play - воспроизведение архива с печатью тех же событий; несколько файлов
 *        нарезки воспроизводятся как один архив.
 */

#include "unimon/engine/monitor.h"
#include "unimon/engine/player.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QTimer>

#include <cstdio>

using namespace um;

namespace {

QString linkName(const LinkState link)
{
    switch (link) {
    case LinkState::Live:
        return QStringLiteral("на связи");
    case LinkState::Silent:
        return QStringLiteral("НЕТ СВЯЗИ");
    case LinkState::Unknown:
        break;
    }

    return QStringLiteral("неизвестно");
}

void print(const QString &line)
{
    std::printf("%s\n", line.toLocal8Bit().constData());
    std::fflush(stdout);
}

QString clock(const qint64 wallMs)
{
    return QDateTime::fromMSecsSinceEpoch(wallMs).toString(QStringLiteral("HH:mm:ss.zzz"));
}

/* Печать событий - одна и та же для живого приёма и воспроизведения. */
void connectPrinting(StateView *view, const QStringList &watch)
{
    QObject::connect(view, &StateView::deviceAdded, [](const QString &name) { print("устройство: " + name); });

    QObject::connect(view, &StateView::deviceLinkChanged, [](const QString &name, const LinkState link) {
        print(QStringLiteral("связь %1: %2").arg(name, linkName(link)));
    });

    QObject::connect(view, &StateView::deviceRestarted, [view](const QString &name, const TimeUs at) {
        print(QStringLiteral("перезапуск %1 в %2").arg(name, clock(view->toWallMs(at))));
    });

    QObject::connect(view, &StateView::signalRemoved, [](const QString &path) { print("сигнал пропал: " + path); });

    QObject::connect(view, &StateView::valuesChanged, [watch](const QVector<Value> &values) {
        for (const Value &v : values) {
            if (!watch.isEmpty() && !watch.contains(v.path)) {
                continue;
            }

            print(QStringLiteral("%1  %2 = %3").arg(v.valid ? clock(v.wallMs) : QStringLiteral("--:--:--.---"), v.path,
                                                    v.valid ? v.text : QStringLiteral("нет значения")));
        }
    });
}

QString archivePath(const QString &dir)
{
    return QDir(dir).filePath(
        QStringLiteral("run_%1.umrec").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"))));
}

int live(QCoreApplication &app, const QStringList &args)
{
    quint16 udp = 12345;
    QString archiveDir;
    QString folder;
    int splitMin = 60;
    int ringGb = 0;
    int ringDays = 0;
    QStringList watch;

    for (int i = 0; i + 1 < args.size(); i++) {
        if (args[i] == "--udp") {
            udp = static_cast<quint16>(args[++i].toUInt());
        } else if (args[i] == "--archive") {
            archiveDir = args[++i];
        } else if (args[i] == "--split-min") {
            splitMin = qMax(1, args[++i].toInt());
        } else if (args[i] == "--folder") {
            folder = args[++i];
        } else if (args[i] == "--ring-gb") {
            ringGb = qMax(0, args[++i].toInt());
        } else if (args[i] == "--ring-days") {
            ringDays = qMax(0, args[++i].toInt());
        } else if (args[i] == "--watch") {
            watch.append(args[++i]);
        }
    }

    auto *monitor = new Monitor(&app);

    connectPrinting(monitor, watch);

    QObject::connect(monitor, &Monitor::sourceStateChanged,
                     [](const SourceKind, const QString &id, const bool open, const QString &error) {
                         print(QStringLiteral("источник %1: %2 %3").arg(id, open ? "открыт" : "закрыт", error));
                     });

    QObject::connect(monitor, &Monitor::archiveStateChanged,
                     [](const bool recording, const QString &path, const QString &error) {
                         print(QStringLiteral("архив %1: %2 %3").arg(recording ? "пишется" : "закрыт", path, error));
                     });

    /* Журнал связи ведёт хост: здесь он же ставит метку в архив. */
    QObject::connect(monitor, &StateView::deviceLinkChanged, [monitor](const QString &name, const LinkState link) {
        if (link == LinkState::Silent && monitor->isArchiving()) {
            monitor->addMark(QStringLiteral("потеря связи с %1").arg(name));
        }
    });

    QObject::connect(monitor, &Monitor::archivePartDeleted,
                     [](const QString &path) { print("старая часть архива удалена: " + path); });
    QObject::connect(monitor, &Monitor::archiveSpaceLow, [](const qint64 freeBytes) {
        print(QStringLiteral("мало места для архива: свободно %1 МБ").arg(freeBytes / (1024 * 1024)));
    });

    if (!folder.isEmpty()) {
        /* Нарезку, пределы и свободное место ведёт библиотека. */
        ArchiveFolderOptions options;
        QString error;

        options.folder = folder;
        options.prefix = QStringLiteral("run");
        options.partSeconds = 3600;

        if (ringGb > 0 || ringDays > 0) {
            options.limit = ArchiveLimit::Ring;
            options.ringMaxBytes = ringGb * kGiB;
            options.ringMaxDays = ringDays;
        }

        if (!monitor->startArchiveFolder(options, &error)) {
            print("архив не открылся: " + error);
            return 1;
        }

        monitor->setArchiveNote(QStringLiteral("пример хоста, UDP %1").arg(udp));
    } else if (!archiveDir.isEmpty()) {
        QString error;

        QDir().mkpath(archiveDir);

        if (!monitor->startArchive(archivePath(archiveDir), &error)) {
            print("архив не открылся: " + error);
            return 1;
        }

        monitor->setArchiveNote(QStringLiteral("пример хоста, UDP %1").arg(udp));

        /* Нарезку решает хост: новый файл каждые splitMin минут. */
        auto *split = new QTimer(&app);

        QObject::connect(split, &QTimer::timeout, [monitor, archiveDir] {
            QString error;

            if (!monitor->startArchive(archivePath(archiveDir), &error)) {
                print("новый файл архива не открылся: " + error);
            }
        });

        split->start(splitMin * 60 * 1000);
    }

    monitor->openUdp(udp);

    return app.exec();
}

int play(QCoreApplication &app, const QStringList &args)
{
    if (args.isEmpty()) {
        print("укажите файл архива");
        return 1;
    }

    double speed = 1.0;
    QStringList files;

    for (int i = 0; i < args.size(); i++) {
        if (args[i] == "--speed" && i + 1 < args.size()) {
            speed = args[++i].toDouble();
        } else {
            files.append(args[i]);
        }
    }

    auto *player = new Player(&app);
    QString error;

    connectPrinting(player, {});

    /* Несколько файлов нарезки - один архив на общей оси; промежутки между файлами - время без связи. */
    if (!player->open(files, &error)) {
        print("архив не открылся: " + error);
        return 1;
    }

    print(QStringLiteral("архив: %1, %2 с, начало %3")
              .arg(player->files().join(QStringLiteral(" + ")))
              .arg(player->duration() / 1000000.0)
              .arg(QDateTime::fromMSecsSinceEpoch(player->originWallMs()).toString(Qt::ISODate)));

    for (const Player::DeviceTimeline &line : player->timeline()) {
        print(QStringLiteral("  %1: интервалов приёма %2, перезапусков %3")
                  .arg(line.device)
                  .arg(line.reception.size())
                  .arg(line.restarts.size()));
    }

    for (const Mark &mark : player->marks()) {
        print(QStringLiteral("  метка %1 в %2: %3").arg(mark.id).arg(clock(player->toWallMs(mark.start)), mark.text));
    }

    QObject::connect(player, &Player::finished, &app, &QCoreApplication::quit);

    player->setSpeed(speed);
    player->play();

    return app.exec();
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments().mid(1);

    if (args.isEmpty() || (args.first() != "live" && args.first() != "play")) {
        print("unimon_host_example live --udp 12345 [--archive DIR] [--split-min 60] [--watch PATH ...]");
        print("unimon_host_example live --udp 12345 --folder DIR [--ring-gb 100] [--ring-days 30] [--watch PATH ...]");
        print("unimon_host_example play FILE.umrec [FILE.umrec ...] [--speed 10]");
        return 1;
    }

    const QString mode = args.takeFirst();

    return (mode == "live") ? live(app, args) : play(app, args);
}
