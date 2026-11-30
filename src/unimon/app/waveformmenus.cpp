/* WaveformView: меню луча, группы, графика и метки, диалоги (поиск значения, новая группа, описание метки), справка. */

#include "unimon/app/waveformview_p.h"

#include "unimon/core/timeformat.h"

#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

namespace um {

using namespace waveform;

void WaveformView::showTraceMenu(const int row, const QPoint &globalPos)
{
    QMenu menu(this);
    QMenu *styles = menu.addMenu(QStringLiteral("Вид"));

    const auto addStyle = [&](const QString &text, const TraceStyle style) {
        QAction *action = styles->addAction(text, this, [this, row, style] { setTraceStyle(row, style); });

        action->setCheckable(true);
        action->setChecked(m_layout.trace(row).style == style);
    };

    addStyle(QStringLiteral("Авто"), TraceStyle::Auto);
    addStyle(QStringLiteral("Импульсы"), TraceStyle::Bit);
    addStyle(QStringLiteral("Состояния"), TraceStyle::State);
    addStyle(QStringLiteral("Кривая"), TraceStyle::Analog);

    menu.addAction(QStringLiteral("Найти значение…"), this, [this, row] { showFindDialog(row); })
        ->setEnabled(m_layout.trace(row).signal >= 0);

    const auto move = [this](const int from, const int to) {
        if (!m_layout.swap(from, to)) {
            return;
        }

        update();
        emit tracesChanged();
    };

    /* Сосед сверху и снизу - по экрану: при группировке это ближайший луч того же устройства. */
    const int above = m_layout.neighbour(row, -1);
    const int below = m_layout.neighbour(row, 1);

    menu.addSeparator();

    QAction *up = menu.addAction(QStringLiteral("Выше"), this, [move, row, above] { move(row, above); });
    QAction *down = menu.addAction(QStringLiteral("Ниже"), this, [move, row, below] { move(row, below); });

    up->setEnabled(above >= 0);
    down->setEnabled(below >= 0);

    /* Своя группа луча. При группировке по устройствам свои группы не показаны - меню выключено. */
    QMenu *groupMenu = menu.addMenu(QStringLiteral("Группа"));

    groupMenu->setEnabled(!m_layout.grouped());
    /* Меню открыто на одном из нескольких выбранных лучей: группа и «Убрать» относятся ко всем выбранным. */
    QStringList targets;

    for (const int r : m_layout.dragRows(row)) {
        targets.append(m_layout.trace(r).path);
    }

    groupMenu->addAction(QStringLiteral("Новая группа…"), this, [this, targets] { promptNewGroup(targets); });
    groupMenu->addSeparator();

    const auto addGroupChoice = [&](const QString &text, const QString &group) {
        QAction *action = groupMenu->addAction(text, this, [this, targets, group] { setGroupOfPaths(targets, group); });

        action->setCheckable(true);
        action->setChecked(m_layout.trace(row).group == group);
    };

    addGroupChoice(QStringLiteral("Без группы"), QString());

    for (const QString &group : m_layout.groups()) {
        addGroupChoice(group, group);
    }

    menu.addSeparator();
    if (targets.size() > 1) {
        menu.addAction(QStringLiteral("Убрать выбранные (%1)").arg(targets.size()), this, [this] { removeSelected(); });
    } else {
        menu.addAction(QStringLiteral("Убрать"), this, [this, row] { removeTrace(row); });
    }
    menu.addAction(QStringLiteral("Убрать все"), this, [this] { clearTraces(); });

    menu.exec(globalPos);
}

void WaveformView::promptNewGroup(const QStringList &paths)
{
    /* Имя по умолчанию - первое свободное "Группа N". */
    QString suggested;

    for (int n = 1; suggested.isEmpty(); n++) {
        const QString name = QStringLiteral("Группа %1").arg(n);

        if (!m_layout.groups().contains(name)) {
            suggested = name;
        }
    }

    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Новая группа"), QStringLiteral("Название группы:"),
                                               QLineEdit::Normal, suggested, &ok)
                             .trimmed();

    if (!ok || name.isEmpty()) {
        return;
    }

    /* Имя уже занято - луч просто уходит в эту группу. */
    addGroup(name);

    /* Пока диалог был открыт, список лучей мог измениться: лучи ищутся заново по путям. */
    if (!paths.isEmpty()) {
        setGroupOfPaths(paths, name);
    }
}

void WaveformView::showGroupMenu(const int group, const QPoint &globalPos)
{
    if (group < 0 || group >= m_layout.groups().size()) {
        return;
    }

    const QString name = m_layout.groups()[group];
    QMenu menu(this);

    menu.addAction(QStringLiteral("Переименовать…"), this, [this, name] {
        bool ok = false;
        const QString to = QInputDialog::getText(this, QStringLiteral("Группа"), QStringLiteral("Название группы:"),
                                                 QLineEdit::Normal, name, &ok);

        if (ok && !renameGroup(name, to)) {
            setHint(QStringLiteral("Группа не переименована: имя пустое или уже занято"));
        }
    });

    QAction *up = menu.addAction(QStringLiteral("Выше"), this, [this, name, group] { moveGroup(name, group - 1); });
    QAction *down = menu.addAction(QStringLiteral("Ниже"), this, [this, name, group] { moveGroup(name, group + 1); });

    up->setEnabled(group > 0);
    down->setEnabled(group + 1 < m_layout.groups().size());

    menu.addSeparator();
    menu.addAction(QStringLiteral("Новая группа…"), this, [this] { promptNewGroup({}); });
    menu.addSeparator();
    menu.addAction(QStringLiteral("Расформировать (лучи останутся)"), this, [this, name] { removeGroup(name); });
    menu.addAction(QStringLiteral("Убрать вместе с лучами"), this, [this, name] { removeGroup(name, true); });
    menu.exec(globalPos);
}

void WaveformView::showFindDialog(const int row)
{
    if (row < 0 || row >= m_layout.count() || m_layout.trace(row).signal < 0) {
        return;
    }

    /* Один диалог на график: второй поиск заменяет первый. */
    if (m_findDialog) {
        m_findDialog->close();
    }

    const QString path = m_layout.trace(row).path;
    const SignalInfo &s = m_registry->signal(m_layout.trace(row).signal);
    const ValueKind kind = s.kind;

    auto *dialog = new QDialog(this);

    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("findValueDialog"));
    dialog->setWindowTitle(QStringLiteral("Найти значение: %1").arg(m_layout.displayName(m_layout.trace(row))));
    m_findDialog = dialog;

    auto *layout = new QVBoxLayout(dialog);
    auto *conditionRow = new QHBoxLayout;
    auto *op = new QComboBox;
    auto *values = new QComboBox; // имена значений enum
    auto *input = new QLineEdit;  // подстрока или число
    auto *message = new QLabel;

    op->setObjectName(QStringLiteral("findOp"));
    values->setObjectName(QStringLiteral("findValues"));
    input->setObjectName(QStringLiteral("findInput"));
    message->setObjectName(QStringLiteral("findMessage"));

    conditionRow->addWidget(new QLabel(QStringLiteral("Значение")));

    if (kind == ValueKind::Enum) {
        op->addItems({QStringLiteral("="), QStringLiteral("≠")});

        /* Имена словаря по возрастанию кода: в таком порядке их знают по описанию протокола. */
        QList<qint64> codes = s.dict ? s.dict->names.keys() : QList<qint64>();

        std::sort(codes.begin(), codes.end());

        for (const qint64 code : codes) {
            values->addItem(QStringLiteral("%1 (%2)").arg(s.dict->nameOf(code)).arg(code), QVariant::fromValue(code));
        }

        conditionRow->addWidget(op);
        conditionRow->addWidget(values, 1);
        input->hide();
    } else if (kind == ValueKind::Text) {
        input->setPlaceholderText(QStringLiteral("содержит текст"));
        conditionRow->addWidget(input, 1);
        op->hide();
        values->hide();
    } else {
        op->addItems({QStringLiteral("="), QStringLiteral("≠"), QStringLiteral("<"), QStringLiteral(">")});
        input->setPlaceholderText(s.unit.isEmpty() ? QStringLiteral("число")
                                                   : QStringLiteral("число, %1").arg(s.unit));
        conditionRow->addWidget(op);
        conditionRow->addWidget(input, 1);
        values->hide();
    }

    auto *buttons = new QHBoxLayout;
    auto *previous = new QPushButton(QStringLiteral("Найти ранее"));
    auto *next = new QPushButton(QStringLiteral("Найти далее"));
    auto *close = new QPushButton(QStringLiteral("Закрыть"));

    previous->setObjectName(QStringLiteral("findPrevious"));
    next->setObjectName(QStringLiteral("findNext"));
    next->setDefault(true);
    buttons->addStretch(1);
    buttons->addWidget(previous);
    buttons->addWidget(next);
    buttons->addWidget(close);

    layout->addLayout(conditionRow);
    layout->addWidget(message);
    layout->addLayout(buttons);

    const auto search = [this, path, kind, op, values, input, message](const bool forward) {
        ValueQuery query;

        if (kind == ValueKind::Enum) {
            if (values->currentIndex() < 0) {
                message->setText(QStringLiteral("У сигнала нет имён значений"));
                return;
            }

            query.op = (op->currentIndex() == 1) ? ValueQuery::Op::NotEqual : ValueQuery::Op::Equal;
            query.code = values->currentData().toLongLong();
        } else if (kind == ValueKind::Text) {
            query.op = ValueQuery::Op::Contains;
            query.text = input->text();
        } else {
            /* Дробную часть пишут и через точку, и через запятую. */
            bool ok = false;

            query.number = input->text().trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);

            if (!ok) {
                message->setText(QStringLiteral("Введите число"));
                return;
            }

            static const ValueQuery::Op ops[] = {ValueQuery::Op::Equal, ValueQuery::Op::NotEqual, ValueQuery::Op::Less,
                                                 ValueQuery::Op::Greater};

            query.op = ops[qBound(0, op->currentIndex(), 3)];
        }

        /* Строка луча могла смениться, пока диалог открыт: ищем по пути. */
        const int current = m_layout.indexOf(path);

        if (current < 0) {
            message->setText(QStringLiteral("Луча больше нет на графике"));
            return;
        }

        const bool found = findValue(current, query, forward);

        message->setText(found ? QString() : m_hint);
    };

    connect(previous, &QPushButton::clicked, dialog, [search] { search(false); });
    connect(next, &QPushButton::clicked, dialog, [search] { search(true); });
    connect(close, &QPushButton::clicked, dialog, &QDialog::close);

    dialog->show();
}

void WaveformView::promptPointMark(const TimeUs time)
{
    promptPointMark(time, QString());
}

void WaveformView::promptPointMark(const TimeUs time, const QString &signal)
{
    bool ok = false;
    const QString text = QInputDialog::getText(this, QStringLiteral("Метка"),
                                               QStringLiteral("Описание метки (можно оставить пустым):"),
                                               QLineEdit::Normal, QString(), &ok);

    if (ok) {
        addPointMark(time, signal, text.trimmed());
    }
}

void WaveformView::promptIntervalMark()
{
    if (!m_cursorSet[0] || !m_cursorSet[1]) {
        setHint(QStringLiteral("Интервал ставится между курсорами: сначала поставьте X1 и X2"));
        return;
    }

    bool ok = false;
    const QString text = QInputDialog::getText(this, QStringLiteral("Метка-интервал"),
                                               QStringLiteral("Описание интервала X1–X2 (можно оставить пустым):"),
                                               QLineEdit::Normal, QString(), &ok);

    if (ok) {
        addIntervalMark(text.trimmed());
    }
}

QMenu *WaveformView::createPlotMenu(const QPoint &pos, const bool snap)
{
    auto *menu = new QMenu(this);
    const int x = pos.x();
    const int row = rowAt(pos.y());
    const TimeUs raw = xToTime(x);
    const TimeUs time = snap ? snapToEdge(raw) : raw;
    const QString signal = (row >= 0) ? m_layout.trace(row).path : QString();
    const bool both = m_cursorSet[0] && m_cursorSet[1];

    const auto add = [&](const QString &text, const char *name, const std::function<void()> &slot) {
        QAction *action = menu->addAction(text);

        action->setObjectName(QLatin1String(name));
        connect(action, &QAction::triggered, this, slot);

        return action;
    };

    add(QStringLiteral("X1 сюда\t1"), "plotMenuX1", [this, x, snap] {
        placeCursor(0, x, snap);
        m_nextCursor = 1;
    });
    add(QStringLiteral("X2 сюда\t2"), "plotMenuX2", [this, x, snap] {
        placeCursor(1, x, snap);
        m_nextCursor = 0;
    });
    menu->addSeparator();
    add(QStringLiteral("Метка здесь…\tB"), "plotMenuPoint", [this, time, signal] { promptPointMark(time, signal); });
    add(QStringLiteral("Метка на интервал X1–X2…\tI"), "plotMenuInterval", [this] { promptIntervalMark(); })
        ->setEnabled(both);
    menu->addSeparator();
    add(QStringLiteral("Скопировать ссылку на момент"), "plotMenuCopy",
        [time, signal] { QGuiApplication::clipboard()->setText(momentReference(time, signal)); });
    add(QStringLiteral("Экспорт в CSV…\tCtrl+E"), "plotMenuExport", [this] { emit exportRequested(); })
        ->setEnabled(m_registry->signalCount() > 0);
    menu->addSeparator();
    add(QStringLiteral("Убрать курсоры"), "plotMenuClearCursors", [this] { clearCursors(); })
        ->setEnabled(m_cursorSet[0] || m_cursorSet[1]);

    return menu;
}

void WaveformView::showMarkMenu(const int index, const QPoint &globalPos)
{
    if (index < 0 || index >= m_marks->marks().size()) {
        return;
    }

    const Mark mark = m_marks->marks()[index];
    const int id = mark.id;
    QMenu menu(this);

    emit markActivated(id);

    menu.addAction(QStringLiteral("Изменить описание…"), this, [this, id] {
        const Mark *current = m_marks->find(id);

        if (!current) {
            return;
        }

        bool ok = false;
        const QString text = QInputDialog::getText(this, QStringLiteral("Метка %1").arg(id),
                                                   QStringLiteral("Описание метки (можно оставить пустым):"),
                                                   QLineEdit::Normal, current->text, &ok);

        /* Пока диалог был открыт, метку могли изменить или убрать: берём её заново. */
        if (const Mark *now = ok ? m_marks->find(id) : nullptr) {
            Mark updated = *now;

            updated.text = text.trimmed();
            m_marks->update(updated);
        }
    });
    menu.addAction(mark.interval ? QStringLiteral("Поставить X1–X2 на границы") : QStringLiteral("Поставить X1 на метку"),
                   this, [this, id] { measureMark(id); });
    menu.addAction(QStringLiteral("Задать границы по X1–X2"), this, [this, id] {
        if (const Mark *now = m_marks->find(id)) {
            Mark updated = *now;

            updated.interval = true;
            updated.start = qMin(m_cursor[0], m_cursor[1]);
            updated.end = qMax(m_cursor[0], m_cursor[1]);
            m_marks->update(updated);
        }
    })->setEnabled(m_cursorSet[0] && m_cursorSet[1]);
    menu.addAction(QStringLiteral("Скопировать ссылку"), this, [this, id] {
        if (const Mark *now = m_marks->find(id)) {
            QGuiApplication::clipboard()->setText(markReference(*now));
        }
    });
    menu.addSeparator();
    menu.addAction(QStringLiteral("Скрыть"), this, [this, id] {
        if (const Mark *now = m_marks->find(id)) {
            Mark updated = *now;

            updated.visible = false;
            m_marks->update(updated);
        }
    });
    menu.addAction(QStringLiteral("Удалить"), this, [this, id] { m_marks->remove(id); });
    menu.exec(globalPos);
}

QString WaveformView::helpText()
{
    return QStringLiteral(
        "Мышь над графиком:\n"
        "  указатель над лучом - плашка со значением в этом месте;\n"
        "  колесо - масштаб вокруг указателя;\n"
        "  Ctrl + колесо - высота лучей (так же и над колонкой имён);\n"
        "  левая кнопка с протяжкой - сдвиг окна (выключает слежение);\n"
        "  Shift + левая кнопка с протяжкой - выделить участок и показать его во всё окно;\n"
        "  правая кнопка - меню: X1 сюда, X2 сюда, метка здесь, метка на интервал X1–X2, ссылка на момент;\n"
        "  средняя кнопка - курсоры X1 и X2 по очереди (липнут к сменам значений, Alt - не липнут);\n"
        "  левая кнопка у линии курсора - перетащить курсор.\n"
        "Шкала времени сверху:\n"
        "  левая кнопка - X1, правая - X2 (можно вести, не отпуская);\n"
        "  двойной щелчок - метка; правая кнопка по флажку метки - описание, курсоры на метку, ссылка, удалить.\n"
        "Колонка имён:\n"
        "  щелчок - выбрать луч, протяжка по вертикали - переставить;\n"
        "  Ctrl + щелчок - добавить луч к выбранным или убрать, Shift + щелчок - выбрать подряд, Ctrl+A - все;\n"
        "  выбранные лучи переставляются, уходят в группу и убираются (Delete) вместе;\n"
        "  граница между именами и графиком тянется мышью - колонка имён шире или уже;\n"
        "  правая кнопка - меню луча: вид, порядок, «Найти значение…», убрать;\n"
        "  щелчок по заголовку группы - свернуть или развернуть;\n"
        "  свои группы: правая кнопка по лучу - «Группа», по пустому месту - «Новая группа…»;\n"
        "  луч, брошенный на заголовок группы, уходит в неё; брошенный ниже всего списка - выходит из группы;\n"
        "  правая кнопка по заголовку своей группы - переименовать, передвинуть, расформировать;\n"
        "  колесо - прокрутка списка.\n"
        "Клавиши (фокус на графике):\n"
        "  → / ← - X1 на следующую / предыдущую смену значения выбранного луча;\n"
        "  Shift + → / ← - то же для X2;\n"
        "  1 и 2 - курсоры X1 и X2 под указателем;\n"
        "  Ctrl + → / ← - к следующей / предыдущей метке;\n"
        "  Ctrl + «+» / Ctrl + «−» - лучи выше / ниже, Ctrl + 0 - обычной высоты;\n"
        "  B - метка-точка в X1 (без X1 - под указателем); I - метка-интервал между X1 и X2;\n"
        "  Delete - убрать выбранный луч; Esc - отменить перетаскивание или выделение.\n"
        "Когда стоят оба курсора, справа от имени луча - значения в X1 и X2,\n"
        "разность (у чисел) и число смен значения между курсорами.\n"
        "Большой архив (открыт по участкам):\n"
        "  на отдалении лучи - по сводке (огибающая у кривых, полосы по значению на конец интервала),\n"
        "  такие места чуть подкрашены, в углу графика - «сводка по …»;\n"
        "  при приближении (окно до 30 мин) участок вокруг окна грузится в фоне и рисуется точно;\n"
        "  стрелки ищут смены по всему архиву, «Найти значение…» - в загруженном участке.");
}

} // namespace um
