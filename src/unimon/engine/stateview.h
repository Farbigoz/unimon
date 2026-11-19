#pragma once

/*
 * Состояние модулей для программы-хоста: текущие значения сигналов и состояние
 * связи с устройствами. Общая часть живого приёма (Monitor) и воспроизведения
 * архива (Player): код отображения у хоста один и тот же для обоих режимов.
 *
 * Сигнал адресуется путём "устройство/группа/поле" - так же, как в unimon и в
 * его рабочих пространствах. Имена приходят от самих устройств в схеме, поэтому
 * сигнал появляется, когда пришла схема его устройства, и пропадает, когда
 * новая схема устройства этого поля больше не содержит.
 *
 * Все методы и сигналы - в потоке, которому принадлежит объект (обычно поток
 * интерфейса хоста). Значения обновляются пачками, не чаще заданной частоты.
 */

#include "unimon/core/registry.h"
#include "unimon/core/timebase.h"

#include <QHash>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <map>

namespace um {

/* Связь с устройством. */
enum class LinkState {
    Unknown, // от устройства ещё ничего не принято
    Live,    // данные идут
    Silent,  // от устройства нет данных дольше таймаута (см. setLinkTimeoutMs)
};

/* Значение сигнала. */
struct Value {
    QString path;
    bool valid = false; // false - значения нет: сигнал ещё не приходил (или, при воспроизведении, приходит позже)

    ValueKind kind = ValueKind::Unsigned;
    qint64 raw = 0;      // целые виды (Bool, Unsigned, Signed, Enum): значение как пришло, без масштаба; иначе 0
    double number = 0.0; // число с масштабом и смещением; у Float - само число; у Text - NaN
    QString text;        // как показывает unimon: "recv (1)", строка, "1.250 V"
    QString enumName;    // имя значения из словаря ("recv"), если у поля есть словарь и имя; иначе пусто
    QString unit;

    TimeUs timeUs = 0;  // когда значение стало таким: мкс на оси (от originWallMs)
    qint64 wallMs = 0;  // то же по календарю ПК, мс от 1970 (UTC)
};

/* Устройство (модуль). */
struct DeviceState {
    QString name;
    QString origin; // откуда принято: источник и адрес
    LinkState link = LinkState::Unknown;
    quint32 restarts = 0;    // сколько раз перезапускалось за время наблюдения
    quint64 packets = 0;
    quint64 lostPackets = 0; // по разрывам порядкового номера
    TimeUs lastSeenUs = -1;  // последний приём на оси; -1 - ещё не было
};

class StateView : public QObject
{
    Q_OBJECT

public:
    explicit StateView(QObject *parent = nullptr);

    /* Пути всех сигналов, которые сейчас есть, по алфавиту. */
    QStringList signalPaths() const;
    bool hasSignal(const QString &path) const;

    /* Значение сигнала; если сигнала нет - Value с этим путём и valid == false. */
    Value value(const QString &path) const;

    /* Имена устройств по алфавиту и их состояние. */
    QStringList devices() const;
    bool hasDevice(const QString &name) const;
    DeviceState device(const QString &name) const;

    /* Ноль оси времени по календарю ПК, мс от 1970 (UTC); 0 - оси ещё нет. */
    qint64 originWallMs() const { return m_originWallMs; }

    /* Момент на оси в календарное время, мс от 1970 (UTC). */
    qint64 toWallMs(TimeUs axisUs) const { return m_originWallMs + axisUs / 1000; }

    /* Значение отсчёта index истории сигнала; index < 0 - значения нет. Для Monitor и Player. */
    static Value makeValue(const SignalInfo &signal, int index, qint64 originWallMs);

signals:
    /* Изменились значения: пачка за один шаг обновления. */
    void valuesChanged(const QVector<um::Value> &values);

    /* Появился сигнал (пришла схема с ним) / пропал (новая схема устройства его не содержит). */
    void signalAdded(const QString &path);
    void signalRemoved(const QString &path);

    void deviceAdded(const QString &name);
    void deviceLinkChanged(const QString &name, um::LinkState link);

    /* Устройство перезапустилось: его время началось заново. atUs - момент на оси. */
    void deviceRestarted(const QString &name, um::TimeUs atUs);

    /* Всё состояние сброшено (например, открыт другой файл); дальше придут сигналы заново. */
    void cleared();

protected:
    /* Изменения за один шаг; применяются и сообщаются одной пачкой. */
    struct Delta {
        QVector<DeviceState> devices; // новые и изменившиеся устройства (полное состояние)
        QStringList added;
        QStringList removed;
        QVector<Value> values;
        QVector<QPair<QString, TimeUs>> restarts;

        bool isEmpty() const
        {
            return devices.isEmpty() && added.isEmpty() && removed.isEmpty() && values.isEmpty() && restarts.isEmpty();
        }
    };

    /* Порядок сообщений: устройства, новые сигналы, значения, пропавшие сигналы, связь, перезапуски. */
    void apply(const Delta &delta);

    void clearState(qint64 originWallMs);


private:
    std::map<QString, Value> m_values;
    std::map<QString, DeviceState> m_devices;
    qint64 m_originWallMs = 0;
};

/* Нужно один раз до соединения сигналов StateView между потоками; StateView зовёт само. */
void registerStateTypes();

} // namespace um

Q_DECLARE_METATYPE(um::LinkState)
Q_DECLARE_METATYPE(um::Value)
Q_DECLARE_METATYPE(QVector<um::Value>)
