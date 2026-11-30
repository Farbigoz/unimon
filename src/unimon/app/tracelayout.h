#pragma once

/*
 * Список лучей графика: сами лучи, свои группы, группировка по устройствам,
 * свёрнутые группы, выбор и строки списка сверху вниз (rowItems). Без рисования
 * и без окна: WaveformView держит один такой список, рисует его и переводит
 * строки в пиксели экрана. Номера строк (row) - номера лучей в traces().
 *
 * Группировка (setGrouped): лучи одного устройства (первая часть пути до "/") идут
 * подряд под строкой-заголовком, группы - в порядке первого луча устройства, внутри
 * группы - в порядке traces(); сам список лучей группировка не переставляет.
 * Если все лучи с одного устройства или включена группировка, имена пишутся без
 * устройства (shortNames).
 *
 * Свои группы (addGroup, setGroupOfPaths): именованные заголовки, под которые лучи
 * раскладывает пользователь. Лучи вне групп стоят сверху, ниже - группы в порядке
 * groups(), в том числе пустые. Список лучей держится в том же порядке, что и на
 * экране: смена группы луча переставляет его в traces(). Пока включена группировка
 * по устройствам, свои группы не показываются, но и не теряются.
 *
 * Выбор: текущий луч (selected) и множество выбранных по путям; текущий выбран
 * всегда. Луч в свёрнутой группе на экране не стоит и в selectedTraces() не входит.
 */

#include "unimon/app/traceconfig.h"
#include "unimon/core/timebase.h"
#include "unimon/core/trace.h"

#include <QSet>
#include <QStringList>
#include <QVector>

namespace um {

class Registry;

class TraceLayout
{
public:
    /*
     * Высота строки луча (у кривой - выше) и строки-заголовка: она ниже строки луча, чтобы
     * группы не съедали место. Это высоты по умолчанию; окно задаёт свои (setRowHeights)
     * под масштаб экрана и высоту лучей.
     */
    static constexpr int kRowHeight = 28;
    static constexpr int kAnalogRowHeight = 72;
    static constexpr int kHeaderHeight = 20;

    struct Trace {
        QString path;
        int signal = -1; // номер в реестре или -1, пока сигнал не появился
        int color = 0;   // номер цвета: закреплён за лучом и не меняется при перестановках
        TraceStyle style = TraceStyle::Auto;
        QString group; // своя группа; пусто - вне групп

        /* Имя, укороченное под ширину elidedWidth: пересчитывается, только когда ширина или вид имени изменились. */
        QString elidedName;
        int elidedWidth = -1;
        bool elidedShort = false;

        /* Измерение между курсорами: считается заново, только когда изменилось что-то из ключа. */
        TimeUs measureFrom = 0;
        TimeUs measureTo = 0;
        quint64 measureRevision = 0;
        TimeUs measureSpanEnd = 0;
        TimeMode measureMode = TimeMode::Device;
        int measureSignal = -1;
        bool measureValid = false;
        bool known1 = false;
        bool known2 = false;
        qint64 value1 = 0;
        qint64 value2 = 0;
        int changes = 0;

        /*
         * Измерение у большого архива: значения текстом (из участка или сводки), число
         * смен по сводке - примерное; ключ кэша - ещё и участок и разрешение сводки.
         */
        bool measureText = false;
        QString text1;
        QString text2;
        bool approx = false;
        quint64 measureWindow = 0;
        TimeUs measureResolution = 0;
    };

    /* Строка списка: луч (trace >= 0) или заголовок (group >= 0, номер в headerNames()). top - от начала списка. */
    struct RowItem {
        int trace = -1;
        int group = -1;
        int top = 0;
        int height = 0;
    };

    /* registry - откуда берутся номера сигналов и их вид; без реестра все лучи ждут свой сигнал. */
    explicit TraceLayout(const Registry *registry = nullptr);

    int count() const { return m_traces.size(); }
    const QVector<Trace> &traces() const { return m_traces; }
    const Trace &trace(int row) const { return m_traces[row]; }

    /* Для номера сигнала и кэшей рисования; путь, группу и порядок меняют только методы списка. */
    Trace &trace(int row) { return m_traces[row]; }

    /* Номер луча с этим путём или -1. */
    int indexOf(const QString &path) const;

    QStringList paths() const;
    QVector<TraceConfig> configs() const;

    /*
     * Вставляет лучи перед строкой row (в конец при row < 0 или row > count()). Пустые и
     * уже стоящие пути пропускаются. Луч, вставленный перед лучом группы, попадает в эту
     * группу; вставленный в конец - вне групп. false - не добавилось ни одного.
     */
    bool add(const QStringList &paths, int row = -1);

    /* Убирает луч; выбор едет со своим лучом, а если убрали сам текущий - текущим становится следующий. */
    bool remove(int row);
    bool clear();

    /*
     * Заменяет все лучи. Пустые и повторные пути пропускаются, color < 0 - свободный номер
     * цвета (после всех заданных). Группы лучей, которых ещё нет, заводятся. Выбор сбрасывается.
     */
    void setConfigs(const QVector<TraceConfig> &configs);

    bool setStyle(int row, TraceStyle style);

    /* Вид, которым луч рисуется: Auto раскрывается по виду сигнала, строки - всегда состояния. */
    TraceStyle effectiveStyle(const Trace &trace) const;
    int rowHeight(const Trace &trace) const;

    /* Высоты строк: луча, луча-кривой и заголовка группы, в пикселях; меньше 1 не бывает. */
    void setRowHeights(int row, int analogRow, int header);
    int headerHeight() const { return m_headerHeight; }

    /* Сигнал с путём path появился под номером signal: ждавший его луч оживает. false - такого луча нет. */
    bool resolve(const QString &path, int signal);

    /* Реестр сброшен: все лучи ждут сигналы заново. */
    void unresolveAll();

    /* Меняет местами лучи from и to; текущим становится луч на месте to. false - to вне списка. */
    bool swap(int from, int to);

    /* Ближайший луч выше (step = -1) или ниже (step = 1) под тем же заголовком (groupKey); -1 - нет такого. */
    int neighbour(int row, int step) const;

    /* Текущий луч или -1. */
    int selected() const { return m_selected; }
    bool isSelected(int row) const;
    void selectOnly(int row);

    /* Текущим становится row; выбранные остаются. */
    void setCurrent(int row) { m_selected = row; }

    /* Shift + щелчок: выбраны все лучи на экране от текущего до row; текущий остаётся точкой отсчёта. */
    void selectRange(int row);

    /* Ctrl + щелчок: row добавляется к выбранным (и становится текущим) или уходит из них. */
    void toggleSelected(int row);

    /* Выбраны все лучи на экране. */
    void selectAllShown();

    /* Выбранные лучи по возрастанию номера, только те, что на экране (не в свёрнутой группе). */
    QVector<int> selectedTraces() const;

    /* Лучи, которые поедут за взятым: все выбранные, если взят один из них, иначе он один. */
    QVector<int> dragRows(int row) const;

    /* Группировка по устройствам. */
    bool grouped() const { return m_grouped; }
    bool setGrouped(bool on);

    /*
     * Свои группы в порядке показа. Имя - непустая строка без пробелов по краям, имена
     * не повторяются. addGroup и renameGroup возвращают false, если имя пустое или занято
     * (renameGroup - и если группы from нет); changed - изменилось ли что-нибудь.
     */
    const QStringList &groups() const { return m_userGroups; }
    bool addGroup(const QString &name);
    bool renameGroup(const QString &from, const QString &to, bool *changed = nullptr);

    /* Убирает группу; её лучи остаются вне групп (withTraces - убираются вместе с ней). false - группы нет. */
    bool removeGroup(const QString &name, bool withTraces = false);

    /* Ставит группу на место index в списке групп. false - группы нет или она уже там. */
    bool moveGroup(const QString &name, int index);

    /* Группа луча; пусто - луч вне групп. */
    QString traceGroup(int row) const;

    /*
     * Лучи с путями paths уходят в группу group (пусто - вон из групп) и встают в её конец,
     * в прежнем порядке между собой. Группа, которой ещё нет, заводится в конце списка.
     */
    void setGroupOfPaths(const QStringList &paths, const QString &group);

    /* Группы для рабочего пространства. setGroupConfigs заменяет список; лучи исчезнувших групп выходят из групп. */
    QVector<GroupConfig> groupConfigs() const;
    void setGroupConfigs(const QVector<GroupConfig> &groups);

    /* Свёрнута ли группа: своя - по имени, при группировке по устройствам - по устройству. */
    bool groupCollapsed(const QString &group) const { return m_collapsed.contains(group); }

    /* Сворачивает или разворачивает группу; текущий луч, ушедший в свёрнутую группу, перестаёт быть текущим. */
    bool setGroupCollapsed(const QString &group, bool collapsed);

    static QString deviceOf(const QString &path);

    /* По чему луч попадает под заголовок: устройство при группировке по устройствам, иначе своя группа. */
    QString groupKey(const Trace &trace) const;

    /* Свои группы показываются: группировка по устройствам выключена и хоть одна группа есть. */
    bool userGroupsShown() const { return !m_grouped && !m_userGroups.isEmpty(); }

    /* Строки списка сверху вниз; пересчитываются после invalidateRows(). */
    const QVector<RowItem> &rowItems() const;
    void invalidateRows() { m_itemsDirty = true; }

    /* Имена заголовков по порядку (RowItem::group - номер здесь): устройства или свои группы. */
    const QStringList &headerNames() const;

    /* Стоит ли луч в списке (не в свёрнутой группе). */
    bool rowShown(int row) const;

    /* Верх строки луча от начала списка; -1, если луча в списке нет. */
    int contentTop(int row) const;

    /* Высота всего списка. */
    int contentHeight() const;

    /* Луч и заголовок в точке y от начала списка; -1 - там другое или ничего. */
    int traceAt(int y) const;
    int headerAt(int y) const;

    /* Номер в rowItems() строки заголовка с этим именем или -1. */
    int headerItem(const QString &name) const;

    /* Имена без устройства: см. описание выше. */
    bool shortNames() const;

    /* Имя луча так, как оно пишется в колонке имён. */
    QString displayName(const Trace &trace) const;

    /*
     * Перестановка мышью: лучи, среди которых встаёт взятый dragged, сверху вниз, как на экране.
     * При группировке по устройствам - только из группы взятого луча.
     */
    QVector<int> dragCandidates(int dragged) const;

    /*
     * Луч с места from среди строк places (сверху вниз) переезжает на место to, посчитанное
     * при луче на старом месте. Переставляются только лучи на местах places, остальные стоят.
     * Текущим становится переставленный луч. false - место не изменилось.
     */
    bool moveAmong(const QVector<int> &places, int from, int to);

    /*
     * Бросок лучей rows (по возрастанию) при своих группах: на заголовок группы header
     * (номер в groups()) - в эту группу; рядом с лучом ref, перед ним или после (after), -
     * в его группу; ниже всего списка (ungroup) - вон из групп. Между собой лучи остаются
     * в прежнем порядке. Текущим становится pressed. false - бросать некуда, список не тронут.
     */
    bool dropRows(const QVector<int> &rows, int pressed, int header, int ref, bool after, bool ungroup);

private:
    /* Ставит лучи в порядок экрана: вне групп, затем по группам; внутри порядок прежний. Текущий едет с лучом. */
    void normalize();

    int findSignal(const QString &path) const;

    const Registry *m_registry;
    QVector<Trace> m_traces;
    int m_nextColor = 0;

    int m_selected = -1;
    QSet<QString> m_selection; // пути выбранных лучей; m_selected выбран всегда

    bool m_grouped = false;
    QStringList m_userGroups; // свои группы в порядке показа
    QSet<QString> m_collapsed;

    mutable QVector<RowItem> m_items;
    mutable QVector<int> m_itemOfTrace; // номер строки луча в m_items или -1
    mutable QStringList m_groupNames;   // имена заголовков по порядку
    mutable bool m_itemsDirty = true;
    int m_rowHeight = kRowHeight;
    int m_analogRowHeight = kAnalogRowHeight;
    int m_headerHeight = kHeaderHeight;
    mutable bool m_shortNames = false;
};

} // namespace um
