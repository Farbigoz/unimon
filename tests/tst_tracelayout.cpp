#include "unimon/app/tracelayout.h"

#include <QtTest>

using namespace um;

namespace {

/* Пути лучей сверху вниз. */
QStringList pathsOf(const TraceLayout &layout)
{
    return layout.paths();
}

/* Строки списка коротко: "#имя" - заголовок, иначе путь луча. */
QStringList rowsOf(const TraceLayout &layout)
{
    QStringList rows;

    for (const TraceLayout::RowItem &item : layout.rowItems()) {
        rows.append(item.trace >= 0 ? layout.trace(item.trace).path
                                    : QLatin1Char('#') + layout.headerNames()[item.group]);
    }

    return rows;
}

TraceConfig config(const QString &path, const QString &group = QString(), const int color = -1)
{
    TraceConfig c;

    c.path = path;
    c.group = group;
    c.color = color;

    return c;
}

} // namespace

class TestTraceLayout : public QObject
{
    Q_OBJECT

private slots:
    void addSkipsDuplicatesAndKeepsSelection()
    {
        TraceLayout layout;

        QVERIFY(layout.add({"A/x", "A/y", "", "A/x"}));
        QCOMPARE(pathsOf(layout), QStringList({"A/x", "A/y"}));
        QVERIFY(!layout.add({"A/y"}));

        /* Сигналов без реестра нет: лучи ждут. Цвет - следующий свободный номер. */
        QCOMPARE(layout.trace(0).signal, -1);
        QCOMPARE(layout.trace(0).color, 0);
        QCOMPARE(layout.trace(1).color, 1);

        layout.selectOnly(1);
        QVERIFY(layout.add({"A/z"}, 0));
        QCOMPARE(pathsOf(layout), QStringList({"A/z", "A/x", "A/y"}));
        QCOMPARE(layout.selected(), 2);
        QCOMPARE(layout.trace(0).color, 2);

        /* Номер за концом - в конец. */
        QVERIFY(layout.add({"A/w"}, 99));
        QCOMPARE(pathsOf(layout).last(), QString("A/w"));
        QCOMPARE(layout.indexOf("A/x"), 1);
        QCOMPARE(layout.indexOf("nope"), -1);
    }

    void removeMovesSelection()
    {
        TraceLayout layout;

        layout.add({"A/a", "A/b", "A/c"});
        layout.selectOnly(2);
        QVERIFY(layout.remove(0));
        QCOMPARE(layout.selected(), 1);
        QCOMPARE(layout.trace(1).path, QString("A/c"));

        /* Убрали сам выбранный последний - выбран тот, что теперь последний. */
        QVERIFY(layout.remove(1));
        QCOMPARE(layout.selected(), 0);
        QVERIFY(!layout.remove(5));

        QVERIFY(layout.clear());
        QVERIFY(!layout.clear());
        QCOMPARE(layout.selected(), -1);
    }

    void groupsAddRenameMoveRemove()
    {
        TraceLayout layout;

        layout.add({"A/a", "A/b", "A/c", "A/d"});

        QVERIFY(layout.addGroup("  G1 "));
        QVERIFY(!layout.addGroup("G1"));
        QVERIFY(!layout.addGroup("   "));
        QVERIFY(layout.addGroup("G2"));
        QCOMPARE(layout.groups(), QStringList({"G1", "G2"}));

        /* Лучи вне групп сверху, затем группы по порядку; внутри группы - порядок прихода. */
        layout.setGroupOfPaths({"A/a"}, "G2");
        layout.setGroupOfPaths({"A/c", "A/b"}, "G1");
        QCOMPARE(pathsOf(layout), QStringList({"A/d", "A/b", "A/c", "A/a"}));
        QCOMPARE(layout.traceGroup(3), QString("G2"));
        QCOMPARE(rowsOf(layout), QStringList({"A/d", "#G1", "A/b", "A/c", "#G2", "A/a"}));

        /* Группа, которой нет, заводится в конце списка. */
        layout.setGroupOfPaths({"A/d"}, "G3");
        QCOMPARE(layout.groups(), QStringList({"G1", "G2", "G3"}));
        QCOMPARE(pathsOf(layout), QStringList({"A/b", "A/c", "A/a", "A/d"}));

        bool changed = true;

        QVERIFY(layout.renameGroup("G1", "G1", &changed));
        QVERIFY(!changed);
        QVERIFY(!layout.renameGroup("G1", "G2", &changed));
        QVERIFY(!layout.renameGroup("nope", "X", &changed));
        QVERIFY(layout.renameGroup("G1", " First ", &changed));
        QVERIFY(changed);
        QCOMPARE(layout.groups(), QStringList({"First", "G2", "G3"}));
        QCOMPARE(layout.traceGroup(0), QString("First"));

        /* Свёрнутость едет вместе с именем. */
        QVERIFY(layout.setGroupCollapsed("First", true));
        QVERIFY(layout.renameGroup("First", "G1"));
        QVERIFY(layout.groupCollapsed("G1"));
        QVERIFY(!layout.groupCollapsed("First"));
        QVERIFY(layout.setGroupCollapsed("G1", false));

        /* Перестановка группы переставляет и её лучи. Номер за краем прижимается к краю. */
        QVERIFY(layout.moveGroup("G3", 0));
        QCOMPARE(layout.groups(), QStringList({"G3", "G1", "G2"}));
        QCOMPARE(pathsOf(layout), QStringList({"A/d", "A/b", "A/c", "A/a"}));
        QVERIFY(!layout.moveGroup("G3", -5));
        QVERIFY(layout.moveGroup("G3", 99));
        QCOMPARE(layout.groups(), QStringList({"G1", "G2", "G3"}));
        QVERIFY(!layout.moveGroup("nope", 0));

        /* Расформированная группа оставляет лучи вне групп, наверху. */
        QVERIFY(layout.removeGroup("G2"));
        QVERIFY(!layout.removeGroup("G2"));
        QCOMPARE(pathsOf(layout), QStringList({"A/a", "A/b", "A/c", "A/d"}));
        QCOMPARE(layout.traceGroup(0), QString());

        /* Вместе с лучами: выбор едет со своим лучом. */
        layout.selectOnly(3);
        QVERIFY(layout.removeGroup("G1", true));
        QCOMPARE(pathsOf(layout), QStringList({"A/a", "A/d"}));
        QCOMPARE(layout.selected(), 1);
        QCOMPARE(layout.groups(), QStringList({"G3"}));
    }

    void groupConfigsRoundTrip()
    {
        TraceLayout layout;

        layout.add({"A/a", "A/b"});
        layout.setGroupOfPaths({"A/a"}, "G1");
        layout.addGroup("Empty");
        layout.setGroupCollapsed("Empty", true);

        const QVector<GroupConfig> groups = layout.groupConfigs();

        QCOMPARE(groups.size(), 2);
        QCOMPARE(groups[0].name, QString("G1"));
        QVERIFY(!groups[0].collapsed);
        QVERIFY(groups[1].collapsed);

        /* Новый список без G1: её лучи выходят из групп. Повторные и пустые имена пропускаются. */
        GroupConfig other;
        GroupConfig blank;

        other.name = " Other ";
        other.collapsed = true;
        layout.setGroupConfigs({other, other, blank});
        QCOMPARE(layout.groups(), QStringList({"Other"}));
        QVERIFY(layout.groupCollapsed("Other"));
        QVERIFY(!layout.groupCollapsed("Empty"));
        QCOMPARE(layout.traceGroup(layout.indexOf("A/a")), QString());
    }

    void setConfigsNormalizesOrderAndColors()
    {
        TraceLayout layout;

        layout.addGroup("G1");
        layout.add({"old"});
        layout.selectOnly(0);

        /* Группы, которых нет, заводятся в порядке появления; лучи встают в порядок экрана. */
        layout.setConfigs({config("A/g2", "G2", 5), config("A/free"), config("A/g1", " G1 ", 1), config(""),
                           config("A/free", "G1")});

        QCOMPARE(layout.groups(), QStringList({"G1", "G2"}));
        QCOMPARE(pathsOf(layout), QStringList({"A/free", "A/g1", "A/g2"}));
        QCOMPARE(layout.selected(), -1);

        /* Свободные цвета - после самого большого заданного. */
        QCOMPARE(layout.trace(layout.indexOf("A/g2")).color, 5);
        QCOMPARE(layout.trace(layout.indexOf("A/g1")).color, 1);
        QCOMPARE(layout.trace(layout.indexOf("A/free")).color, 6);

        QVERIFY(layout.add({"A/new"}));
        QCOMPARE(layout.trace(layout.indexOf("A/new")).color, 7);

        /* Луч, вставленный перед лучом группы, попадает в её группу. */
        QVERIFY(layout.add({"A/into"}, layout.indexOf("A/g2")));
        QCOMPARE(layout.traceGroup(layout.indexOf("A/into")), QString("G2"));

        const QVector<TraceConfig> configs = layout.configs();

        QCOMPARE(configs.size(), layout.count());
        QCOMPARE(configs[layout.indexOf("A/g1")].group, QString("G1"));
    }

    void selection()
    {
        TraceLayout layout;

        layout.add({"A/a", "A/b", "A/c", "A/d"});

        layout.selectOnly(1);
        QCOMPARE(layout.selectedTraces(), QVector<int>({1}));
        QVERIFY(layout.isSelected(1));
        QVERIFY(!layout.isSelected(-1));
        QVERIFY(!layout.isSelected(9));

        /* Ctrl: добавляет и становится текущим; снятие текущего - текущим становится первый из оставшихся. */
        layout.toggleSelected(3);
        QCOMPARE(layout.selectedTraces(), QVector<int>({1, 3}));
        QCOMPARE(layout.selected(), 3);
        layout.toggleSelected(3);
        QCOMPARE(layout.selectedTraces(), QVector<int>({1}));
        QCOMPARE(layout.selected(), 1);

        /* Shift: от текущего до этого, текущий остаётся. */
        layout.selectRange(3);
        QCOMPARE(layout.selectedTraces(), QVector<int>({1, 2, 3}));
        QCOMPARE(layout.selected(), 1);

        /* Взятый выбранный тащит всех выбранных, невыбранный - только себя. */
        QCOMPARE(layout.dragRows(2), QVector<int>({1, 2, 3}));
        QCOMPARE(layout.dragRows(0), QVector<int>({0}));

        layout.setCurrent(2);
        QCOMPARE(layout.selected(), 2);
        QCOMPARE(layout.selectedTraces(), QVector<int>({1, 2, 3}));

        layout.selectOnly(-1);
        layout.selectAllShown();
        QCOMPARE(layout.selectedTraces(), QVector<int>({0, 1, 2, 3}));
        QCOMPARE(layout.selected(), 0);

        /* Лучи свёрнутой группы на экране не стоят и в выбранные не входят; текущий из неё снимается. */
        layout.setGroupOfPaths({"A/c", "A/d"}, "G");
        layout.selectOnly(0);
        layout.toggleSelected(layout.indexOf("A/d"));
        QCOMPARE(layout.selected(), layout.indexOf("A/d"));
        QVERIFY(layout.setGroupCollapsed("G", true));
        QVERIFY(!layout.setGroupCollapsed("G", true));
        QCOMPARE(layout.selected(), -1);
        QCOMPARE(layout.selectedTraces(), QVector<int>({0}));
        QVERIFY(!layout.rowShown(layout.indexOf("A/d")));

        layout.selectAllShown();
        QCOMPARE(layout.selectedTraces(), QVector<int>({0, 1}));
    }

    void rowItemsAndGeometry()
    {
        TraceLayout layout;

        layout.add({"A/a", "B/b", "A/c"});
        layout.addGroup("G");
        layout.addGroup("Empty");
        layout.setGroupOfPaths({"B/b"}, "G");

        /* Вне групп сверху, ниже заголовки, пустая группа тоже. */
        QCOMPARE(rowsOf(layout), QStringList({"A/a", "A/c", "#G", "B/b", "#Empty"}));
        QCOMPARE(layout.contentTop(0), 0);
        QCOMPARE(layout.contentTop(1), TraceLayout::kRowHeight);
        QCOMPARE(layout.contentTop(2), 2 * TraceLayout::kRowHeight + TraceLayout::kHeaderHeight);
        QCOMPARE(layout.contentHeight(), 3 * TraceLayout::kRowHeight + 2 * TraceLayout::kHeaderHeight);
        QCOMPARE(layout.traceAt(TraceLayout::kRowHeight + 1), 1);
        QCOMPARE(layout.traceAt(2 * TraceLayout::kRowHeight), -1);
        QCOMPARE(layout.headerAt(2 * TraceLayout::kRowHeight), 0);
        QCOMPARE(layout.headerAt(0), -1);
        QCOMPARE(layout.traceAt(layout.contentHeight()), -1);
        QCOMPARE(layout.headerItem("Empty"), 4);
        QCOMPARE(layout.headerItem("nope"), -1);

        /* Устройства разные: имена полные. */
        QVERIFY(!layout.shortNames());
        QCOMPARE(layout.displayName(layout.trace(0)), QString("A/a"));

        /* Свёрнутая группа - один заголовок. */
        layout.setGroupCollapsed("G", true);
        QCOMPARE(rowsOf(layout), QStringList({"A/a", "A/c", "#G", "#Empty"}));
        QCOMPARE(layout.contentTop(2), -1);

        /* Группировка по устройствам: свои группы не видны, но не теряются; имена без устройства. */
        QVERIFY(layout.setGrouped(true));
        QVERIFY(!layout.setGrouped(true));
        QVERIFY(!layout.userGroupsShown());
        QCOMPARE(rowsOf(layout), QStringList({"#A", "A/a", "A/c", "#B", "B/b"}));
        QVERIFY(layout.shortNames());
        QCOMPARE(layout.displayName(layout.trace(0)), QString("a"));
        QCOMPARE(layout.groupKey(layout.trace(2)), QString("B"));

        layout.setGroupCollapsed("A", true);
        QCOMPARE(rowsOf(layout), QStringList({"#A", "#B", "B/b"}));

        QVERIFY(layout.setGrouped(false));
        QVERIFY(layout.userGroupsShown());
        QCOMPARE(layout.groups(), QStringList({"G", "Empty"}));
        QCOMPARE(layout.traceGroup(2), QString("G"));
    }

    void neighbourAndSwap()
    {
        TraceLayout layout;

        layout.add({"A/a", "B/b", "A/c"});
        layout.setGrouped(true);

        /* Сосед - под тем же заголовком: при группировке по устройствам луч другого устройства пропускается. */
        QCOMPARE(layout.neighbour(0, 1), 2);
        QCOMPARE(layout.neighbour(2, -1), 0);
        QCOMPARE(layout.neighbour(1, 1), -1);

        QVERIFY(layout.swap(0, 2));
        QCOMPARE(pathsOf(layout), QStringList({"A/c", "B/b", "A/a"}));
        QCOMPARE(layout.selected(), 2);
        QVERIFY(!layout.swap(0, 3));
    }

    void moveAmongKeepsOtherPlaces()
    {
        TraceLayout layout;

        layout.add({"A/a", "B/b", "A/c", "A/d"});
        layout.setGrouped(true);

        /* Кандидаты - лучи устройства взятого луча сверху вниз, как на экране. */
        const QVector<int> places = layout.dragCandidates(0);

        QCOMPARE(places, QVector<int>({0, 2, 3}));
        QCOMPARE(layout.dragCandidates(1), QVector<int>({1}));

        /* "A/a" - в конец своих мест; луч другого устройства стоит на своём месте. */
        QVERIFY(layout.moveAmong(places, 0, 3));
        QCOMPARE(pathsOf(layout), QStringList({"A/c", "B/b", "A/d", "A/a"}));
        QCOMPARE(layout.selected(), 3);

        /* Место до или сразу после себя - перестановки нет. */
        QVERIFY(!layout.moveAmong(places, 1, 1));
        QVERIFY(!layout.moveAmong(places, 1, 2));
    }

    void dropRowsIntoGroups()
    {
        TraceLayout layout;

        layout.add({"A/a", "A/b", "A/c", "A/d"});
        layout.addGroup("G1");
        layout.addGroup("G2");

        /* На заголовок - в группу, в прежнем порядке между собой; текущий - взятый. */
        QVERIFY(layout.dropRows({0, 2}, 2, 1, -1, false, false));
        QCOMPARE(pathsOf(layout), QStringList({"A/b", "A/d", "A/a", "A/c"}));
        QCOMPARE(layout.traceGroup(2), QString("G2"));
        QCOMPARE(layout.selected(), 3);

        /* Рядом с лучом - в его группу, перед ним или после. */
        QVERIFY(layout.dropRows({0}, 0, -1, 3, true, false));
        QCOMPARE(pathsOf(layout), QStringList({"A/d", "A/a", "A/c", "A/b"}));
        QCOMPARE(layout.traceGroup(3), QString("G2"));

        QVERIFY(layout.dropRows({0}, 0, -1, 1, false, false));
        QCOMPARE(pathsOf(layout), QStringList({"A/d", "A/a", "A/c", "A/b"}));
        QCOMPARE(layout.traceGroup(0), QString("G2"));

        /* Ниже всего списка - вон из групп, наверх к лучам вне групп. */
        QVERIFY(layout.dropRows({3}, 3, -1, -1, false, true));
        QCOMPARE(pathsOf(layout), QStringList({"A/b", "A/d", "A/a", "A/c"}));
        QCOMPARE(layout.traceGroup(0), QString());

        /* Бросить на самого себя или никуда нельзя: список не тронут. */
        QVERIFY(!layout.dropRows({1}, 1, -1, 1, false, false));
        QVERIFY(!layout.dropRows({1}, 1, -1, -1, false, false));
        QVERIFY(!layout.dropRows({}, 0, 0, -1, false, false));
        QCOMPARE(pathsOf(layout), QStringList({"A/b", "A/d", "A/a", "A/c"}));
    }

    void resolveAndStyles()
    {
        TraceLayout layout;

        layout.add({"A/a", "A/b"});

        QVERIFY(layout.resolve("A/b", 7));
        QCOMPARE(layout.trace(1).signal, 7);
        QVERIFY(!layout.resolve("A/b", 8));
        QVERIFY(!layout.resolve("nope", 1));

        layout.unresolveAll();
        QCOMPARE(layout.trace(1).signal, -1);

        /* Без сигнала вид "авто" - состояния, обычная высота; кривая выше. */
        QCOMPARE(layout.effectiveStyle(layout.trace(0)), TraceStyle::State);
        QVERIFY(layout.setStyle(0, TraceStyle::Analog));
        QVERIFY(!layout.setStyle(0, TraceStyle::Analog));
        QVERIFY(!layout.setStyle(5, TraceStyle::Bit));
        QCOMPARE(layout.rowHeight(layout.trace(0)), TraceLayout::kAnalogRowHeight);
        QCOMPARE(layout.contentTop(1), TraceLayout::kAnalogRowHeight);

        /* Свои высоты строк (масштаб экрана, высота лучей): раскладка пересчитывается. */
        layout.setRowHeights(40, 100, 30);
        QCOMPARE(layout.rowHeight(layout.trace(0)), 100);
        QCOMPARE(layout.rowHeight(layout.trace(1)), 40);
        QCOMPARE(layout.contentTop(1), 100);
        QCOMPARE(layout.headerHeight(), 30);

        layout.setRowHeights(0, -5, 0);
        QCOMPARE(layout.rowHeight(layout.trace(1)), 1);
        QCOMPARE(layout.headerHeight(), 1);
    }
};

QTEST_GUILESS_MAIN(TestTraceLayout)
#include "tst_tracelayout.moc"
