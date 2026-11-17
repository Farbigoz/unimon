#pragma once

/*
 * Панель меток: список меток захвата и описание захвата.
 *
 * Данные целиком в MarkStore, панель их только показывает и правит: галочка
 * "показывать на графике" и описание метки пишутся в хранилище через update,
 * удаление - через remove. Список строится заново по сигналу changed(), но
 * выделение, текущая строка и прокрутка сохраняются по номерам меток, а
 * открытое редактирование ячейки не прерывается.
 *
 * Сама панель график не двигает: щелчок по строке даёт goToRequested, двойной
 * щелчок по интервалу - measureRequested, а окно решает, что с ними делать.
 * Кнопка "Метки агента" только отбирает строки списка и в хранилище ничего не пишет.
 */

#include <QTimer>
#include <QVector>
#include <QWidget>

class QLabel;
class QMenu;
class QPlainTextEdit;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace um {

class MarkStore;
struct Mark;

class MarksPanel : public QWidget
{
    Q_OBJECT

public:
    explicit MarksPanel(MarkStore *marks, QWidget *parent = nullptr);

    /* Номера выделенных меток в порядке списка. */
    QVector<int> selectedIds() const;

    /*
     * Делает метку текущей и единственной выделенной, прокручивает к ней. Сигнал
     * goToRequested не посылается: так откликается панель, когда метку выбрали
     * на графике. Если метки нет в списке (например, скрыта фильтром), ничего не меняет.
     */
    void selectMark(int id);

    /* Удаляет выделенные метки; для нескольких при confirm спрашивает подтверждение. */
    void removeSelected(bool confirm = true);

    /* Удаляет все метки агента; при confirm спрашивает подтверждение. */
    void removeAgentMarks(bool confirm = true);

    /*
     * Меню для выделенных меток. Вызывающая сторона владеет меню. Действия
     * названы: markGoTo, markMeasure (только если выделен ровно один интервал),
     * markCopyRef, markToggleVisible, markRemove, markRemoveAgent.
     */
    QMenu *createContextMenu();

signals:
    /* Строку выбрали щелчком или клавишами: перенести график к метке. */
    void goToRequested(int id);

    /* Интервал надо поставить на границы курсоров X1-X2. */
    void measureRequested(int id);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void sync();
    void fillItem(QTreeWidgetItem *item, const Mark &mark) const;
    void onItemChanged(QTreeWidgetItem *item, int column);
    void onCurrentChanged(QTreeWidgetItem *current);
    void onDoubleClicked(QTreeWidgetItem *item, int column);
    void showContextMenu(const QPoint &pos);
    void updateDelta();

    void syncNote();
    void flushNote();

    int idOf(const QTreeWidgetItem *item) const;
    QTreeWidgetItem *itemOf(int id) const;
    void setVisibleForSelected(bool visible);
    void copyReferences();

    MarkStore *m_marks;

    QPlainTextEdit *m_note;
    QToolButton *m_agents;
    QTreeWidget *m_view;
    QLabel *m_delta;
    QTimer m_noteTimer;

    QString m_storeNote; // описание, каким панель его знает в хранилище
    bool m_rebuilding = false; // идёт согласование списка с хранилищем
    bool m_silent = false; // смена текущей строки не должна давать goToRequested
};

} // namespace um
