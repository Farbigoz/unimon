#include "unimon/app/markspanel.h"
#include "unimon/app/theme.h"
#include "unimon/core/marks.h"
#include "unimon/core/timeformat.h"

#include <QApplication>
#include <QClipboard>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QToolButton>
#include <QTreeWidget>
#include <QtTest>

#include <memory>

using namespace um;

namespace {

enum Column {
    ColVisible = 0,
    ColId,
    ColStart,
    ColDuration,
    ColText,
};

Mark makeMark(const bool interval, const TimeUs start, const TimeUs end, const QString &text,
              const MarkAuthor author = MarkAuthor::User, const QString &signal = QString())
{
    Mark mark;

    mark.interval = interval;
    mark.start = start;
    mark.end = end;
    mark.text = text;
    mark.author = author;
    mark.signal = signal;

    return mark;
}

QAction *findAction(const QMenu *menu, const QString &name)
{
    return menu->findChild<QAction *>(name);
}

} // namespace

class TestMarksPanel : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void fillsFromStore();
    void updatesOnChange();
    void keepsSelectionById();
    void visibilityWritesToStore();
    void descriptionEditWritesToStore();
    void captureNoteBothWays();
    void captureNoteKeepsCursor();
    void deltaLabel();
    void goToOnCurrentChange();
    void selectMarkIsSilent();
    void clickGoesToMark();
    void measureOnDoubleClick();
    void removeSelectedWorks();
    void deleteKeyRemovesSingle();
    void contextMenuContents();
    void contextMenuForInterval();
    void copyReferences();
    void toggleVisibleAction();
    void removeAgentMarks();
    void agentFilter();
    void screenshots();

private:
    QTreeWidget *view() const { return m_panel->findChild<QTreeWidget *>(QStringLiteral("marksView")); }
    QLabel *delta() const { return m_panel->findChild<QLabel *>(QStringLiteral("marksDelta")); }
    QPlainTextEdit *noteEdit() const { return m_panel->findChild<QPlainTextEdit *>(QStringLiteral("captureNote")); }
    QToolButton *agentButton() const { return m_panel->findChild<QToolButton *>(QStringLiteral("showAgentMarks")); }

    QStringList column(int col) const;
    QPoint cellCenter(int row, int col) const;
    void doubleClick(int row, int col) const;

    void fillSample();

    MarkStore *m_store = nullptr;
    MarksPanel *m_panel = nullptr;
    int m_id1 = 0; // точка, 1.5 с
    int m_id2 = 0; // интервал 2-3 с, агента
    int m_id3 = 0; // интервал 4363.. (1:12:40.123 - 1:12:40.423)
    int m_id4 = 0; // точка, 0.5 с (раньше всех)
};

void TestMarksPanel::init()
{
    m_store = new MarkStore;
    m_panel = new MarksPanel(m_store);
    m_panel->resize(330, 520);
}

void TestMarksPanel::cleanup()
{
    delete m_panel;
    delete m_store;
    m_panel = nullptr;
    m_store = nullptr;
}

QStringList TestMarksPanel::column(const int col) const
{
    QStringList result;

    for (int i = 0; i < view()->topLevelItemCount(); i++) {
        result.append(view()->topLevelItem(i)->text(col));
    }

    return result;
}

/*
 * Середина ячейки на экране. Ширина колонок по содержимому зависит от масштаба
 * монитора, на котором открылось окно: при 175% колонки левее описания занимают
 * почти всё окно, и описание оказывается за правым краем. Ячейку сначала
 * прокручиваем в видимую часть - щелчок попадает в неё на любом мониторе.
 */
QPoint TestMarksPanel::cellCenter(const int row, const int col) const
{
    const QModelIndex index = view()->model()->index(row, col);

    view()->scrollTo(index);

    const QPoint center = view()->visualRect(index).center();

    if (!view()->viewport()->rect().contains(center)) {
        qWarning("cell %d,%d is outside the viewport", row, col);
    }

    return center;
}

/* QTest::mouseDClick не посылает второе нажатие, а представление без него двойной щелчок не признаёт. */
void TestMarksPanel::doubleClick(const int row, const int col) const
{
    QWidget *viewport = view()->viewport();
    const QPoint pos = cellCenter(row, col);

    QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, pos);
    QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, pos);

    QMouseEvent event(QEvent::MouseButtonDblClick, pos, viewport->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);

    QApplication::sendEvent(viewport, &event);
    QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, pos);
}

void TestMarksPanel::fillSample()
{
    m_id1 = m_store->add(makeMark(false, 1500000, 1500000, QStringLiteral("залипание"), MarkAuthor::User,
                                  QStringLiteral("UTR 5/A/K_OK/STATE")));
    m_id2 = m_store->add(makeMark(true, 2000000, 3000000, QStringLiteral("агент: провал"), MarkAuthor::Agent));
    m_id3 = m_store->add(makeMark(true, 4360123000, 4360423000, QStringLiteral("длинный интервал")));
    m_id4 = m_store->add(makeMark(false, 500000, 500000, QStringLiteral("раньше всех")));
}

void TestMarksPanel::fillsFromStore()
{
    QCOMPARE(view()->topLevelItemCount(), 0);
    QCOMPARE(delta()->text(), QStringLiteral("Меток: 0, из них агента: 0"));

    fillSample();

    /* Порядок хранилища: по началу. */
    QCOMPARE(column(ColId), (QStringList{QString::number(m_id4), QString::number(m_id1), QString::number(m_id2),
                                         QString::number(m_id3)}));
    QCOMPARE(column(ColText), (QStringList{QStringLiteral("раньше всех"), QStringLiteral("залипание"),
                                           QStringLiteral("агент: провал"), QStringLiteral("длинный интервал")}));
    QCOMPARE(column(ColStart).at(3), QStringLiteral("1:12:40.123"));
    QCOMPARE(column(ColStart).at(1), formatAxisTime(1500000, 1000));
    QCOMPARE(column(ColDuration).at(2), formatDuration(1000000));
    QCOMPARE(column(ColDuration).at(3), formatDuration(300000));
    QCOMPARE(column(ColDuration).at(0), QStringLiteral("—"));

    /* Подсказка строки - ссылка на метку. */
    const Mark *mark = m_store->find(m_id1);

    QVERIFY(mark != nullptr);
    QVERIFY(view()->topLevelItem(1)->toolTip(ColText).startsWith(markReference(*mark)));
    QVERIFY(view()->topLevelItem(2)->toolTip(ColText).contains(QStringLiteral("Метка агента")));
    QVERIFY(!view()->topLevelItem(1)->toolTip(ColText).contains(QStringLiteral("Метка агента")));
    QCOMPARE(view()->topLevelItem(1)->checkState(ColVisible), Qt::Checked);

    QCOMPARE(delta()->text(), QStringLiteral("Меток: 4, из них агента: 1"));
    QCOMPARE(view()->selectionMode(), QAbstractItemView::ExtendedSelection);
}

void TestMarksPanel::updatesOnChange()
{
    fillSample();

    Mark mark = *m_store->find(m_id1);

    mark.text = QStringLiteral("другой текст");
    mark.start = 5000000000;
    mark.end = 5000000000;
    m_store->update(mark);

    QCOMPARE(column(ColText).last(), QStringLiteral("другой текст"));
    QCOMPARE(column(ColId).last(), QString::number(m_id1));
    QCOMPARE(view()->topLevelItemCount(), 4);

    m_store->remove(m_id4);
    QCOMPARE(view()->topLevelItemCount(), 3);

    m_store->clear();
    QCOMPARE(view()->topLevelItemCount(), 0);
    QCOMPARE(delta()->text(), QStringLiteral("Меток: 0, из них агента: 0"));
}

void TestMarksPanel::keepsSelectionById()
{
    fillSample();
    m_panel->selectMark(m_id2);
    view()->topLevelItem(3)->setSelected(true);

    QCOMPARE(m_panel->selectedIds(), (QVector<int>{m_id2, m_id3}));

    /* Новая метка встала в начало, строки сдвинулись: выделены те же метки. */
    m_store->add(makeMark(false, 100, 100, QStringLiteral("самая первая")));

    QCOMPARE(m_panel->selectedIds(), (QVector<int>{m_id2, m_id3}));
    QCOMPARE(view()->currentItem()->text(ColId), QString::number(m_id2));

    /* Метка сменила место в списке. */
    Mark mark = *m_store->find(m_id2);

    mark.start = 8000000;
    mark.end = 9000000;
    m_store->update(mark);

    QCOMPARE(m_panel->selectedIds(), (QVector<int>{m_id2, m_id3}));
    QCOMPARE(view()->currentItem()->text(ColId), QString::number(m_id2));

    /* Удалили выделенную: остаётся выделенной другая. */
    m_store->remove(m_id3);
    QCOMPARE(m_panel->selectedIds(), (QVector<int>{m_id2}));
}

void TestMarksPanel::visibilityWritesToStore()
{
    fillSample();

    QVERIFY(m_store->find(m_id1)->visible);

    QSignalSpy spy(m_store, &MarkStore::changed);

    view()->topLevelItem(1)->setCheckState(ColVisible, Qt::Unchecked);

    QVERIFY(!m_store->find(m_id1)->visible);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(view()->topLevelItem(1)->checkState(ColVisible), Qt::Unchecked);

    /* Хранилище меняют снаружи: галочка следует за ним и обратно в хранилище не пишет. */
    Mark mark = *m_store->find(m_id1);

    mark.visible = true;
    m_store->update(mark);

    QCOMPARE(spy.count(), 2);
    QCOMPARE(view()->topLevelItem(1)->checkState(ColVisible), Qt::Checked);
}

void TestMarksPanel::descriptionEditWritesToStore()
{
    fillSample();

    view()->topLevelItem(1)->setText(ColText, QStringLiteral("новое описание"));

    QCOMPARE(m_store->find(m_id1)->text, QStringLiteral("новое описание"));
    QCOMPARE(m_store->find(m_id1)->signal, QStringLiteral("UTR 5/A/K_OK/STATE"));

    /* Таблица ячейку описания открывает для правки двойным щелчком, остальные колонки не правятся. */
    QCOMPARE(view()->editTriggers(), QAbstractItemView::NoEditTriggers);
}

void TestMarksPanel::captureNoteBothWays()
{
    QCOMPARE(noteEdit()->toPlainText(), QString());
    QVERIFY(!noteEdit()->placeholderText().isEmpty());

    /* Из хранилища в поле. */
    m_store->setNote(QStringLiteral("стенд 2"));
    QCOMPARE(noteEdit()->toPlainText(), QStringLiteral("стенд 2"));

    /* Из поля в хранилище: с задержкой. */
    noteEdit()->setPlainText(QStringLiteral("стенд 3, выдернули кабель"));
    QTRY_COMPARE_WITH_TIMEOUT(m_store->note(), QStringLiteral("стенд 3, выдернули кабель"), 3000);

    /* И по потере фокуса сразу: шлём событие напрямую. */
    noteEdit()->setPlainText(QStringLiteral("правка без ожидания"));
    QFocusEvent out(QEvent::FocusOut);
    QApplication::sendEvent(noteEdit(), &out);
    QCOMPARE(m_store->note(), QStringLiteral("правка без ожидания"));

    /* Правка метки не затирает ещё не отправленный текст. */
    fillSample();
    noteEdit()->setPlainText(QStringLiteral("набираю"));

    Mark mark = *m_store->find(m_id1);

    mark.text = QStringLiteral("x");
    m_store->update(mark);
    QCOMPARE(noteEdit()->toPlainText(), QStringLiteral("набираю"));
    QTRY_COMPARE_WITH_TIMEOUT(m_store->note(), QStringLiteral("набираю"), 3000);
}

void TestMarksPanel::captureNoteKeepsCursor()
{
    noteEdit()->setPlainText(QStringLiteral("первая вторая"));
    QTRY_COMPARE_WITH_TIMEOUT(m_store->note(), QStringLiteral("первая вторая"), 3000);

    QTextCursor cursor = noteEdit()->textCursor();

    cursor.setPosition(6);
    noteEdit()->setTextCursor(cursor);

    /* Запись в хранилище и отклик changed() положения курсора не трогают. */
    QFocusEvent out(QEvent::FocusOut);

    noteEdit()->insertPlainText(QStringLiteral("-"));
    QApplication::sendEvent(noteEdit(), &out);

    QCOMPARE(m_store->note(), QStringLiteral("первая- вторая"));
    QCOMPARE(noteEdit()->textCursor().position(), 7);

    /* Внешняя правка: курсор остаётся на месте, насколько позволяет длина. */
    m_store->setNote(QStringLiteral("первая-вторая!"));
    QCOMPARE(noteEdit()->toPlainText(), QStringLiteral("первая-вторая!"));
    QCOMPARE(noteEdit()->textCursor().position(), 7);
}

void TestMarksPanel::deltaLabel()
{
    fillSample();

    /* Две метки: точка 0.5 с и интервал 2-3 с, ранняя - точка. */
    view()->topLevelItem(0)->setSelected(true);
    view()->topLevelItem(2)->setSelected(true);

    QCOMPARE(delta()->text(), QStringLiteral("Между метками %1 и %2: %3")
                                  .arg(m_id4)
                                  .arg(m_id2)
                                  .arg(formatDuration(1500000)));

    /* Ранняя - интервал: добавляется расстояние от его конца. */
    view()->clearSelection();
    view()->topLevelItem(2)->setSelected(true);
    view()->topLevelItem(3)->setSelected(true);

    QCOMPARE(delta()->text(), QStringLiteral("Между метками %1 и %2: %3 (от конца первой: %4)")
                                  .arg(m_id2)
                                  .arg(m_id3)
                                  .arg(formatDuration(4360123000 - 2000000))
                                  .arg(formatDuration(4360123000 - 3000000)));

    /* Одна метка-интервал: длительность. */
    view()->clearSelection();
    view()->topLevelItem(3)->setSelected(true);
    QCOMPARE(delta()->text(), QStringLiteral("Метка %1: длительность %2").arg(m_id3).arg(formatDuration(300000)));

    /* Одна точка и три метки: счётчик. */
    view()->clearSelection();
    view()->topLevelItem(0)->setSelected(true);
    QCOMPARE(delta()->text(), QStringLiteral("Меток: 4, из них агента: 1"));

    view()->selectAll();
    QCOMPARE(delta()->text(), QStringLiteral("Меток: 4, из них агента: 1"));

    view()->clearSelection();
    QCOMPARE(delta()->text(), QStringLiteral("Меток: 4, из них агента: 1"));
}

void TestMarksPanel::goToOnCurrentChange()
{
    fillSample();

    QSignalSpy spy(m_panel, &MarksPanel::goToRequested);

    view()->setCurrentItem(view()->topLevelItem(1));

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), m_id1);

    /* Перестроение списка само по себе сигнала не даёт. */
    spy.clear();
    m_store->add(makeMark(false, 100, 100, QStringLiteral("ещё")));
    m_store->remove(m_id4);
    QCOMPARE(spy.count(), 0);
}

void TestMarksPanel::selectMarkIsSilent()
{
    fillSample();

    QSignalSpy spy(m_panel, &MarksPanel::goToRequested);

    m_panel->selectMark(m_id3);

    QCOMPARE(spy.count(), 0);
    QCOMPARE(m_panel->selectedIds(), (QVector<int>{m_id3}));
    QCOMPARE(view()->currentItem()->text(ColId), QString::number(m_id3));

    /* Несуществующая метка выбор не меняет. */
    m_panel->selectMark(999);
    QCOMPARE(m_panel->selectedIds(), (QVector<int>{m_id3}));

    /* Следующая смена строки пользователем сигнал даёт. */
    view()->setCurrentItem(view()->topLevelItem(0));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), m_id4);
}

void TestMarksPanel::clickGoesToMark()
{
    fillSample();
    m_panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_panel));

    QSignalSpy spy(m_panel, &MarksPanel::goToRequested);

    QTest::mouseClick(view()->viewport(), Qt::LeftButton, Qt::NoModifier, cellCenter(1, ColStart));

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), m_id1);
    QCOMPARE(m_panel->selectedIds(), (QVector<int>{m_id1}));
}

void TestMarksPanel::measureOnDoubleClick()
{
    fillSample();
    m_panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_panel));

    QSignalSpy spy(m_panel, &MarksPanel::measureRequested);

    /* Двойной щелчок по интервалу вне описания. */
    doubleClick(2, ColStart);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), m_id2);

    /* По точке - нечего ставить. */
    spy.clear();
    doubleClick(1, ColStart);
    QCOMPARE(spy.count(), 0);

    /* По описанию - правка, а не измерение. */
    doubleClick(3, ColText);
    QCOMPARE(spy.count(), 0);
    QVERIFY(view()->findChild<QLineEdit *>() != nullptr);
}

void TestMarksPanel::removeSelectedWorks()
{
    fillSample();

    view()->topLevelItem(0)->setSelected(true);
    view()->topLevelItem(2)->setSelected(true);
    m_panel->removeSelected(false);

    QCOMPARE(m_store->marks().size(), 2);
    QVERIFY(m_store->find(m_id4) == nullptr);
    QVERIFY(m_store->find(m_id2) == nullptr);
    QCOMPARE(view()->topLevelItemCount(), 2);

    /* Ничего не выделено - ничего не удаляется. */
    view()->clearSelection();
    m_panel->removeSelected(false);
    QCOMPARE(m_store->marks().size(), 2);
}

void TestMarksPanel::deleteKeyRemovesSingle()
{
    fillSample();
    m_panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_panel));

    m_panel->selectMark(m_id1);
    view()->setFocus();
    QTest::keyClick(view(), Qt::Key_Delete);

    QVERIFY(m_store->find(m_id1) == nullptr);
    QCOMPARE(m_store->marks().size(), 3);
}

void TestMarksPanel::contextMenuContents()
{
    /* Ничего не выделено, меток агента нет. */
    m_store->add(makeMark(false, 1000, 1000, QStringLiteral("точка")));

    std::unique_ptr<QMenu> menu(m_panel->createContextMenu());
    const QList<QAction *> actions = menu->actions();

    QCOMPARE(actions.size(), 6);
    QVERIFY(actions.at(4)->isSeparator());
    QVERIFY(!findAction(menu.get(), QStringLiteral("markGoTo"))->isEnabled());
    QVERIFY(!findAction(menu.get(), QStringLiteral("markCopyRef"))->isEnabled());
    QVERIFY(!findAction(menu.get(), QStringLiteral("markRemove"))->isEnabled());
    QVERIFY(!findAction(menu.get(), QStringLiteral("markRemoveAgent"))->isEnabled());
    QVERIFY(findAction(menu.get(), QStringLiteral("markMeasure")) == nullptr);

    /* Выделена точка: измерения нет. */
    m_panel->selectMark(m_store->marks().first().id);
    menu.reset(m_panel->createContextMenu());

    QVERIFY(findAction(menu.get(), QStringLiteral("markGoTo"))->isEnabled());
    QVERIFY(findAction(menu.get(), QStringLiteral("markCopyRef"))->isEnabled());
    QVERIFY(findAction(menu.get(), QStringLiteral("markRemove"))->isEnabled());
    QVERIFY(findAction(menu.get(), QStringLiteral("markMeasure")) == nullptr);
    QCOMPARE(findAction(menu.get(), QStringLiteral("markToggleVisible"))->text(), QStringLiteral("Скрыть"));

    /* Появилась метка агента - пункт включается. */
    m_store->add(makeMark(false, 2000, 2000, QStringLiteral("агент"), MarkAuthor::Agent));
    menu.reset(m_panel->createContextMenu());
    QVERIFY(findAction(menu.get(), QStringLiteral("markRemoveAgent"))->isEnabled());
}

void TestMarksPanel::contextMenuForInterval()
{
    fillSample();
    m_panel->selectMark(m_id3);

    std::unique_ptr<QMenu> menu(m_panel->createContextMenu());
    QAction *measure = findAction(menu.get(), QStringLiteral("markMeasure"));

    QVERIFY(measure != nullptr);
    QVERIFY(measure->isEnabled());
    QCOMPARE(menu->actions().size(), 7);

    QSignalSpy spy(m_panel, &MarksPanel::measureRequested);

    measure->trigger();
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), m_id3);

    QSignalSpy goSpy(m_panel, &MarksPanel::goToRequested);

    findAction(menu.get(), QStringLiteral("markGoTo"))->trigger();
    QCOMPARE(goSpy.count(), 1);
    QCOMPARE(goSpy.at(0).at(0).toInt(), m_id3);

    /* Выделено несколько: измерение пропадает. */
    view()->topLevelItem(0)->setSelected(true);
    menu.reset(m_panel->createContextMenu());
    QVERIFY(findAction(menu.get(), QStringLiteral("markMeasure")) == nullptr);
}

void TestMarksPanel::copyReferences()
{
    fillSample();

    /* Одна метка. */
    m_panel->selectMark(m_id1);

    std::unique_ptr<QMenu> menu(m_panel->createContextMenu());

    const QString first = markReference(*m_store->find(m_id1));

    for (int attempt = 0; attempt < 10 && QGuiApplication::clipboard()->text() != first; attempt++) {
        findAction(menu.get(), QStringLiteral("markCopyRef"))->trigger();
        QTest::qWait(100);
    }

    QCOMPARE(QGuiApplication::clipboard()->text(), first);

    /* Несколько: по строке на метку, в порядке списка. */
    view()->topLevelItem(3)->setSelected(true);
    menu.reset(m_panel->createContextMenu());
    findAction(menu.get(), QStringLiteral("markCopyRef"))->trigger();

    QCOMPARE(QGuiApplication::clipboard()->text(),
             markReference(*m_store->find(m_id1)) + QLatin1Char('\n') + markReference(*m_store->find(m_id3)));
}

void TestMarksPanel::toggleVisibleAction()
{
    fillSample();
    m_panel->selectMark(m_id1);
    view()->topLevelItem(3)->setSelected(true);

    std::unique_ptr<QMenu> menu(m_panel->createContextMenu());

    QCOMPARE(findAction(menu.get(), QStringLiteral("markToggleVisible"))->text(), QStringLiteral("Скрыть"));
    findAction(menu.get(), QStringLiteral("markToggleVisible"))->trigger();

    QVERIFY(!m_store->find(m_id1)->visible);
    QVERIFY(!m_store->find(m_id3)->visible);
    QVERIFY(m_store->find(m_id2)->visible);

    menu.reset(m_panel->createContextMenu());
    QCOMPARE(findAction(menu.get(), QStringLiteral("markToggleVisible"))->text(), QStringLiteral("Показать"));
    findAction(menu.get(), QStringLiteral("markToggleVisible"))->trigger();

    QVERIFY(m_store->find(m_id1)->visible);
    QVERIFY(m_store->find(m_id3)->visible);
}

void TestMarksPanel::removeAgentMarks()
{
    fillSample();
    m_store->add(makeMark(false, 7000000, 7000000, QStringLiteral("ещё агент"), MarkAuthor::Agent));

    m_panel->removeAgentMarks(false);

    QCOMPARE(m_store->marks().size(), 3);

    for (const Mark &mark : m_store->marks()) {
        QVERIFY(mark.author == MarkAuthor::User);
    }

    QCOMPARE(view()->topLevelItemCount(), 3);
}

void TestMarksPanel::agentFilter()
{
    fillSample();

    QVERIFY(agentButton()->isCheckable());
    QVERIFY(agentButton()->isChecked());

    m_panel->selectMark(m_id2);
    agentButton()->setChecked(false);

    QCOMPARE(view()->topLevelItemCount(), 3);
    QVERIFY(!column(ColId).contains(QString::number(m_id2)));
    QCOMPARE(delta()->text(), QStringLiteral("Меток: 3, из них агента: 0"));

    /* В хранилище ничего не изменилось. */
    QCOMPARE(m_store->marks().size(), 4);
    QVERIFY(m_store->find(m_id2)->visible);

    /* Скрытую фильтром метку выбрать нельзя. */
    m_panel->selectMark(m_id2);
    QVERIFY(!m_panel->selectedIds().contains(m_id2));

    agentButton()->setChecked(true);
    QCOMPARE(view()->topLevelItemCount(), 4);
    QCOMPARE(column(ColId).at(2), QString::number(m_id2));
}

void TestMarksPanel::screenshots()
{
    const QString dir = qEnvironmentVariable("UNIMON_TEST_SHOTS");

    if (dir.isEmpty()) {
        QSKIP("UNIMON_TEST_SHOTS не задана: снимки не пишутся");
    }

    fillSample();
    m_store->add(makeMark(true, 2500000, 2600000, QStringLiteral("метка агента: короткий выброс на линии"),
                          MarkAuthor::Agent));

    Mark hidden = *m_store->find(m_id1);

    hidden.visible = false;
    m_store->update(hidden);
    m_store->setNote(QStringLiteral("Стенд 2, на 1:12 выдернули кабель питания, потом вставили обратно."));

    const bool wasDark = QApplication::palette().color(QPalette::Window).lightness() < 128;

    m_panel->resize(330, 480);
    m_panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_panel));

    for (const bool dark : {false, true}) {
        applyTheme(dark);
        m_panel->selectMark(m_id1);
        view()->topLevelItem(3)->setSelected(true);
        QTest::qWait(50);

        const QString name = dir + (dark ? QStringLiteral("/markspanel_dark.png") : QStringLiteral("/markspanel_light.png"));

        QVERIFY(m_panel->grab().save(name));
    }

    applyTheme(wasDark);
}

QTEST_MAIN(TestMarksPanel)
#include "tst_markspanel.moc"
