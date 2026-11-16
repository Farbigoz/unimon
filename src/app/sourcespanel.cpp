#include "app/sourcespanel.h"

#include "app/engine.h"
#include "app/icons.h"
#include "io/adapterwatcher.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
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

    auto *buttons = new QHBoxLayout;

    for (QAction *action : {m_start, m_stop}) {
        auto *button = new QToolButton;

        button->setDefaultAction(action);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        buttons->addWidget(button);
    }

    buttons->addStretch(1);
    layout->addLayout(buttons);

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
    layout->addWidget(box, 1);

    connect(m_start, &QAction::triggered, this, &SourcesPanel::start);
    connect(m_stop, &QAction::triggered, this, &SourcesPanel::stop);

    connect(m_port, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](const int port) { m_engine->setHsrPort(static_cast<quint16>(port)); });
    connect(m_udp, &QCheckBox::toggled, this, &SourcesPanel::onSelectionChanged);
    connect(m_adapters, &QListWidget::itemChanged, this, &SourcesPanel::onSelectionChanged);

    connect(engine, &Engine::udpStateChanged, this, &SourcesPanel::onUdpState);
    connect(engine, &Engine::adapterStateChanged, this, &SourcesPanel::onAdapterState);

    /* Приём может остановиться и сам: открыли файл захвата, выдернули карту. */
    connect(engine, &Engine::captureChanged, this, &SourcesPanel::updateControls);

    m_engine->setHsrPort(kDefaultPort);

    /* Первое заполнение синхронное, чтобы карты были видны сразу; дальше список ведёт наблюдатель. */
    QString error;
    const QVector<NetAdapter> adapters = HsrSource::listAdapters(&error);

    applyAdapters(adapters, error);

    m_watcher = new AdapterWatcher(this);
    connect(m_watcher, &AdapterWatcher::adaptersChanged, this, &SourcesPanel::applyAdapters);
    m_watcher->start();

    updateControls();
}

SourceChoice SourcesPanel::choice() const
{
    SourceChoice result;

    result.udp = m_udp->isChecked();
    result.port = m_port->value();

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

    return result;
}

void SourcesPanel::setChoice(const SourceChoice &choice)
{
    m_udp->setChecked(choice.udp);
    m_port->setValue(qBound(1, choice.port, 65535));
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

    onSelectionChanged();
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

    if (!m_udp->isChecked() && selected().isEmpty()) {
        const QString text = QStringLiteral("Не выбран источник: отметьте UDP-сокет или сетевую карту");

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

        /* Об отключении сообщаем, только если карта действительно принимала. */
        if (m_running.contains(marked[i])) {
            m_engine->closeAdapter(marked[i]);
            m_running.remove(marked[i]);
            gone.append(markedNames[i]);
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
    if (open) {
        m_running.insert(id, adapterName(id));
    } else {
        m_running.remove(id);
    }

    setProblem(id, error.isEmpty() ? QString() : QStringLiteral("%1: %2").arg(adapterName(id), error));
    updateControls();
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

    /* Ошибка списка карт - состояние самой системы (например, нет Npcap), а не итог попытки старта. */
    const QString listError =
        m_knownError.isEmpty() ? QString() : QStringLiteral("Захват с карт недоступен: %1").arg(m_knownError);
    const QStringList problems = m_problems.values();
    QStringList parts;

    if (m_engine->sourcesActive() || !running.isEmpty()) {
        /* Источник мог ответить не сразу: тогда он ещё не назван. */
        parts.append(running.isEmpty() ? QStringLiteral("Приём: запуск…")
                                       : QStringLiteral("Приём: ") + running.join(QStringLiteral(", ")));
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
