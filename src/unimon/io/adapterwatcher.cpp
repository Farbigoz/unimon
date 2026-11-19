#include "unimon/io/adapterwatcher.h"

#include <QMetaObject>
#include <QTimer>

namespace um {

namespace {

/* Сколько ждать идущий опрос при остановке, прежде чем бросить поток. */
constexpr unsigned long kStopWaitMs = 3000;

/* Что сообщали в прошлый раз; трогается только из потока наблюдателя. */
struct Reported {
    bool any = false;
    QVector<NetAdapter> adapters;
    QString error;
};

} // namespace

AdapterWatcher::AdapterWatcher(QObject *parent) : QObject(parent), m_alive(std::make_shared<std::atomic<bool>>(true))
{
    qRegisterMetaType<um::NetAdapter>("um::NetAdapter");
    qRegisterMetaType<QVector<um::NetAdapter>>("QVector<um::NetAdapter>");
}

AdapterWatcher::~AdapterWatcher()
{
    if (m_worker == nullptr) {
        return;
    }

    /* После этого опрос, даже если он ещё идёт, ничего не сообщит. */
    m_alive->store(false);

    /*
     * Идущий опрос не обрываем. Остановку ставим в очередь потока, а не зовём
     * quit() напрямую: сразу после start() цикл событий мог ещё не начаться,
     * и прямой quit() пропал бы. Таймер убирается в том потоке, где создан.
     */
    QThread *thread = m_thread;
    QObject *worker = m_worker;

    QMetaObject::invokeMethod(
        worker,
        [thread, worker]() {
            qDeleteAll(worker->children());
            thread->quit();
        },
        Qt::QueuedConnection);

    if (thread->wait(kStopWaitMs)) {
        delete worker;
        delete thread;
    }

    /*
     * Иначе библиотека захвата подвисла в опросе. Ждать её бесконечно - значит
     * не дать программе закрыться, поэтому поток и его объект оставляем как есть:
     * это утечка, но только при выходе и только в этом случае.
     */
}

void AdapterWatcher::setLister(Lister lister)
{
    m_lister = std::move(lister);
}

void AdapterWatcher::setIntervalMs(const int ms)
{
    m_intervalMs = ms;
}

void AdapterWatcher::start()
{
    if (m_worker != nullptr) {
        return;
    }

    if (!m_lister) {
        m_lister = [](QString *error) { return HsrSource::listAdapters(error); };
    }

    m_thread = new QThread;
    m_thread->setObjectName(QStringLiteral("unimon-adapters"));
    m_worker = new QObject;
    m_worker->moveToThread(m_thread);

    const auto reported = std::make_shared<Reported>();
    const std::shared_ptr<std::atomic<bool>> alive = m_alive;
    const Lister lister = m_lister;
    const int interval = m_intervalMs > 0 ? m_intervalMs : 1;

    auto poll = [this, alive, reported, lister]() {
        QString error;
        const QVector<NetAdapter> adapters = lister(&error);

        if (reported->any && reported->adapters == adapters && reported->error == error) {
            return;
        }

        reported->any = true;
        reported->adapters = adapters;
        reported->error = error;

        /* Наблюдателя могли убрать, пока шёл опрос: тогда this уже недействителен. */
        if (alive->load()) {
            emit adaptersChanged(adapters, error);
        }
    };

    m_thread->start();

    /* Таймер создаётся уже в потоке наблюдателя, иначе он не будет тикать. */
    QMetaObject::invokeMethod(
        m_worker,
        [worker = m_worker, poll, interval]() {
            auto *timer = new QTimer(worker);

            timer->setInterval(interval);
            QObject::connect(timer, &QTimer::timeout, worker, poll);
            poll();
            timer->start(); // после первого опроса: шаг считается от его конца
        },
        Qt::QueuedConnection);
}

} // namespace um
