#pragma once

/*
 * Следит за списком сетевых карт: опрашивает его в своём потоке и сообщает,
 * когда список изменился. Опрос библиотеки захвата занимает заметное время,
 * поэтому в потоке интерфейса и в потоке приёма ему не место.
 */

#include "unimon/io/hsrsource.h"

#include <QObject>
#include <QThread>

#include <atomic>
#include <functional>
#include <memory>

namespace um {

class AdapterWatcher : public QObject
{
    Q_OBJECT

public:
    /* Чем опрашивать; по умолчанию HsrSource::listAdapters. Зовётся в потоке наблюдателя. */
    using Lister = std::function<QVector<NetAdapter>(QString *error)>;

    explicit AdapterWatcher(QObject *parent = nullptr);

    /*
     * Останавливает поток и дожидается идущего опроса - но не дольше нескольких
     * секунд: подвисшая библиотека захвата не должна мешать программе закрыться.
     */
    ~AdapterWatcher() override;

    /* Только до start(). */
    void setLister(Lister lister);
    void setIntervalMs(int ms);

    /* Первый опрос - сразу после запуска, дальше с заданным шагом (по умолчанию 2 с). */
    void start();

signals:
    /*
     * Список или текст ошибки опроса изменился (первый результат сообщается
     * всегда). Испускается из потока наблюдателя: подключаться можно только
     * обычным (автоматическим или отложенным) соединением, не прямым.
     */
    void adaptersChanged(const QVector<um::NetAdapter> &adapters, const QString &error);

private:
    QThread *m_thread = nullptr;
    QObject *m_worker = nullptr; // живёт в m_thread: на нём таймер опроса
    std::shared_ptr<std::atomic<bool>> m_alive; // сброшен - опросу больше нельзя трогать наблюдателя
    Lister m_lister;
    int m_intervalMs = 2000;
};

} // namespace um
