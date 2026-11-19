#include "unimon/app/markspanel.h"

#include "unimon/core/marks.h"
#include "unimon/core/timeformat.h"

#include <QClipboard>
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QSet>
#include <QSignalBlocker>
#include <QTextCursor>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <memory>
#include <utility>

namespace um {

namespace {

enum Column {
    ColVisible = 0,
    ColId,
    ColStart,
    ColDuration,
    ColText,
    ColCount,
};

constexpr int kNoteDelayMs = 400;

/* Описание в одну строку для таблицы: переводы строк заменены пробелами. */
QString oneLine(const QString &text)
{
    QString result = text;

    result.replace(QLatin1Char('\r'), QLatin1Char(' '));
    result.replace(QLatin1Char('\n'), QLatin1Char(' '));

    return result;
}

/* Цвет меток агента: читается и на тёмном, и на светлом фоне, выбирается по яркости фона. */
QColor agentColor(const QPalette &palette)
{
    return palette.color(QPalette::Base).lightness() < 128 ? QColor(120, 190, 255) : QColor(0, 95, 175);
}

/* Значок типа метки: точка - кружок, интервал - отрезок с засечками на концах. */
QPixmap typePixmap(const bool interval, const QColor &color, const qreal ratio)
{
    constexpr int size = 14;
    QPixmap pixmap(QSize(qRound(size * ratio), qRound(size * ratio)));

    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);

    QPainter p(&pixmap);

    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(color);

    if (interval) {
        p.drawRect(QRectF(2, 6, 10, 2));
        p.drawRect(QRectF(1, 3, 2, 8));
        p.drawRect(QRectF(11, 3, 2, 8));
    } else {
        p.drawEllipse(QPointF(7, 7), 3.5, 3.5);
    }

    return pixmap;
}

QIcon typeIcon(const bool interval, const QPalette &palette, const bool agent, const qreal ratio)
{
    QIcon icon;
    const QColor normal = agent ? agentColor(palette) : palette.color(QPalette::Text);
    const QPixmap onSelection = typePixmap(interval, palette.color(QPalette::HighlightedText), ratio);

    icon.addPixmap(typePixmap(interval, normal, ratio), QIcon::Normal);
    icon.addPixmap(onSelection, QIcon::Selected);

    return icon;
}

} // namespace

MarksPanel::MarksPanel(MarkStore *marks, QWidget *parent) : QWidget(parent), m_marks(marks)
{
    auto *layout = new QVBoxLayout(this);

    layout->addWidget(new QLabel(QStringLiteral("Описание захвата")));

    m_note = new QPlainTextEdit;
    m_note->setObjectName(QStringLiteral("captureNote"));
    m_note->setPlaceholderText(QStringLiteral("Что и как снималось: стенд, действия, что показалось странным"));
    m_note->setTabChangesFocus(true);

    /* Две-три строки: описание не должно отнимать место у списка. */
    m_note->setFixedHeight(m_note->fontMetrics().lineSpacing() * 3 + 2 * m_note->frameWidth() + 10);
    m_note->installEventFilter(this);
    layout->addWidget(m_note);

    auto *row = new QHBoxLayout;

    row->addWidget(new QLabel(QStringLiteral("Метки")));
    row->addStretch(1);

    m_agents = new QToolButton;
    m_agents->setObjectName(QStringLiteral("showAgentMarks"));
    m_agents->setText(QStringLiteral("Метки агента"));
    m_agents->setCheckable(true);
    m_agents->setChecked(true);
    m_agents->setAutoRaise(true);
    m_agents->setToolTip(QStringLiteral("Показывать в списке метки агента (на график это не влияет)"));
    row->addWidget(m_agents);
    layout->addLayout(row);

    m_view = new QTreeWidget;
    m_view->setObjectName(QStringLiteral("marksView"));
    m_view->setColumnCount(ColCount);
    m_view->setRootIsDecorated(false);
    m_view->setUniformRowHeights(true);
    m_view->setAllColumnsShowFocus(true);
    m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers); // правка только через editItem
    m_view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_view->setTextElideMode(Qt::ElideRight);
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    m_view->setHeaderLabels({QString(), QStringLiteral("№"), QStringLiteral("Начало"), QStringLiteral("Длит."),
                             QStringLiteral("Описание")});
    m_view->headerItem()->setToolTip(ColVisible, QStringLiteral("Показывать метку на графике"));
    m_view->headerItem()->setToolTip(ColDuration, QStringLiteral("Длительность интервала"));
    m_view->header()->setStretchLastSection(false);
    m_view->header()->setSectionsMovable(false);

    for (int c = ColVisible; c < ColText; c++) {
        m_view->header()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    }

    m_view->header()->setSectionResizeMode(ColText, QHeaderView::Stretch);
    m_view->installEventFilter(this);
    layout->addWidget(m_view, 1);

    m_delta = new QLabel;
    m_delta->setObjectName(QStringLiteral("marksDelta"));
    m_delta->setWordWrap(true);
    m_delta->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_delta);

    m_noteTimer.setSingleShot(true);
    m_noteTimer.setInterval(kNoteDelayMs);

    connect(&m_noteTimer, &QTimer::timeout, this, &MarksPanel::flushNote);
    connect(m_note, &QPlainTextEdit::textChanged, this, [this] {
        if (m_note->toPlainText() != m_storeNote) {
            m_noteTimer.start();
        }
    });
    connect(m_agents, &QToolButton::toggled, this, &MarksPanel::sync);
    connect(m_view, &QTreeWidget::itemChanged, this, &MarksPanel::onItemChanged);
    connect(m_view, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *current) { onCurrentChanged(current); });
    connect(m_view, &QTreeWidget::itemSelectionChanged, this, &MarksPanel::updateDelta);
    connect(m_view, &QTreeWidget::itemDoubleClicked, this, &MarksPanel::onDoubleClicked);
    connect(m_view, &QTreeWidget::customContextMenuRequested, this, &MarksPanel::showContextMenu);
    connect(m_marks, &MarkStore::changed, this, [this] {
        syncNote();
        sync();
    });

    m_storeNote = m_marks->note();
    m_note->setPlainText(m_storeNote);
    sync();
}

QVector<int> MarksPanel::selectedIds() const
{
    QVector<int> ids;

    for (int i = 0; i < m_view->topLevelItemCount(); i++) {
        const QTreeWidgetItem *item = m_view->topLevelItem(i);

        if (item->isSelected()) {
            ids.append(idOf(item));
        }
    }

    return ids;
}

void MarksPanel::selectMark(const int id)
{
    QTreeWidgetItem *item = itemOf(id);

    if (item == nullptr) {
        return;
    }

    const bool saved = m_silent;

    m_silent = true;
    m_view->setCurrentItem(item, ColText, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    m_view->scrollToItem(item);
    m_silent = saved;
}

void MarksPanel::removeSelected(const bool confirm)
{
    const QVector<int> ids = selectedIds();

    if (ids.isEmpty()) {
        return;
    }

    if (confirm && ids.size() > 1) {
        const auto answer = QMessageBox::question(this, QStringLiteral("Удаление меток"),
                                                  QStringLiteral("Удалить выбранные метки (%1)?").arg(ids.size()));

        if (answer != QMessageBox::Yes) {
            return;
        }
    }

    for (const int id : ids) {
        m_marks->remove(id);
    }
}

void MarksPanel::removeAgentMarks(const bool confirm)
{
    int count = 0;

    for (const Mark &mark : m_marks->marks()) {
        if (mark.author == MarkAuthor::Agent) {
            count++;
        }
    }

    if (count == 0) {
        return;
    }

    if (confirm) {
        const auto answer = QMessageBox::question(this, QStringLiteral("Удаление меток"),
                                                  QStringLiteral("Удалить все метки агента (%1)?").arg(count));

        if (answer != QMessageBox::Yes) {
            return;
        }
    }

    m_marks->removeByAuthor(MarkAuthor::Agent);
}

QMenu *MarksPanel::createContextMenu()
{
    auto *menu = new QMenu(this);
    const QVector<int> ids = selectedIds();
    const bool any = !ids.isEmpty();

    /* Перейти - к текущей строке, если она выделена, иначе к первой выделенной. */
    int target = ids.isEmpty() ? 0 : ids.first();
    const QTreeWidgetItem *current = m_view->currentItem();

    if (current != nullptr && current->isSelected()) {
        target = idOf(current);
    }

    QAction *go = menu->addAction(QStringLiteral("Перейти"));

    go->setObjectName(QStringLiteral("markGoTo"));
    go->setEnabled(any);
    connect(go, &QAction::triggered, this, [this, target] { emit goToRequested(target); });

    if (ids.size() == 1) {
        const Mark *mark = m_marks->find(ids.first());

        if (mark != nullptr && mark->interval) {
            const int id = mark->id;
            QAction *measure = menu->addAction(QStringLiteral("Поставить X1–X2 на границы"));

            measure->setObjectName(QStringLiteral("markMeasure"));
            connect(measure, &QAction::triggered, this, [this, id] { emit measureRequested(id); });
        }
    }

    QAction *copy = menu->addAction(QStringLiteral("Скопировать ссылку"));

    copy->setObjectName(QStringLiteral("markCopyRef"));
    copy->setEnabled(any);
    connect(copy, &QAction::triggered, this, &MarksPanel::copyReferences);

    bool anyVisible = false;

    for (const int id : ids) {
        const Mark *mark = m_marks->find(id);

        anyVisible = anyVisible || (mark != nullptr && mark->visible);
    }

    QAction *toggle = menu->addAction(anyVisible || !any ? QStringLiteral("Скрыть") : QStringLiteral("Показать"));

    toggle->setObjectName(QStringLiteral("markToggleVisible"));
    toggle->setEnabled(any);
    connect(toggle, &QAction::triggered, this, [this, anyVisible] { setVisibleForSelected(!anyVisible); });

    QAction *remove = menu->addAction(QStringLiteral("Удалить"));

    remove->setObjectName(QStringLiteral("markRemove"));
    remove->setEnabled(any);
    connect(remove, &QAction::triggered, this, [this] { removeSelected(); });

    menu->addSeparator();

    bool hasAgent = false;

    for (const Mark &mark : m_marks->marks()) {
        hasAgent = hasAgent || mark.author == MarkAuthor::Agent;
    }

    QAction *removeAgent = menu->addAction(QStringLiteral("Удалить все метки агента"));

    removeAgent->setObjectName(QStringLiteral("markRemoveAgent"));
    removeAgent->setEnabled(hasAgent);
    connect(removeAgent, &QAction::triggered, this, [this] { removeAgentMarks(); });

    return menu;
}

bool MarksPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_note && event->type() == QEvent::FocusOut) {
        flushNote();
    } else if (watched == m_view && event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const Qt::KeyboardModifiers mods = key->modifiers() & ~Qt::KeypadModifier;

        if (key->key() == Qt::Key_Delete && mods == Qt::NoModifier) {
            removeSelected();

            return true;
        }

        if (key->key() == Qt::Key_F2 && mods == Qt::NoModifier) {
            if (QTreeWidgetItem *item = m_view->currentItem()) {
                m_view->editItem(item, ColText);
            }

            return true;
        }
    }

    return QWidget::eventFilter(watched, event);
}

void MarksPanel::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);

    /* Значки и цвет меток агента зависят от палитры: при смене темы строки заполняются заново. */
    if (event->type() == QEvent::PaletteChange && m_view != nullptr && m_delta != nullptr) {
        sync();
    }
}

void MarksPanel::sync()
{
    if (m_rebuilding) {
        return;
    }

    const QVector<int> selected = selectedIds();
    const QTreeWidgetItem *currentItem = m_view->currentItem();
    const int current = currentItem != nullptr ? idOf(currentItem) : 0;
    const bool agents = m_agents->isChecked();

    QVector<const Mark *> shown;
    QSet<int> wanted;

    for (const Mark &mark : m_marks->marks()) {
        if (agents || mark.author != MarkAuthor::Agent) {
            shown.append(&mark);
            wanted.insert(mark.id);
        }
    }

    m_rebuilding = true;

    /* Снимаем лишние строки. */
    for (int i = m_view->topLevelItemCount() - 1; i >= 0; i--) {
        if (!wanted.contains(idOf(m_view->topLevelItem(i)))) {
            delete m_view->takeTopLevelItem(i);
        }
    }

    QHash<int, QTreeWidgetItem *> existing;

    for (int i = 0; i < m_view->topLevelItemCount(); i++) {
        QTreeWidgetItem *item = m_view->topLevelItem(i);

        existing.insert(idOf(item), item);
    }

    /* Остальные обновляем на месте (открытый редактор не страдает) и расставляем по порядку хранилища. */
    for (int i = 0; i < shown.size(); i++) {
        const Mark &mark = *shown[i];
        QTreeWidgetItem *item = existing.value(mark.id, nullptr);

        if (item == nullptr) {
            item = new QTreeWidgetItem;
            fillItem(item, mark);
            m_view->insertTopLevelItem(i, item);
        } else {
            fillItem(item, mark);

            if (m_view->indexOfTopLevelItem(item) != i) {
                m_view->takeTopLevelItem(m_view->indexOfTopLevelItem(item));
                m_view->insertTopLevelItem(i, item);
            }
        }
    }

    /* Выделение и текущая строка по номерам. */
    for (const int id : selected) {
        if (QTreeWidgetItem *item = itemOf(id)) {
            item->setSelected(true);
        }
    }

    QTreeWidgetItem *wantedCurrent = itemOf(current);

    if (wantedCurrent != nullptr && wantedCurrent != m_view->currentItem()) {
        m_view->setCurrentItem(wantedCurrent, ColText, QItemSelectionModel::NoUpdate);
    }

    m_rebuilding = false;
    updateDelta();
}

void MarksPanel::fillItem(QTreeWidgetItem *item, const Mark &mark) const
{
    const bool agent = mark.author == MarkAuthor::Agent;
    const QPalette &palette = this->palette();
    const QString description = oneLine(mark.text);

    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable | Qt::ItemIsEditable);
    item->setData(ColVisible, Qt::UserRole, mark.id);
    item->setCheckState(ColVisible, mark.visible ? Qt::Checked : Qt::Unchecked);

    if (item->text(ColId) != QString::number(mark.id)) {
        item->setText(ColId, QString::number(mark.id));
    }

    item->setText(ColStart, formatAxisTime(mark.start, 1000));
    item->setText(ColDuration, mark.interval ? formatDuration(mark.duration()) : QStringLiteral("—"));

    if (item->text(ColText) != description) {
        item->setText(ColText, description);
    }

    item->setIcon(ColId, typeIcon(mark.interval, palette, agent, m_view->devicePixelRatioF()));
    item->setTextAlignment(ColId, Qt::AlignRight | Qt::AlignVCenter);
    item->setTextAlignment(ColDuration, Qt::AlignRight | Qt::AlignVCenter);

    const QVariant brush = agent ? QVariant(QBrush(agentColor(palette))) : QVariant();

    for (int c = ColId; c < ColCount; c++) {
        item->setData(c, Qt::ForegroundRole, brush);
    }

    QString tip = markReference(mark);

    if (agent) {
        tip += QStringLiteral("\nМетка агента");
    }

    if (!mark.visible) {
        tip += QStringLiteral("\nНа графике скрыта");
    }

    for (int c = ColVisible; c < ColCount; c++) {
        item->setToolTip(c, tip);
    }

    QString time = formatAxisTime(mark.start, 1);

    if (mark.interval) {
        time += QStringLiteral(" — ") + formatAxisTime(mark.end, 1);
    }

    item->setToolTip(ColStart, time + (agent ? QStringLiteral("\nМетка агента") : QString()));
}

void MarksPanel::onItemChanged(QTreeWidgetItem *item, const int column)
{
    if (m_rebuilding) {
        return;
    }

    const Mark *found = m_marks->find(idOf(item));

    if (found == nullptr) {
        return;
    }

    Mark mark = *found;

    if (column == ColVisible) {
        mark.visible = item->checkState(ColVisible) == Qt::Checked;
    } else if (column == ColText) {
        const QString text = item->text(ColText);

        if (text == oneLine(mark.text)) {
            return;
        }

        mark.text = text;
    } else {
        return;
    }

    if (!(mark == *found)) {
        m_marks->update(mark);
    }
}

void MarksPanel::onCurrentChanged(QTreeWidgetItem *current)
{
    if (current == nullptr || m_rebuilding || m_silent) {
        return;
    }

    emit goToRequested(idOf(current));
}

void MarksPanel::onDoubleClicked(QTreeWidgetItem *item, const int column)
{
    if (column == ColText) {
        m_view->editItem(item, ColText);

        return;
    }

    const Mark *mark = m_marks->find(idOf(item));

    if (mark != nullptr && mark->interval) {
        emit measureRequested(mark->id);
    }
}

void MarksPanel::showContextMenu(const QPoint &pos)
{
    QTreeWidgetItem *item = m_view->itemAt(pos);

    if (item != nullptr && !item->isSelected()) {
        m_view->setCurrentItem(item, ColText, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }

    const std::unique_ptr<QMenu> menu(createContextMenu());

    menu->exec(m_view->viewport()->mapToGlobal(pos));
}

void MarksPanel::updateDelta()
{
    const QVector<int> ids = selectedIds();
    QString text;

    if (ids.size() == 2) {
        const Mark *a = m_marks->find(ids[0]);
        const Mark *b = m_marks->find(ids[1]);

        if (a != nullptr && b != nullptr) {
            /* Ранняя метка первая: при равном начале - с меньшим номером. */
            if (b->start < a->start || (b->start == a->start && b->id < a->id)) {
                std::swap(a, b);
            }

            text = QStringLiteral("Между метками %1 и %2: %3")
                       .arg(a->id)
                       .arg(b->id)
                       .arg(formatDuration(b->start - a->start));

            if (a->interval) {
                text += QStringLiteral(" (от конца первой: %1)").arg(formatDuration(b->start - a->end));
            }
        }
    } else if (ids.size() == 1) {
        const Mark *mark = m_marks->find(ids.first());

        if (mark != nullptr && mark->interval) {
            text = QStringLiteral("Метка %1: длительность %2").arg(mark->id).arg(formatDuration(mark->duration()));
        }
    }

    if (text.isEmpty()) {
        int agent = 0;

        for (int i = 0; i < m_view->topLevelItemCount(); i++) {
            const Mark *mark = m_marks->find(idOf(m_view->topLevelItem(i)));

            if (mark != nullptr && mark->author == MarkAuthor::Agent) {
                agent++;
            }
        }

        text = QStringLiteral("Меток: %1, из них агента: %2").arg(m_view->topLevelItemCount()).arg(agent);
    }

    m_delta->setText(text);
}

void MarksPanel::syncNote()
{
    const QString stored = m_marks->note();

    /* Меняется только то, что поменялось в хранилище: правка метки не должна сбить набираемый текст. */
    if (stored == m_storeNote) {
        return;
    }

    m_storeNote = stored;

    if (m_note->toPlainText() == stored) {
        return;
    }

    /* Описание изменили снаружи: оно главнее неотправленной правки. */
    m_noteTimer.stop();

    const int position = m_note->textCursor().position();
    const QSignalBlocker blocker(m_note);

    m_note->setPlainText(stored);

    QTextCursor cursor = m_note->textCursor();

    cursor.setPosition(qMin(position, static_cast<int>(stored.size())));
    m_note->setTextCursor(cursor);
}

void MarksPanel::flushNote()
{
    m_noteTimer.stop();

    const QString text = m_note->toPlainText();

    if (text == m_storeNote) {
        return;
    }

    /* Запоминаем до записи: сигнал changed() придёт тут же, и поле трогать не нужно. */
    m_storeNote = text;
    m_marks->setNote(text);
}

int MarksPanel::idOf(const QTreeWidgetItem *item) const
{
    return item->data(ColVisible, Qt::UserRole).toInt();
}

QTreeWidgetItem *MarksPanel::itemOf(const int id) const
{
    for (int i = 0; i < m_view->topLevelItemCount(); i++) {
        QTreeWidgetItem *item = m_view->topLevelItem(i);

        if (idOf(item) == id) {
            return item;
        }
    }

    return nullptr;
}

void MarksPanel::setVisibleForSelected(const bool visible)
{
    for (const int id : selectedIds()) {
        const Mark *found = m_marks->find(id);

        if (found != nullptr && found->visible != visible) {
            Mark mark = *found;

            mark.visible = visible;
            m_marks->update(mark);
        }
    }
}

void MarksPanel::copyReferences()
{
    QStringList lines;

    for (const int id : selectedIds()) {
        if (const Mark *mark = m_marks->find(id)) {
            lines.append(markReference(*mark));
        }
    }

    if (!lines.isEmpty()) {
        QGuiApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
    }
}

} // namespace um
