#include "unimon/app/sourcespanel.h"

#include "unimon/engine/engine.h"
#include "unimon/app/icons.h"
#include "unimon/io/adapterwatcher.h"
#include "unimon/io/serialsource.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIntValidator>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <utility>

namespace um {

namespace {

bool hasAdapter(const QVector<NetAdapter> &adapters, const QString &id)
{
    for (const NetAdapter &a : adapters) {
        if (a.id == id) {
            return true;
        }
    }

    return false;
}

constexpr int kDefaultPort = 12345;

/* Скорости, которые предлагает список; любую другую можно набрать руками. */
constexpr int kBauds[] = {9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 1000000, 2000000, 3000000};

/* Столько байт без единого сообщения - уже не случайность: скорость не та или на порту не udiag. */
constexpr quint64 kSilentBytes = 256;

/*
 * Одна строка, которая панель не раздвигает: длинный текст обрезается
 * многоточием, а целиком виден в подсказке. Обычная надпись минимальной
 * шириной берёт ширину своего текста.
 */
class ElidedLabel : public QLabel
{
public:
    explicit ElidedLabel(QWidget *parent = nullptr) : QLabel(parent)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }

    void setFullText(const QString &text)
    {
        m_full = text;
        setToolTip(text);
        elide();
    }

    QSize minimumSizeHint() const override { return QSize(0, QLabel::minimumSizeHint().height()); }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QLabel::resizeEvent(event);
        elide();
    }

private:
    void elide() { setText(fontMetrics().elidedText(m_full, Qt::ElideRight, qMax(0, width() - 2 * margin() - 2))); }

    QString m_full;
};

} // namespace

SourcesPanel::SourcesPanel(Engine *engine, QWidget *parent) : QWidget(parent), m_engine(engine)
{
    auto *layout = new QVBoxLayout(this);

    m_start = new QAction(icon(Icon::Start, QApplication::palette()), QStringLiteral("Старт"), this);
    m_stop = new QAction(icon(Icon::Stop, QApplication::palette()), QStringLiteral("Стоп"), this);
    m_start->setObjectName(QStringLiteral("startAction"));
    m_stop->setObjectName(QStringLiteral("stopAction"));
    m_start->setShortcut(QKeySequence(Qt::Key_F5));
    m_stop->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F5));
    m_start->setToolTip(QStringLiteral("Старт (F5)\nНачать приём с отмеченных источников"));
    m_stop->setToolTip(QStringLiteral("Стоп (Shift+F5)\nОстановить приём; принятое остаётся на графиках"));

    auto *status = new ElidedLabel;

    m_status = status;
    m_status->setObjectName(QStringLiteral("sourcesStatus"));
    layout->addWidget(m_status);

    auto *box = new QGroupBox(QStringLiteral("Что принимать"));
    auto *boxLayout = new QVBoxLayout(box);

    /* Порт общий: по нему слушает сокет и по нему же отбираются датаграммы из кольца HSR. */
    auto *udpRow = new QHBoxLayout;

    m_udp = new QCheckBox(QStringLiteral("UDP-сокет, порт"));
    m_udp->setObjectName(QStringLiteral("udpEnabled"));
    m_udp->setChecked(true);
    m_udp->setToolTip(QStringLiteral("Слушать порт на этом компьютере"));

    m_port = new QSpinBox;
    m_port->setObjectName(QStringLiteral("udpPort"));
    m_port->setRange(1, 65535);
    m_port->setValue(kDefaultPort);

    /* Порт применяется, когда ввод закончен, а не на каждой набранной цифре. */
    m_port->setKeyboardTracking(false);
    udpRow->addWidget(m_udp);
    udpRow->addWidget(m_port, 1);
    boxLayout->addLayout(udpRow);

    boxLayout->addWidget(new QLabel(QStringLiteral("HSR, только приём, сетевые карты:")));

    m_adapters = new QListWidget;
    m_adapters->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_adapters->setTextElideMode(Qt::ElideRight);
    m_adapters->setObjectName(QStringLiteral("hsrAdapters"));
    m_adapters->setMinimumHeight(70);
    boxLayout->addWidget(m_adapters, 1);

    boxLayout->addWidget(new QLabel(QStringLiteral("COM-порты, только приём, скорость:")));

    m_ports = new QTreeWidget;
    m_ports->setObjectName(QStringLiteral("serialPorts"));
    m_ports->setColumnCount(2);
    m_ports->setHeaderHidden(true);
    m_ports->setRootIsDecorated(false);
    m_ports->setSelectionMode(QAbstractItemView::NoSelection);
    m_ports->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_ports->setTextElideMode(Qt::ElideRight);
    m_ports->header()->setStretchLastSection(false);
    m_ports->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_ports->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_ports->setMinimumHeight(60);
    boxLayout->addWidget(m_ports, 1);
    layout->addWidget(box, 1);

    /* Не выбор источника, а поведение при отказе: меняется и на ходу. */
    m_reconnect = new QCheckBox(QStringLiteral("Переподключать пропавшие источники"));
    m_reconnect->setObjectName(QStringLiteral("autoReconnect"));
    m_reconnect->setToolTip(QStringLiteral("COM-порт или сетевая карта, пропавшие во время приёма (выдернули переходник),\n"
                                           "открываются снова, как только вернутся; захват при этом не останавливается"));
    layout->addWidget(m_reconnect);

    connect(m_start, &QAction::triggered, this, &SourcesPanel::start);
    connect(m_stop, &QAction::triggered, this, &SourcesPanel::stop);

    connect(m_port, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](const int port) { m_engine->setHsrPort(static_cast<quint16>(port)); });
    connect(m_udp, &QCheckBox::toggled, this, &SourcesPanel::onSelectionChanged);
    connect(m_adapters, &QListWidget::itemChanged, this, &SourcesPanel::onSelectionChanged);
    connect(m_reconnect, &QCheckBox::toggled, this, [this](const bool on) { m_engine->setAutoReconnect(on); });

    connect(engine, &Engine::udpStateChanged, this, &SourcesPanel::onUdpState);
    connect(engine, &Engine::adapterStateChanged, this, &SourcesPanel::onAdapterState);
    connect(engine, &Engine::serialStateChanged, this, &SourcesPanel::onSerialState);
    connect(engine, &Engine::adapterWaiting, this, &SourcesPanel::onAdapterWaiting);
    connect(engine, &Engine::serialWaiting, this, &SourcesPanel::onSerialWaiting);
    connect(engine, &Engine::serialStats, this, &SourcesPanel::onSerialStats);
    connect(m_ports, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *item) {
        const QString port = item->data(0, Qt::UserRole).toString();

        if (!port.isEmpty()) {
            portChoice(port).on = (item->checkState(0) == Qt::Checked);
            onSelectionChanged();
        }
    });

    /* Приём может остановиться и сам: открыли файл захвата, выдернули карту. */
    connect(engine, &Engine::captureChanged, this, &SourcesPanel::updateControls);

    m_engine->setHsrPort(kDefaultPort);
    m_engine->setAutoReconnect(m_reconnect->isChecked());

    /* Первое заполнение синхронное, чтобы карты были видны сразу; дальше список ведёт наблюдатель. */
    QString error;
    const QVector<NetAdapter> adapters = HsrSource::listAdapters(&error);

    applyAdapters(adapters, error);

    m_watcher = new AdapterWatcher(this);
    connect(m_watcher, &AdapterWatcher::adaptersChanged, this, &SourcesPanel::applyAdapters);
    m_watcher->start();

    applyPorts(SerialSource::listPorts(), QString());

    m_portWatcher = new AdapterWatcher(this);
    m_portWatcher->setLister([](QString *listError) { return SerialSource::listPorts(listError); });
    connect(m_portWatcher, &AdapterWatcher::adaptersChanged, this, &SourcesPanel::applyPorts);
    m_portWatcher->start();

    updateControls();
}

SourceChoice SourcesPanel::choice() const
{
    SourceChoice result;

    result.udp = m_udp->isChecked();
    result.port = m_port->value();
    result.reconnect = m_reconnect->isChecked();

    for (int i = 0; i < m_adapters->count(); i++) {
        if (m_adapters->item(i)->checkState() == Qt::Checked) {
            result.adapters.append(m_adapters->item(i)->data(Qt::UserRole).toString());
        }
    }

    for (const QString &id : m_absent) {
        if (!result.adapters.contains(id)) {
            result.adapters.append(id);
        }
    }

    /* Порт, которого не отмечали и скорость которого не меняли, запоминать незачем. */
    for (const SerialChoice &c : m_serial) {
        if (c.on || c.baud != kDefaultBaud) {
            result.serial.append(c);
        }
    }

    return result;
}

void SourcesPanel::setChoice(const SourceChoice &choice)
{
    m_udp->setChecked(choice.udp);
    m_port->setValue(qBound(1, choice.port, 65535));
    m_reconnect->setChecked(choice.reconnect);
    m_absent.clear();

    const QSignalBlocker blocker(m_adapters);

    for (int i = 0; i < m_adapters->count(); i++) {
        QListWidgetItem *item = m_adapters->item(i);

        item->setCheckState(choice.adapters.contains(item->data(Qt::UserRole).toString()) ? Qt::Checked : Qt::Unchecked);
    }

    /* Карт, которых сейчас нет в списке, не отметить: они ждут появления. */
    for (const QString &id : choice.adapters) {
        if (!hasAdapter(m_known, id) && !m_absent.contains(id)) {
            m_absent.append(id);
        }
    }

    m_serial.clear();

    for (const SerialChoice &c : choice.serial) {
        if (!c.port.isEmpty()) {
            m_serial.insert(c.port, c);
            m_serial[c.port].baud = qBound(kMinBaud, c.baud, kMaxBaud);
        }
    }

    rebuildPorts();
    onSelectionChanged();
}

SerialChoice &SourcesPanel::portChoice(const QString &port)
{
    SerialChoice &c = m_serial[port];

    c.port = port;

    return c;
}

int SourcesPanel::portBaud(const QString &port) const
{
    const auto it = m_serial.constFind(port);

    return (it != m_serial.constEnd()) ? it->baud : kDefaultBaud;
}

/* Отмеченные порты из тех, что сейчас есть в системе. */
QStringList SourcesPanel::checkedPorts() const
{
    QStringList ports;

    for (const NetAdapter &p : m_knownPorts) {
        const auto it = m_serial.constFind(p.id);

        if (it != m_serial.constEnd() && it->on) {
            ports.append(p.id);
        }
    }

    return ports;
}

void SourcesPanel::rebuildPorts()
{
    const QSignalBlocker blocker(m_ports);
    QScrollBar *bar = m_ports->verticalScrollBar();
    const int scroll = bar->value();

    m_ports->clear();

    for (const NetAdapter &p : std::as_const(m_knownPorts)) {
        auto *item = new QTreeWidgetItem(m_ports);
        const QString port = p.id;

        item->setText(0, p.description);
        item->setData(0, Qt::UserRole, port);
        item->setToolTip(0, p.description);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        item->setCheckState(0, m_serial.value(port).on ? Qt::Checked : Qt::Unchecked);

        auto *baud = new QComboBox;

        baud->setEditable(true);
        baud->setInsertPolicy(QComboBox::NoInsert);
        baud->setValidator(new QIntValidator(1, kMaxBaud, baud));

        /* Без подстановки: иначе набранная "2" молча превращалась бы в 230400. */
        baud->setCompleter(nullptr);
        baud->setToolTip(QStringLiteral("Скорость порта, бит/с. Формат байта: 8 бит, без чётности, 1 стоп-бит"));

        for (const int value : kBauds) {
            baud->addItem(QString::number(value));
        }

        baud->setCurrentText(QString::number(portBaud(port)));

        /*
         * Скоростью становится любое допустимое число в поле. Недопустимое (пусто,
         * "11", больше предела) прежнюю скорость не меняет, а когда ввод закончен,
         * поле возвращается к ней: на экране всегда та скорость, с которой порт откроют.
         */
        connect(baud, &QComboBox::currentTextChanged, this, [this, port](const QString &text) {
            const int value = text.toInt();

            if (value >= kMinBaud && value <= kMaxBaud) {
                portChoice(port).baud = value;
            }
        });
        connect(baud->lineEdit(), &QLineEdit::editingFinished, this, &SourcesPanel::syncBauds);

        m_ports->setItemWidget(item, 1, baud);
    }

    if (m_knownPorts.isEmpty()) {
        auto *item = new QTreeWidgetItem(m_ports);

        item->setText(0, QStringLiteral("портов нет"));
        item->setFlags(Qt::NoItemFlags);
        item->setFirstColumnSpanned(true);
    }

    m_ports->doItemsLayout();
    bar->setValue(scroll);
}

void SourcesPanel::syncBauds()
{
    for (int i = 0; i < m_ports->topLevelItemCount(); i++) {
        QTreeWidgetItem *item = m_ports->topLevelItem(i);
        auto *baud = qobject_cast<QComboBox *>(m_ports->itemWidget(item, 1));
        const QString port = item->data(0, Qt::UserRole).toString();

        if (baud && !port.isEmpty() && baud->currentText().toInt() != portBaud(port)) {
            baud->setCurrentText(QString::number(portBaud(port)));
        }
    }
}

void SourcesPanel::applyPorts(const QVector<NetAdapter> &ports, const QString &error)
{
    Q_UNUSED(error)

    if (m_havePorts && m_knownPorts == ports) {
        return;
    }

    m_havePorts = true;
    m_knownPorts = ports;

    /*
     * Отметка и скорость пропавшего порта остаются в m_serial: вернётся - будет как был.
     * Принимавший порт закрывается или, с переподключением, ждёт возвращения.
     */
    QStringList gone;
    const QStringList running = m_serialRunning.keys();

    for (const QString &port : running) {
        if (!hasAdapter(ports, port)) {
            const bool waiting = m_engine->serialGone(port);

            m_serialRunning.remove(port);
            m_serialStats.remove(port);

            if (waiting) {
                onSerialWaiting(port);
            } else {
                gone.append(port);
            }
        }
    }

    if (!gone.isEmpty()) {
        /* Причину отказа мог уже назвать сам порт; это сообщение понятнее. */
        for (const QString &port : std::as_const(gone)) {
            m_problems.remove(serialSourceLabel(port));
        }

        m_problems.insert(QStringLiteral("gone-com"), QStringLiteral("Порт %1 отключён").arg(gone.join(QStringLiteral(", "))));
    }

    rebuildPorts();
    updateControls();
}

void SourcesPanel::updateIcons()
{
    m_start->setIcon(icon(Icon::Start, QApplication::palette()));
    m_stop->setIcon(icon(Icon::Stop, QApplication::palette()));
}

void SourcesPanel::start()
{
    if (m_engine->sourcesActive()) {
        return;
    }

    const auto selected = [this] {
        QStringList ids;

        for (int i = 0; i < m_adapters->count(); i++) {
            if (m_adapters->item(i)->checkState() == Qt::Checked) {
                ids.append(m_adapters->item(i)->data(Qt::UserRole).toString());
            }
        }

        return ids;
    };

    if (!m_udp->isChecked() && selected().isEmpty() && checkedPorts().isEmpty()) {
        const QString text = QStringLiteral("Не выбран источник: отметьте UDP-сокет, сетевую карту или COM-порт");

        m_problems.clear();
        setProblem(QStringLiteral("hint"), text);
        emit message(text);

        return;
    }

    /* Один вопрос на все источники: следующие подключаются к уже идущему захвату и ничего не стирают. */
    if (m_startGuard && !m_startGuard()) {
        return;
    }

    m_problems.clear();
    m_engine->setHsrPort(static_cast<quint16>(m_port->value()));
    syncBauds();

    /*
     * Порты - первыми: открытие порта может занять секунды (Bluetooth), и всё это
     * время поток приёма занят. Пусть ждать приходится до сокета и карт, а не при них.
     */
    const QStringList ports = checkedPorts();

    for (const QString &port : ports) {
        m_engine->openSerial(port, portBaud(port));
    }

    if (m_udp->isChecked()) {
        m_engine->startUdp(static_cast<quint16>(m_port->value()));
    }

    /*
     * Вопрос выше мог крутить цикл событий, и список карт за это время мог
     * обновиться: выбор читаем заново.
     */
    const QStringList ids = selected();

    for (const QString &id : ids) {
        m_engine->openAdapter(id, adapterName(id));
    }

    updateControls();
}

void SourcesPanel::stop()
{
    m_engine->stopSources();

    m_problems.clear();
    m_running.clear();
    m_adaptersWaiting.clear();
    m_serialRunning.clear();
    m_serialStats.clear();
    m_serialWaiting.clear();
    m_udpListening = false;
    updateControls();
}

QString SourcesPanel::adapterName(const QString &id) const
{
    for (int i = 0; i < m_adapters->count(); i++) {
        if (m_adapters->item(i)->data(Qt::UserRole).toString() == id) {
            return m_adapters->item(i)->text();
        }
    }

    return id;
}

void SourcesPanel::onSelectionChanged()
{
    /* Подсказка "ничего не выбрано" устарела, как только выбор изменился. */
    setProblem(QStringLiteral("hint"), QString());
}

void SourcesPanel::applyAdapters(const QVector<NetAdapter> &adapters, const QString &error)
{
    /* Без изменений ничего не трогаем: ни строки, ни сообщение о прошлом отключении. */
    if (m_haveKnown && m_known == adapters && m_knownError == error) {
        return;
    }

    m_haveKnown = true;
    m_known = adapters;
    m_knownError = error;

    /* Отмеченные карты остаются отмеченными. */
    QStringList marked;
    QStringList markedNames;

    for (int i = 0; i < m_adapters->count(); i++) {
        const QListWidgetItem *item = m_adapters->item(i);

        if (item->checkState() == Qt::Checked) {
            marked.append(item->data(Qt::UserRole).toString());
            markedNames.append(item->text());
        }
    }

    QStringList gone;

    {
        const QSignalBlocker blocker(m_adapters);
        QScrollBar *bar = m_adapters->verticalScrollBar();
        const int scroll = bar->value();

        m_adapters->clear();

        for (const NetAdapter &a : adapters) {
            auto *item = new QListWidgetItem(a.description, m_adapters);

            item->setData(Qt::UserRole, a.id);
            item->setToolTip(a.description + QLatin1Char('\n') + a.id);
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);

            /* Запомненная карта отмечается, когда появилась, если выбор этой карты руками не менялся. */
            const bool restored = m_absent.contains(a.id);

            item->setCheckState(marked.contains(a.id) || restored ? Qt::Checked : Qt::Unchecked);
            m_absent.removeAll(a.id);
        }

        /* Диапазон полосы прокрутки уточняется после раскладки, поэтому сначала ждём её. */
        m_adapters->doItemsLayout();
        bar->setValue(scroll);
    }

    for (int i = 0; i < marked.size(); i++) {
        if (hasAdapter(adapters, marked[i])) {
            continue;
        }

        /* Выбор исчезнувшей карты не теряется: вернётся - отметится снова. */
        if (!m_absent.contains(marked[i])) {
            m_absent.append(marked[i]);
        }

        /* Об отключении сообщаем, только если карта действительно принимала. С переподключением она ждёт. */
        if (m_running.contains(marked[i])) {
            if (m_engine->adapterGone(marked[i])) {
                onAdapterWaiting(marked[i]);
            } else {
                m_running.remove(marked[i]);
                gone.append(markedNames[i]);
            }
        }
    }

    if (!gone.isEmpty()) {
        m_problems.insert(QStringLiteral("gone"), QStringLiteral("Карта %1 отключена").arg(gone.join(QStringLiteral(", "))));
    }

    updateControls();
}

void SourcesPanel::onUdpState(const bool listening, const quint16 port, const QString &error)
{
    m_udpListening = listening;

    if (listening) {
        m_udpPort = port;
    }

    setProblem(QStringLiteral("udp"),
               error.isEmpty() ? QString() : QStringLiteral("UDP %1 не открыт: %2").arg(port).arg(error));
    updateControls();
}

void SourcesPanel::onAdapterState(const QString &id, const bool open, const QString &error)
{
    /* Вернулась или закрыта: ждать больше нечего. */
    const QString waitingName = m_adaptersWaiting.take(id);

    if (open) {
        m_running.insert(id, waitingName.isEmpty() ? adapterName(id) : waitingName);
    } else {
        m_running.remove(id);
    }

    setProblem(id, error.isEmpty() ? QString() : QStringLiteral("%1: %2").arg(adapterName(id), error));
    updateControls();
}

void SourcesPanel::onSerialState(const QString &port, const bool open, const QString &error)
{
    m_serialWaiting.removeAll(port);

    if (open) {
        m_serialRunning.insert(port, portBaud(port));
    } else {
        m_serialRunning.remove(port);
    }

    m_serialStats.remove(port);

    /* О выдернутом порте уже сказано, когда он пропал из списка: второй раз не надо. */
    const bool reported = !open && m_problems.contains(QStringLiteral("gone-com")) && !hasAdapter(m_knownPorts, port);

    setProblem(serialSourceLabel(port),
               (error.isEmpty() || reported) ? QString() : QStringLiteral("%1: %2").arg(port, error));
    updateControls();
}

void SourcesPanel::onAdapterWaiting(const QString &id)
{
    /* Имя - то, с которым карта принимала: в списке её сейчас может и не быть. */
    m_adaptersWaiting.insert(id, m_running.value(id, m_adaptersWaiting.value(id, adapterName(id))));
    m_running.remove(id);
    setProblem(id, QString());
    updateControls();
}

void SourcesPanel::onSerialWaiting(const QString &port)
{
    if (!m_serialWaiting.contains(port)) {
        m_serialWaiting.append(port);
    }

    m_serialRunning.remove(port);
    m_serialStats.remove(port);
    setProblem(serialSourceLabel(port), QString());
    updateControls();
}

void SourcesPanel::onSerialStats(const QString &port, const quint64 bytes, const quint64 messages,
                                 const quint64 badFrames)
{
    if (!m_serialRunning.contains(port)) {
        return;
    }

    PortStats &stats = m_serialStats[port];

    stats.bytes = bytes;
    stats.messages = messages;
    stats.badFrames = badFrames;
    updateStatus();
}

void SourcesPanel::setProblem(const QString &key, const QString &text)
{
    if (text.isEmpty()) {
        m_problems.remove(key);
    } else {
        m_problems.insert(key, text);
    }

    updateStatus();
}

void SourcesPanel::updateControls()
{
    const bool active = m_engine->sourcesActive();

    m_start->setEnabled(!active);
    m_stop->setEnabled(active);

    /* Источники на ходу не переключаются: для этого приём останавливают. */
    m_udp->setEnabled(!active);
    m_port->setEnabled(!active);
    m_adapters->setEnabled(!active);
    m_ports->setEnabled(!active);

    updateStatus();
}

void SourcesPanel::updateStatus()
{
    QStringList running;

    if (m_udpListening) {
        running.append(QStringLiteral("UDP %1").arg(m_udpPort));
    }

    for (const QString &name : std::as_const(m_running)) {
        running.append(name);
    }

    QStringList serialNotes;

    for (auto it = m_serialRunning.constBegin(); it != m_serialRunning.constEnd(); ++it) {
        const PortStats stats = m_serialStats.value(it.key());

        running.append(QStringLiteral("%1 %2").arg(it.key()).arg(it.value()));

        /* Что с портом не так, видно по счёту: байты без сообщений или битые кадры. */
        if (stats.messages == 0 && stats.bytes >= kSilentBytes) {
            serialNotes.append(QStringLiteral("%1: байты идут, сообщений нет - проверьте скорость").arg(it.key()));
        } else if (stats.badFrames > 0) {
            serialNotes.append(QStringLiteral("%1: отброшено кадров - %2").arg(it.key()).arg(stats.badFrames));
        }
    }

    /* Порт или карта пропали, а захват идёт: они откроются снова, как только вернутся. */
    QStringList waiting;

    for (const QString &name : std::as_const(m_adaptersWaiting)) {
        waiting.append(QStringLiteral("%1: ждёт переподключения").arg(name));
    }

    for (const QString &port : std::as_const(m_serialWaiting)) {
        waiting.append(QStringLiteral("%1: ждёт переподключения").arg(port));
    }

    /* Ошибка списка карт - состояние самой системы (например, нет Npcap), а не итог попытки старта. */
    const QString listError =
        m_knownError.isEmpty() ? QString() : QStringLiteral("Захват с карт недоступен: %1").arg(m_knownError);
    const QStringList problems = m_problems.values();
    QStringList parts;

    if (m_engine->sourcesActive() || !running.isEmpty()) {
        /* Источник мог ответить не сразу: тогда он ещё не назван. */
        if (!running.isEmpty()) {
            parts.append(QStringLiteral("Приём: ") + running.join(QStringLiteral(", ")));
        } else if (!waiting.isEmpty()) {
            parts.append(QStringLiteral("Приём: все источники ждут переподключения"));
        } else {
            parts.append(QStringLiteral("Приём: запуск…"));
        }

        parts.append(waiting);
        parts.append(serialNotes);
        parts.append(problems);
    } else if (!problems.isEmpty()) {
        parts = problems;
    } else {
        parts.append(QStringLiteral("Приём остановлен"));
    }

    if (!listError.isEmpty()) {
        parts.append(listError);
    }

    m_statusText = parts.join(QStringLiteral("; "));
    static_cast<ElidedLabel *>(m_status)->setFullText(m_statusText);
}

} // namespace um
