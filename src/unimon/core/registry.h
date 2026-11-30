#pragma once

/*
 * Реестр сигналов: всё, что известно о принимаемых данных.
 *
 * Иерархия: устройство -> группа -> сигнал. Устройство - источник со своими
 * часами (модуль и процессор), группа - запись протокола, сигнал - её поле.
 * Адрес сигнала - путь "устройство/группа/поле"; по нему сигналы выбираются
 * на экраны и сохраняются в конфигурации.
 *
 * Реестр наполняется на лету из описаний, пришедших в потоке; статических
 * таблиц полей в программе нет. Объекты только добавляются, номера не меняются -
 * до сброса (reset), которым начинается каждый новый захват. После сброса номера
 * раздаются заново, поэтому экраны держатся за пути, а номера находят снова.
 * Работать с реестром можно только из потока, которому он принадлежит.
 *
 * Здесь же часы захвата. Время на оси отсчитывается от начала захвата: источники
 * ставят метки по монотонным часам ПК, конвейер приёма вычитает из них начало.
 * Пока захват идёт, now() растёт; после остановки и у открытой записи - стоит.
 */

#include "unimon/core/deviceclock.h"
#include "unimon/core/series.h"
#include "unimon/core/value.h"

#include <QHash>
#include <QObject>
#include <QString>
#include <QVector>

#include <memory>
#include <vector>

namespace um {

/*
 * Что лежит в истории сигнала (SignalSeries хранит qint64):
 *   Bool, Unsigned, Signed, Enum - само целое значение;
 *   Float - ключ числа, см. encodeDouble();
 *   Text  - номер строки в SignalInfo::texts.
 */
enum class ValueKind {
    Bool,
    Unsigned,
    Signed,
    Enum,
    Float,
    Text,
};

/* В каком виде показывать целое. */
enum class NumberFormat {
    Dec,
    Hex,
    Bin,
};

struct EnumDict {
    QHash<qint64, QString> names; // значение -> имя

    QString nameOf(const qint64 value) const { return names.value(value); }
};

using EnumDictPtr = std::shared_ptr<const EnumDict>;

/* Описание сигнала, как оно пришло в схеме. */
struct SignalDesc {
    ValueKind kind = ValueKind::Unsigned;
    int bitWidth = 0;
    EnumDictPtr dict;
    QString unit;        // единица измерения
    double scale = 1.0;  // показываемое число: сырое * scale + offset
    double offset = 0.0;
    NumberFormat format = NumberFormat::Dec;
};

struct SignalInfo {
    int id = -1;
    int group = -1;
    QString name;
    QString path;
    ValueKind kind = ValueKind::Unsigned;
    int bitWidth = 0;
    EnumDictPtr dict;
    QString unit;
    double scale = 1.0;
    double offset = 0.0;
    NumberFormat format = NumberFormat::Dec;
    std::shared_ptr<TextTable> texts; // строки сигнала вида Text
    SignalSeries series;

    bool scaled() const { return scale != 1.0 || offset != 0.0; }
};

struct GroupInfo {
    int id = -1;
    int device = -1;
    QString name;
    QString path;
    QVector<int> signalIds;
    quint64 records = 0;
};

struct DeviceStats {
    quint64 packets = 0;
    quint64 lostPackets = 0; // по разрывам порядкового номера
    quint64 duplicates = 0;
    quint64 undecoded = 0;   // данные без подходящей схемы
    quint32 schemaHash = 0;
    bool hasSchema = false;

    bool operator==(const DeviceStats &o) const
    {
        return packets == o.packets && lostPackets == o.lostPackets && duplicates == o.duplicates
               && undecoded == o.undecoded && schemaHash == o.schemaHash && hasSchema == o.hasSchema;
    }

    bool operator!=(const DeviceStats &o) const { return !(*this == o); }
};

struct DeviceInfo {
    int id = -1;
    QString name;
    QString origin; // откуда принято: источник и адрес
    QVector<int> groupIds;
    DeviceClock clock;
    DeviceStats stats;
};

class Registry : public QObject
{
    Q_OBJECT

public:
    explicit Registry(QObject *parent = nullptr);
    ~Registry() override;

    int ensureDevice(const QString &name, const QString &origin);
    int ensureGroup(int device, const QString &name);

    /* Создаёт сигнал или обновляет описание существующего (например, при смене схемы). */
    int defineSignal(int group, const QString &name, const SignalDesc &desc);
    int defineSignal(int group, const QString &name, ValueKind kind, int bitWidth, const EnumDictPtr &dict);

    int deviceCount() const { return static_cast<int>(m_devices.size()); }
    int groupCount() const { return static_cast<int>(m_groups.size()); }
    int signalCount() const { return static_cast<int>(m_signals.size()); }

    DeviceInfo &device(const int id) { return *m_devices[static_cast<size_t>(id)]; }
    GroupInfo &group(const int id) { return *m_groups[static_cast<size_t>(id)]; }
    SignalInfo &signal(const int id) { return *m_signals[static_cast<size_t>(id)]; }
    const DeviceInfo &device(const int id) const { return *m_devices[static_cast<size_t>(id)]; }
    const GroupInfo &group(const int id) const { return *m_groups[static_cast<size_t>(id)]; }
    const SignalInfo &signal(const int id) const { return *m_signals[static_cast<size_t>(id)]; }

    /* Номер сигнала по пути или -1. */
    int findSignal(const QString &path) const { return m_signalByPath.value(path, -1); }

    /*
     * Счётчик изменений данных. О каждом отсчёте реестр не сообщает; экраны
     * сравнивают счётчик с запомненным и так узнают, что пора перерисоваться.
     */
    quint64 revision() const { return m_revision; }
    void touch() { m_revision++; }

    /*
     * Предел объёма истории: сколько отсчётов хранится во всех сигналах вместе.
     * Отсчёт занимает 24 байта, предел по умолчанию - около 1,5 ГБ. Предел общий,
     * а не на сигнал: редко меняющиеся сигналы хранят весь захват, сколько бы он
     * ни длился, а место уходит тем, кто меняется часто.
     */
    static constexpr quint64 kDefaultHistoryBudget = 64000000;

    quint64 historyBudget() const { return m_historyBudget; }
    void setHistoryBudget(quint64 samples);

    /* Сколько отсчётов хранится сейчас во всех сигналах. */
    quint64 historySize() const;

    /*
     * Если история больше предела, выбрасывает самые старые отсчёты у самых
     * больших сигналов (по четверти сигнала за раз), пока объём не опустится чуть
     * ниже предела - чтобы не резать на каждом вызове. Возвращает, сколько выброшено.
     */
    quint64 trimHistory();

    /* Сколько отсчётов выброшено из истории с начала захвата; reset() обнуляет. */
    quint64 historyTrimmed() const { return m_historyTrimmed; }

    /* Стирает всё: устройства, группы, сигналы. Часы захвата встают на нуле. */
    void reset();

    /*
     * Содержимое реестра, с которого разбор можно продолжить в другом реестре
     * (контрольная точка индекса части, см. unimon/io/partindex.h): устройства с
     * часами и счётчиками, группы, сигналы с описанием, строками и хвостом
     * истории (последний отсчёт и счётчики). Номера объектов - места в списках.
     * Сама история (кроме последнего отсчёта) и часы захвата в состояние не входят.
     */
    struct State {
        struct Device {
            QString name;
            QString origin;
            DeviceClock::State clock;
            DeviceStats stats;
        };

        struct Group {
            int device = -1;
            QString name;
            quint64 records = 0;
        };

        struct Signal {
            int group = -1;
            QString name;
            SignalDesc desc;
            /* Строки сигнала вида Text: первые textCount строк таблицы (таблица только растёт). */
            std::shared_ptr<const TextTable> texts;
            int textCount = 0;
            SignalSeries::Tail tail;
        };

        QVector<Device> deviceList;
        QVector<Group> groupList;
        QVector<Signal> signalList;
        quint64 historyTrimmed = 0;

        /* Сдвигает всё, что отсчитано по часам ПК, на delta (другое начало оси). */
        void shift(TimeUs delta);
    };

    State saveState() const;

    /*
     * Стирает реестр (как reset) и наполняет его из состояния: номера объектов
     * те же, история каждого сигнала - его последний отсчёт. Часы захвата встают
     * на нуле. Сигналы aboutToReset и resetDone - вокруг всего наполнения.
     */
    void restoreState(const State &state);

    /* Запускает часы захвата: originMono - начало захвата по монотонным часам ПК. */
    void startClock(TimeUs originMono);

    /* Останавливает часы на времени now (от начала захвата). */
    void stopClock(TimeUs now);

    /*
     * Часы ведёт программа-хост, а не часы ПК: например, модельное время, которое
     * идёт быстрее или медленнее настоящего и встаёт на паузу. now() отдаёт
     * последнее заданное здесь время; running - идёт ли оно (экраны следят за
     * ним, как за идущим захватом). Хост зовёт это при каждом продвижении
     * времени, не реже кадра экрана. startClock() и reset() возвращают часы ПК,
     * stopClock() останавливает часы хоста на заданном времени.
     */
    void setHostClock(TimeUs now, bool running);
    bool hostClock() const { return m_hostClock; }

    bool clockRunning() const { return m_clockRunning; }

    /* Текущий момент на оси времени, мкс от начала захвата. */
    TimeUs now() const { return (m_clockRunning && !m_hostClock) ? monoNowUs() - m_clockOrigin : m_clockNow; }

    /*
     * Когда начат захват по календарным часам ПК, мс от 1970 (UTC); 0 - неизвестно.
     * Нужно только для подписей "реального времени" на шкале; reset() обнуляет.
     */
    qint64 originWallMs() const { return m_originWallMs; }
    void setOriginWallMs(qint64 ms);

    /*
     * Сохранённое значение как число для графика: с масштабом и смещением. Для
     * строк и перечислений - само сохранённое значение.
     */
    static double toNumber(const SignalInfo &signal, qint64 value);

    /*
     * Сохранённое значение в том виде, в каком его показывают: имя из словаря,
     * строка, число в заданном виде с единицей измерения.
     */
    static QString formatValue(const SignalInfo &signal, qint64 value);

    /* Число с графика (см. toNumber) с единицей измерения сигнала. */
    static QString formatNumber(const SignalInfo &signal, double number);

    /*
     * Сколько значащих цифр показывать у числа сигнала (formatNumber): сколько
     * несёт сам сигнал - float 7, double 15, целое - по разрядности кода с запасом.
     */
    static int significantDigits(const SignalInfo &signal);

signals:
    void deviceAdded(int id);
    void groupAdded(int id);
    void signalAdded(int id);
    void signalChanged(int id);
    void deviceRestarted(int id);

    /* Вокруг reset(): после aboutToReset номера объектов недействительны. */
    void aboutToReset();
    void resetDone();

private:
    std::vector<std::unique_ptr<DeviceInfo>> m_devices;
    std::vector<std::unique_ptr<GroupInfo>> m_groups;
    std::vector<std::unique_ptr<SignalInfo>> m_signals;

    QHash<QString, int> m_deviceByName;
    QHash<QString, int> m_groupByPath;
    QHash<QString, int> m_signalByPath;
    quint64 m_revision = 0;
    quint64 m_historyBudget = kDefaultHistoryBudget;
    quint64 m_historyTrimmed = 0;

    bool m_clockRunning = false;
    bool m_hostClock = false;
    TimeUs m_clockOrigin = 0;
    TimeUs m_clockNow = 0;
    qint64 m_originWallMs = 0;
};

} // namespace um
