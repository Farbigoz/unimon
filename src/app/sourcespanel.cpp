#include "app/sourcespanel.h"

#include "app/engine.h"
#include "io/adapterwatcher.h"

#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace um {

namespace {

constexpr int kDefaultPort = 12345;

QLabel *makeStatusLabel()
{
    auto *label = new QLabel;

    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);

    return label;
}

} // namespace

SourcesPanel::SourcesPanel(Engine *engine, QWidget *parent) : QWidget(parent), m_engine(engine)
{
    auto *layout = new QVBoxLayout(this);

    /* Порт общий: по нему слушает сокет и по нему же отбираются датаграммы из кольца HSR. */
    auto *portRow = new QHBoxLayout;

    m_port = new QSpinBox;
    m_port->setObjectName(QStringLiteral("udpPort"));
    m_port->setRange(1, 65535);
    m_port->setValue(kDefaultPort);

    /* Порт применяется, когда ввод закончен, а не на каждой набранной цифре. */
    m_port->setKeyboardTracking(false);
    portRow->addWidget(new QLabel(QStringLiteral("Порт UDP:")));
    portRow->addWidget(m_port, 1);
    layout->addLayout(portRow);

    auto *udpBox = new QGroupBox(QStringLiteral("UDP"));
    auto *udpLayout = new QVBoxLayout(udpBox);

    m_udpButton = new QPushButton(QStringLiteral("Слушать"));
    m_udpButton->setCheckable(true);
    m_udpStatus = makeStatusLabel();
    udpLayout->addWidget(m_udpButton);
    udpLayout->addWidget(m_udpStatus);
    layout->addWidget(udpBox);

    auto *hsrBox = new QGroupBox(QStringLiteral("HSR, только приём"));
    auto *hsrLayout = new QVBoxLayout(hsrBox);

    m_adapters = new QListWidget;
    m_adapters->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_adapters->setTextElideMode(Qt::ElideRight);
    m_hsrStatus = makeStatusLabel();
    m_adapters->setObjectName(QStringLiteral("hsrAdapters"));
    m_adapters->setMinimumHeight(70);
    hsrLayout->addWidget(m_adapters, 1);
    hsrLayout->addWidget(m_hsrStatus);
    layout->addWidget(hsrBox, 1);

    connect(m_udpButton, &QPushButton::toggled, this, [this](const bool on) {
        if (on && !startAllowed()) {
            const QSignalBlocker blocker(m_udpButton);

            m_udpButton->setChecked(false);
        } else if (on) {
            m_engine->startUdp(static_cast<quint16>(m_port->value()));
        } else {
            m_engine->stopUdp();
        }
    });

    connect(m_port, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](const int port) {
        m_engine->setHsrPort(static_cast<quint16>(port));

        if (m_udpButton->isChecked()) {
            m_engine->startUdp(static_cast<quint16>(port));
        }
    });

    connect(m_adapters, &QListWidget::itemChanged, this, &SourcesPanel::onAdapterItemChanged);

    connect(engine, &Engine::udpStateChanged, this, &SourcesPanel::onUdpState);
    connect(engine, &Engine::adapterStateChanged, this, &SourcesPanel::onAdapterState);

    m_engine->setHsrPort(kDefaultPort);

    /* Первое заполнение синхронное, чтобы карты были видны сразу; дальше список ведёт наблюдатель. */
    QString error;
    const QVector<NetAdapter> adapters = HsrSource::listAdapters(&error);

    applyAdapters(adapters, error);

    m_watcher = new AdapterWatcher(this);
    connect(m_watcher, &AdapterWatcher::adaptersChanged, this, &SourcesPanel::applyAdapters);
    m_watcher->start();
}

bool SourcesPanel::startAllowed() const
{
    /* Второй и следующие источники подключаются к идущему захвату и ничего не стирают. */
    return m_engine->sourcesActive() || !m_startGuard || m_startGuard();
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

    /* Уже открытые карты остаются открытыми и отмеченными. */
    QStringList open;
    QStringList openNames;

    for (int i = 0; i < m_adapters->count(); i++) {
        const QListWidgetItem *item = m_adapters->item(i);

        if (item->checkState() == Qt::Checked) {
            open.append(item->data(Qt::UserRole).toString());
            openNames.append(item->text());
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
            item->setCheckState(open.contains(a.id) ? Qt::Checked : Qt::Unchecked);
        }

        /* Диапазон полосы прокрутки уточняется после раскладки, поэтому сначала ждём её. */
        m_adapters->doItemsLayout();
        bar->setValue(scroll);
    }

    for (int i = 0; i < open.size(); i++) {
        bool present = false;

        for (const NetAdapter &a : adapters) {
            present = present || a.id == open[i];
        }

        if (!present) {
            m_engine->closeAdapter(open[i]);
            gone.append(openNames[i]);
        }
    }

    if (!error.isEmpty()) {
        m_hsrStatus->setText(QStringLiteral("Захват недоступен: %1").arg(error));
    } else if (adapters.isEmpty()) {
        m_hsrStatus->setText(QStringLiteral("Сетевых карт не найдено"));
    } else {
        m_hsrStatus->clear();
    }

    if (!gone.isEmpty()) {
        const QString note = QStringLiteral("Карта %1 отключена").arg(gone.join(QStringLiteral(", ")));

        m_hsrStatus->setText(m_hsrStatus->text().isEmpty() ? note : m_hsrStatus->text() + QLatin1Char('\n') + note);
    }
}

void SourcesPanel::onAdapterItemChanged(QListWidgetItem *item)
{
    const QString id = item->data(Qt::UserRole).toString();
    const QString name = item->text();

    if (item->checkState() != Qt::Checked) {
        m_engine->closeAdapter(id);
        return;
    }

    /*
     * Перед включением может быть задан вопрос - окном со своим циклом событий.
     * Пока оно открыто, список карт может обновиться, и строка item исчезнет.
     * Поэтому галочку до ответа снимаем, а после ответа ищем строку заново.
     */
    {
        const QSignalBlocker blocker(m_adapters);

        item->setCheckState(Qt::Unchecked);
    }

    if (!startAllowed()) {
        return;
    }

    for (int i = 0; i < m_adapters->count(); i++) {
        QListWidgetItem *current = m_adapters->item(i);

        if (current->data(Qt::UserRole).toString() != id) {
            continue;
        }

        {
            const QSignalBlocker blocker(m_adapters);

            current->setCheckState(Qt::Checked);
        }

        m_engine->openAdapter(id, name);
        return;
    }
}

void SourcesPanel::onUdpState(const bool listening, const quint16 port, const QString &error)
{
    /* Сокет могли закрыть и не кнопкой (например, при открытии захвата из файла). */
    {
        const QSignalBlocker blocker(m_udpButton);

        m_udpButton->setChecked(listening);
    }

    if (listening && !error.isEmpty()) {
        /* Сменить порт на ходу не удалось: сокет слушает прежний, возвращаем его в поле и в отбор HSR. */
        const int wanted = m_port->value();
        const QSignalBlocker blocker(m_port);

        m_port->setValue(port);
        m_engine->setHsrPort(port);
        m_udpStatus->setText(QStringLiteral("Порт %1 не открыт: %2. Слушаю по-прежнему порт %3").arg(wanted).arg(error).arg(port));
        return;
    }

    if (!error.isEmpty()) {
        m_udpStatus->setText(QStringLiteral("Порт %1 не открыт: %2").arg(port).arg(error));
        return;
    }

    m_udpStatus->setText(listening ? QStringLiteral("Слушаю порт %1").arg(port) : QString());
}

void SourcesPanel::onAdapterState(const QString &id, const bool open, const QString &error)
{
    for (int i = 0; i < m_adapters->count(); i++) {
        QListWidgetItem *item = m_adapters->item(i);

        if (item->data(Qt::UserRole).toString() != id) {
            continue;
        }

        const QSignalBlocker blocker(m_adapters);

        item->setCheckState(open ? Qt::Checked : Qt::Unchecked);

        if (!error.isEmpty()) {
            m_hsrStatus->setText(QStringLiteral("%1: %2").arg(item->text(), error));
        } else {
            m_hsrStatus->clear();
        }
    }
}

} // namespace um
