#pragma once

/*
 * Панель источников: сокет UDP и сетевые карты для HSR. Включение первого источника начинает захват.
 * Список карт обновляется сам: за ним следит AdapterWatcher в своём потоке.
 */

#include "io/hsrsource.h"

#include <QWidget>

#include <functional>

class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSpinBox;

namespace um {

class AdapterWatcher;
class Engine;

class SourcesPanel : public QWidget
{
    Q_OBJECT

public:
    explicit SourcesPanel(Engine *engine, QWidget *parent = nullptr);

    /*
     * Спрашивается перед включением первого источника, то есть перед началом
     * нового захвата, который сотрёт предыдущий. false - источник не включать.
     */
    void setStartGuard(std::function<bool()> guard) { m_startGuard = std::move(guard); }

private:
    void applyAdapters(const QVector<NetAdapter> &adapters, const QString &error);
    void onAdapterItemChanged(QListWidgetItem *item);

    void onUdpState(bool listening, quint16 port, const QString &error);
    void onAdapterState(const QString &id, bool open, const QString &error);

    bool startAllowed() const;

    Engine *m_engine;
    std::function<bool()> m_startGuard;

    QSpinBox *m_port;
    QPushButton *m_udpButton;
    QLabel *m_udpStatus;

    QListWidget *m_adapters;
    QLabel *m_hsrStatus;

    AdapterWatcher *m_watcher = nullptr;
    QVector<NetAdapter> m_known; // что сейчас показано в списке
    QString m_knownError;
    bool m_haveKnown = false;
};

} // namespace um
