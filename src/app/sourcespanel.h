#pragma once

/*
 * Панель источников: сокет UDP и сетевые карты для HSR.
 *
 * Флажки только выбирают источники. Приём начинают и останавливают действия
 * "Старт" и "Стоп": их же окно ставит на верхнюю панель и в меню. Пока приём
 * идёт, выбор и порт заблокированы. Список карт обновляется сам: за ним
 * следит AdapterWatcher в своём потоке.
 */

#include "io/hsrsource.h"

#include <QMap>
#include <QWidget>

#include <functional>

class QAction;
class QCheckBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QSpinBox;

namespace um {

class AdapterWatcher;
class Engine;

class SourcesPanel : public QWidget
{
    Q_OBJECT

public:
    explicit SourcesPanel(Engine *engine, QWidget *parent = nullptr);

    QAction *startAction() const { return m_start; }
    QAction *stopAction() const { return m_stop; }

    /*
     * Спрашивается перед включением выбранных источников, то есть перед началом
     * нового захвата, который сотрёт предыдущий. false - ничего не включать.
     */
    void setStartGuard(std::function<bool()> guard) { m_startGuard = std::move(guard); }

    /* Строка состояния приёма целиком (на экране она может быть обрезана). */
    QString statusText() const { return m_statusText; }

signals:
    /* Что-то пошло не так при нажатии "Старт": окно показывает это в своей строке состояния. */
    void message(const QString &text);

private:
    void start();
    void stop();

    void applyAdapters(const QVector<NetAdapter> &adapters, const QString &error);
    void onSelectionChanged();
    void onUdpState(bool listening, quint16 port, const QString &error);
    void onAdapterState(const QString &id, bool open, const QString &error);

    void setProblem(const QString &key, const QString &text);
    void updateControls();
    void updateStatus();
    QString adapterName(const QString &id) const;

    Engine *m_engine;
    std::function<bool()> m_startGuard;

    QAction *m_start;
    QAction *m_stop;
    QLabel *m_status;
    QString m_statusText;

    QCheckBox *m_udp;
    QSpinBox *m_port;
    QListWidget *m_adapters;

    /* Что реально принимает, по сообщениям источников. */
    bool m_udpListening = false;
    quint16 m_udpPort = 0;
    QMap<QString, QString> m_running; // id карты -> имя
    QMap<QString, QString> m_problems; // ключ -> текст; до следующего старта или остановки

    AdapterWatcher *m_watcher = nullptr;
    QVector<NetAdapter> m_known; // что сейчас показано в списке
    QString m_knownError;
    bool m_haveKnown = false;
};

} // namespace um
