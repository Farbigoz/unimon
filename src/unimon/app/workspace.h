#pragma once

/*
 * Рабочее пространство: какие графики открыты и какие лучи на них стоят.
 *
 * Сохраняется в файл .unimon (JSON, UTF-8), чтобы набор экранов не собирать
 * заново. Данных в нём нет - только пути сигналов; на другом стенде лучи
 * отсутствующих сигналов остаются на экране и ждут своего сигнала.
 *
 * Источники (порт, сетевые карты) сюда не входят намеренно: они привязаны к
 * машине и сами не запускаются.
 *
 * Формат файла:
 *   {
 *     "format": "unimon-workspace",
 *     "version": 1,
 *     "current": 0,                       // номер текущего графика
 *     "plots": [
 *       {
 *         "name": "График 1",
 *         "timeMode": "device",           // "device" | "pc"
 *         "axis": "elapsed",              // "elapsed" - от начала захвата | "wall" - реальное время
 *         "spanUs": 10000000,             // ширина окна по времени, мкс
 *         "nameWidth": 280,               // ширина колонки имён, пиксели при 96 dpi; необязательно
 *         "rowZoom": 1.5,                 // высота лучей, раз от обычной (1..8); необязательно
 *         "groups": [                     // свои группы лучей, необязательно
 *           { "name": "Канал К", "collapsed": false }
 *         ],
 *         "traces": [
 *           { "path": "1A/K_OK/STATE", "style": "auto", "color": 0, "group": "Канал К" }
 *         ]                               // style: "auto" | "bit" | "state" | "analog";
 *                                         // group - имя из "groups", без ключа - луч вне групп
 *       }
 *     ],
 *     "window": { "geometry": "<base64>", "state": "<base64>" }   // необязательно
 *   }
 *
 * Чтение терпимо к незнакомым ключам и к отсутствию необязательных. Файл с
 * "version" больше kWorkspaceVersion не открывается: ошибка с понятным текстом.
 */

#include "unimon/app/traceconfig.h"
#include "unimon/core/csvexport.h"
#include "unimon/core/timebase.h"
#include "unimon/core/trace.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace um {

constexpr int kWorkspaceVersion = 1;

struct PlotConfig {
    QString name;
    TimeMode timeMode = TimeMode::Device;
    bool wallClock = false; // шкала: реальное время вместо времени от начала захвата
    TimeUs spanUs = 10000000;
    QVector<TraceConfig> traces;
    QVector<GroupConfig> groups; // свои группы лучей, в порядке показа
    int nameWidth = 280;         // ширина колонки имён лучей, пиксели при 96 dpi
    double rowZoom = 1.0;        // высота лучей: во сколько раз выше обычной
};

bool operator==(const PlotConfig &a, const PlotConfig &b);

struct Workspace {
    QVector<PlotConfig> plots;
    int current = 0;

    /* QMainWindow::saveGeometry() и saveState(); пусто - окно не трогать. */
    QByteArray windowGeometry;
    QByteArray windowState;

    QJsonObject toJson() const;

    /* false и текст в error, если это не рабочее пространство или версия новее известной. */
    static bool fromJson(const QJsonObject &json, Workspace &out, QString *error = nullptr);

    bool save(const QString &path, QString *error = nullptr) const;
    static bool load(const QString &path, Workspace &out, QString *error = nullptr);
};

bool operator==(const Workspace &a, const Workspace &b);

/*
 * Выбор источников: что отмечено на панели "Что принимать". Это только выбор:
 * приём после запуска программы сам не начинается никогда.
 */
struct SerialChoice {
    QString port;      // "COM3"
    int baud = 115200;
    bool on = false;   // порт отмечен
};

inline bool operator==(const SerialChoice &a, const SerialChoice &b)
{
    return a.port == b.port && a.baud == b.baud && a.on == b.on;
}

constexpr int kDefaultBaud = 115200;
constexpr int kMinBaud = 300;
constexpr int kMaxBaud = 12000000;

struct SourceChoice {
    bool udp = true;
    int port = 12345;
    QStringList adapters; // идентификаторы отмеченных карт, в том числе тех, которых сейчас нет в системе

    /*
     * Последовательные порты: отмеченные и те, у которых скорость отличается от
     * обычной, - в том числе порты, которых сейчас нет в системе. Скорость у
     * каждого порта своя: на разных портах висят разные устройства.
     */
    QVector<SerialChoice> serial;

    /* Переподключать пропавшие COM-порты и сетевые карты, а не останавливать их приём. */
    bool reconnect = false;
};

bool operator==(const SourceChoice &a, const SourceChoice &b);

/*
 * Как выгружать в CSV (диалог "Экспорт в CSV"): запоминается между запусками.
 * Что выгружать (сигналы и участок) не запоминается: по умолчанию это всегда
 * лучи текущего графика за весь захват.
 */
struct ExportChoice {
    CsvForm form = CsvForm::Wide;
    CsvTime time = CsvTime::Elapsed;
    bool raw = false;
    QChar separator = QLatin1Char(';');
    QChar decimal = QLatin1Char(',');
    bool bom = true;
    QString dir; // куда выгружали в последний раз
};

bool operator==(const ExportChoice &a, const ExportChoice &b);

/*
 * Куда пишется захват (диалог "Запись захвата"): запоминается между запусками.
 * В настройки записи переводит RecordingDialog::options.
 */
struct RecordingChoice {
    bool folder = false;    // false - во временный файл, true - в папку архива
    QString path;           // папка архива
    int periodMinutes = 60; // новая часть каждые столько минут
    int partMb = 1024;      // и не больше стольких мегабайт
    bool ring = false;      // когда место кончается: false - остановить запись, true - удалять старые части
    int ringGb = 100;       // кольцо: хранить не больше; 0 - без предела
    int ringDays = 0;       // кольцо: хранить не дольше; 0 - без предела
    int minFreeGb = 2;      // минимум свободного места - для обоих способов
};

bool operator==(const RecordingChoice &a, const RecordingChoice &b);

constexpr int kMinPartMb = 1;
constexpr int kMaxPartMb = 1024 * 1024;
constexpr int kMaxRingGb = 1000000;
constexpr int kMaxRingDays = 36500;
constexpr int kMinFreeGbMin = 1;
constexpr int kMinFreeGbMax = 100000;

/* Порядок строк в дереве сигналов: как в схеме устройства или по имени. */
enum class NameSort {
    Schema,     // как пришло в схеме: устройства по появлению, группы и поля - порядком прошивки
    Ascending,  // по имени, А -> Я
    Descending, // по имени, Я -> А
};

/*
 * Состояние программы между запусками: рабочее пространство последнего сеанса,
 * недавние файлы, последние каталоги, тема, выбор источников. Один файл JSON
 * в каталоге настроек.
 *
 * Формат: { "format": "unimon-session", "version": 1, "workspace": {...},
 *           "workspacePath": "...", "recent": ["..."], "captureDir": "...",
 *           "workspaceDir": "...",
 *           "theme": "dark",                                  // "dark" | "light"
 *           "sources": { "udp": true, "port": 12345, "adapters": ["id"],
 *                        "serial": [ { "port": "COM3", "baud": 115200, "on": true } ],
 *                        "reconnect": false },
 *           "mcp": { "enabled": false, "port": 8765 },
 *           "export": { "form": "wide", "time": "elapsed", "raw": false,  // form: "wide" | "long"
 *                       "separator": ";", "decimal": ",", "bom": true, // time: "elapsed" | "wall" | "both"
 *                       "dir": "..." },
 *           "signalSort": "schema",                           // "schema" | "asc" | "desc"
 *           "recording": { "mode": "temp", "folder": "...",   // mode: "temp" | "folder"
 *                          "periodMin": 60, "partMb": 1024,
 *                          "limit": "stop", "ringGb": 100,    // limit: "stop" | "ring"
 *                          "ringDays": 0, "minFreeGb": 2 } }
 * Ключи theme, sources, sources.reconnect, mcp, export, signalSort и recording
 * необязательны: в старых файлах их нет. Значения recording вне разумного -
 * испорченный файл: берётся значение по умолчанию.
 */
struct Session {
    Workspace workspace;
    QString workspacePath;         // файл, из которого открыто рабочее пространство; пусто - без файла
    QStringList recentWorkspaces;  // свежие первыми
    QString captureDir;            // куда в последний раз сохраняли или откуда открывали захват
    QString workspaceDir;
    bool darkTheme = true;         // по умолчанию тёмная: график тёмный, окно получается цельным
    SourceChoice sources;
    bool mcpEnabled = false;       // сервер MCP для агента был включён
    int mcpPort = 8765;            // порт сервера MCP на 127.0.0.1
    ExportChoice exportChoice;     // как выгружали в CSV в последний раз
    NameSort signalSort = NameSort::Schema; // порядок строк в дереве сигналов
    RecordingChoice recording;     // куда пишется захват

    /* Ставит path первым в недавних, убирает повтор, обрезает список до kMaxRecent. */
    void touchRecent(const QString &path);

    bool save(const QString &path, QString *error = nullptr) const;

    /* Отсутствующий или испорченный файл - не ошибка программы: false, out не меняется. */
    static bool load(const QString &path, Session &out, QString *error = nullptr);

    /* QStandardPaths::AppConfigLocation + "/session.json". */
    static QString defaultPath();

    static constexpr int kMaxRecent = 8;
};

} // namespace um
