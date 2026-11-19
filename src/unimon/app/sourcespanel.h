#pragma once

/*
 * Панель источников: сокет UDP, сетевые карты для HSR и последовательные порты.
 *
 * Флажки только выбирают источники. Приём начинают и останавливают действия
 * "Старт" и "Стоп" панели; на самой панели их кнопок нет - окно ставит их на
 * верхнюю панель и в меню "Захват". Пока приём
 * идёт, выбор и порт заблокированы. Списки карт и портов обновляются сами: за
 * ними следят AdapterWatcher в своих потоках.
 *
 * Флажок "Переподключать пропавшие источники" - не выбор источника: он меняется и
 * на ходу. С ним порт или карта, пропавшие во время приёма, ждут возвращения, а
 * захват идёт дальше.
 */

#include "unimon/app/workspace.h"
#include "unimon/io/hsrsource.h"

#include <QMap>
#include <QWidget>

#include <functional>

class QAction;
class QCheckBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QSpinBox;
class QTreeWidget;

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

    /*
     * Выбор источников для сохранения между запусками. Отмеченная карта,
     * которой сейчас нет в системе, остаётся в выборе: она отметится сама,
     * когда появится в списке. Приём выбор не начинает.
     */
    SourceChoice choice() const;
    void setChoice(const SourceChoice &choice);

    /*
     * Новый список карт; его присылает наблюдатель. Открыто и снаружи, чтобы
     * тесты могли подставить карты, которых на машине нет.
     */
    void applyAdapters(const QVector<NetAdapter> &adapters, const QString &error);

    /* То же для последовательных портов: id - имя порта, description - подпись строки. */
    void applyPorts(const QVector<NetAdapter> &ports, const QString &error);

    /* Скорость, с которой порт будет открыт; у порта, которого не касались, - 115200. */
    int portBaud(const QString &port) const;

    /* Значки действий берут цвет из палитры: при смене темы их рисуют заново. */
    void updateIcons();

    /* Строка состояния приёма целиком (на экране она может быть обрезана). */
    QString statusText() const { return m_statusText; }

signals:
    /* Что-то пошло не так при нажатии "Старт": окно показывает это в своей строке состояния. */
    void message(const QString &text);

private:
    void start();
    void stop();

    void onSelectionChanged();
    void onUdpState(bool listening, quint16 port, const QString &error);
    void onAdapterState(const QString &id, bool open, const QString &error);
    void onSerialState(const QString &port, bool open, const QString &error);
    void onAdapterWaiting(const QString &id);
    void onSerialWaiting(const QString &port);
    void onSerialStats(const QString &port, quint64 bytes, quint64 messages, quint64 badFrames);

    void rebuildPorts();
    void syncBauds();
    QStringList checkedPorts() const;
    SerialChoice &portChoice(const QString &port);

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
    QCheckBox *m_reconnect;

    /* Что реально принимает, по сообщениям источников. */
    bool m_udpListening = false;
    quint16 m_udpPort = 0;
    QMap<QString, QString> m_running; // id карты -> имя
    QMap<QString, QString> m_adaptersWaiting; // id карты -> имя; ждут переподключения
    QMap<QString, QString> m_problems; // ключ -> текст; до следующего старта или остановки

    AdapterWatcher *m_watcher = nullptr;
    QStringList m_absent; // выбранные карты, которых нет в списке; отметятся, когда появятся
    QVector<NetAdapter> m_known; // что сейчас показано в списке
    QString m_knownError;
    bool m_haveKnown = false;

    struct PortStats {
        quint64 bytes = 0;
        quint64 messages = 0;
        quint64 badFrames = 0;
    };

    QTreeWidget *m_ports;
    AdapterWatcher *m_portWatcher = nullptr;
    QVector<NetAdapter> m_knownPorts;
    bool m_havePorts = false;

    /* Отметка и скорость каждого порта, которого касались, - и тех, которых сейчас нет в системе. */
    QMap<QString, SerialChoice> m_serial;
    QMap<QString, int> m_serialRunning;     // порт -> скорость, с которой он принимает
    QMap<QString, PortStats> m_serialStats; // счёт принимающих портов
    QStringList m_serialWaiting;            // порты, которые ждут переподключения
};

} // namespace um
