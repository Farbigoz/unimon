#pragma once

/*
 * Прямой ввод сигналов программой-хостом, без протокола udiag: например,
 * результат моделирования. Хост сам заводит устройства, группы и сигналы и
 * пишет значения на общую ось времени; часы реестра ведёт тоже он (модельное
 * время, Registry::setHostClock).
 *
 * Время устройства у таких отсчётов совпадает со временем на оси: режимы
 * "время ПК" и "время устройства" показывают одно и то же. Чтобы устройство не
 * считалось замолчавшим, пока значения не меняются, хост зовёт advance() при
 * каждом продвижении времени - это и есть "пакет" для часов устройства.
 *
 * Время только растёт. Новый прогон с нуля начинают с Registry::reset() - номера
 * сигналов после него недействительны, их заводят заново.
 *
 * Работать можно только из потока реестра.
 */

#include "unimon/core/registry.h"

#include <QSet>

namespace um {

class HostFeed
{
public:
    explicit HostFeed(Registry *registry);
    ~HostFeed();

    HostFeed(const HostFeed &) = delete;
    HostFeed &operator=(const HostFeed &) = delete;

    /* Заводит сигнал "device/group/name" (и устройство с группой, если их нет); номер сигнала. */
    int defineSignal(const QString &device, const QString &group, const QString &name, const SignalDesc &desc);

    /* Значение сигнала с момента t: целое, перечисление, логическое - как хранится (см. ValueKind). */
    void set(int signal, TimeUs t, qint64 value);

    /* Число для сигнала вида Float. */
    void setNumber(int signal, TimeUs t, double value);

    /* Строка для сигнала вида Text. */
    void setText(int signal, TimeUs t, const QString &text);

    /*
     * Время дошло до t: устройства хоста живы до t, часы реестра показывают t и
     * идут (running) или стоят. Экраны перерисуются на ближайшем кадре.
     */
    void advance(TimeUs t, bool running);

    TimeUs lastTime() const { return m_last; }

private:
    quint32 stampDevice(int device, TimeUs t);
    void append(int signal, TimeUs t, qint64 value);

    Registry *m_registry;
    QMetaObject::Connection m_onReset;
    QSet<int> m_devices;
    QHash<int, quint32> m_generation; // поколение последнего "пакета" устройства
    TimeUs m_last = 0;
    int m_sinceTrim = 0;
};

} // namespace um
