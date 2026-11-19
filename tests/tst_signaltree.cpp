#include "unimon/app/signaltreemodel.h"

#include <QBrush>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QPalette>
#include <QSignalSpy>
#include <QtTest>

using namespace um;

namespace {

constexpr TimeUs kSec = 1000000;

/* Устройство 1A (группы K_OK: STATE, UP; K_AUX: X) и устройство 2B (группа G: S). */
void fill(Registry &registry)
{
    const int d1 = registry.ensureDevice(QStringLiteral("1A"), QStringLiteral("test"));
    const int g1 = registry.ensureGroup(d1, QStringLiteral("K_OK"));
    const int g2 = registry.ensureGroup(d1, QStringLiteral("K_AUX"));
    const int d2 = registry.ensureDevice(QStringLiteral("2B"), QStringLiteral("test"));
    const int g3 = registry.ensureGroup(d2, QStringLiteral("G"));

    registry.defineSignal(g1, QStringLiteral("STATE"), ValueKind::Unsigned, 8, nullptr);
    registry.defineSignal(g1, QStringLiteral("UP"), ValueKind::Bool, 1, nullptr);
    registry.defineSignal(g2, QStringLiteral("X"), ValueKind::Signed, 16, nullptr);
    registry.defineSignal(g3, QStringLiteral("S"), ValueKind::Unsigned, 8, nullptr);
}

/* Строка сигнала по пути в любой модели дерева (исходной или прокси). */
QModelIndex findSignal(const QAbstractItemModel &model, const QString &path, const QModelIndex &parent = QModelIndex())
{
    for (int row = 0; row < model.rowCount(parent); row++) {
        const QModelIndex index = model.index(row, SignalTreeModel::ColName, parent);

        if (index.data(SignalTreeModel::PathRole).toString() == path) {
            return index;
        }

        const QModelIndex found = findSignal(model, path, index);

        if (found.isValid()) {
            return found;
        }
    }

    return QModelIndex();
}

/* Строка по ключу (KeyRole): устройство - имя, группа - "устройство/группа". */
QModelIndex findKey(const QAbstractItemModel &model, const QString &key, const QModelIndex &parent = QModelIndex())
{
    for (int row = 0; row < model.rowCount(parent); row++) {
        const QModelIndex index = model.index(row, SignalTreeModel::ColName, parent);

        if (index.data(SignalTreeModel::KeyRole).toString() == key) {
            return index;
        }

        const QModelIndex found = findKey(model, key, index);

        if (found.isValid()) {
            return found;
        }
    }

    return QModelIndex();
}

int stateOf(const QAbstractItemModel &model, const QString &key)
{
    const QModelIndex index = findKey(model, key);

    return index.isValid() ? index.data(Qt::CheckStateRole).toInt() : -1;
}

/* Что испустил signalToggled: "путь:1" или "путь:0", в порядке испускания. */
QStringList toggled(const QSignalSpy &spy)
{
    QStringList out;

    for (const QList<QVariant> &args : spy) {
        out.append(args.at(0).toString() + (args.at(1).toBool() ? QStringLiteral(":1") : QStringLiteral(":0")));
    }

    return out;
}

/* Ключи узлов (не сигналов), для которых испущен dataChanged с CheckStateRole. */
QStringList changedNodes(const QSignalSpy &spy)
{
    QStringList out;

    for (const QList<QVariant> &args : spy) {
        const QModelIndex first = args.at(0).toModelIndex();

        if (first.data(SignalTreeModel::PathRole).toString().isEmpty()
            && args.at(2).value<QVector<int>>().contains(Qt::CheckStateRole)) {
            out.append(first.data(SignalTreeModel::KeyRole).toString());
        }
    }

    return out;
}

/* Устройство отправило пакет "сейчас" по часам реестра. */
void speak(Registry &registry, const QString &name)
{
    registry.device(registry.ensureDevice(name, QStringLiteral("test"))).clock.feed(registry.now(), 1 * kSec);
}

/* Цвет в центре значка связи устройства; невалидный, если значка нет. */
QColor dotColor(const QModelIndex &index)
{
    const QIcon icon = index.data(Qt::DecorationRole).value<QIcon>();

    if (icon.isNull()) {
        return QColor();
    }

    const QImage image = icon.pixmap(16, 16).toImage();

    return image.pixelColor(image.width() / 2, image.height() / 2);
}

/* Устройства (ключи), которым объявлена смена связи: dataChanged колонки имени с ролью Decoration. */
QStringList linkChanges(const QSignalSpy &spy)
{
    QStringList out;

    for (const QList<QVariant> &args : spy) {
        const QModelIndex first = args.at(0).toModelIndex();

        if (first.column() == SignalTreeModel::ColName && !first.parent().isValid()
            && args.at(2).value<QVector<int>>().contains(Qt::DecorationRole)) {
            out.append(first.data(SignalTreeModel::KeyRole).toString());
        }
    }

    return out;
}

constexpr int kUnchecked = static_cast<int>(Qt::Unchecked);
constexpr int kPartial = static_cast<int>(Qt::PartiallyChecked);
constexpr int kChecked = static_cast<int>(Qt::Checked);

} // namespace

class TestSignalTree : public QObject
{
    Q_OBJECT

private slots:
    void structureAndKeys()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        QCOMPARE(model.rowCount(), 2);

        const QModelIndex dev = model.index(0, SignalTreeModel::ColName);

        QCOMPARE(dev.data(Qt::DisplayRole).toString(), QStringLiteral("1A"));
        QCOMPARE(dev.data(SignalTreeModel::KeyRole).toString(), QStringLiteral("1A"));
        QVERIFY(dev.data(SignalTreeModel::PathRole).toString().isEmpty());
        QCOMPARE(model.rowCount(dev), 2);

        const QModelIndex group = model.index(0, SignalTreeModel::ColName, dev);

        QCOMPARE(group.data(Qt::DisplayRole).toString(), QStringLiteral("K_OK"));
        QCOMPARE(group.data(SignalTreeModel::KeyRole).toString(), QStringLiteral("1A/K_OK"));
        QVERIFY(group.data(SignalTreeModel::PathRole).toString().isEmpty());
        QCOMPARE(model.rowCount(group), 2);

        const QModelIndex sig = model.index(1, SignalTreeModel::ColName, group);

        QCOMPARE(sig.data(Qt::DisplayRole).toString(), QStringLiteral("UP"));
        QCOMPARE(sig.data(SignalTreeModel::KeyRole).toString(), QStringLiteral("1A/K_OK/UP"));
        QCOMPARE(sig.data(SignalTreeModel::PathRole).toString(), QStringLiteral("1A/K_OK/UP"));
        QCOMPARE(model.rowCount(sig), 0);
        QCOMPARE(model.parent(sig), group);
    }

    void checkStateAndFlags()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);
        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP")});

        const QModelIndex dev = model.index(0, 0);
        const QModelIndex group = model.index(0, 0, dev);
        const QModelIndex state = model.index(0, SignalTreeModel::ColName, group);
        const QModelIndex up = model.index(1, SignalTreeModel::ColName, group);

        QCOMPARE(state.data(Qt::CheckStateRole).toInt(), static_cast<int>(Qt::Unchecked));
        QCOMPARE(up.data(Qt::CheckStateRole).toInt(), static_cast<int>(Qt::Checked));
        QVERIFY(state.flags() & Qt::ItemIsUserCheckable);

        /* У устройства и группы галочка тоже есть: сводка по сигналам под ними. */
        QCOMPARE(dev.data(Qt::CheckStateRole).toInt(), kPartial);
        QCOMPARE(group.data(Qt::CheckStateRole).toInt(), kPartial);
        QVERIFY(dev.flags() & Qt::ItemIsUserCheckable);
        QVERIFY(group.flags() & Qt::ItemIsUserCheckable);

        /* Трёхсостоятельность - не флагом: он в Qt 6 переименован. */
        QVERIFY(!(group.flags() & Qt::ItemIsAutoTristate));

        for (int col = SignalTreeModel::ColValue; col < SignalTreeModel::ColCount; col++) {
            const QModelIndex other = model.index(0, col, group);
            const QModelIndex otherGroup = model.index(0, col, dev);

            QVERIFY(!otherGroup.data(Qt::CheckStateRole).isValid());
            QVERIFY(!(otherGroup.flags() & Qt::ItemIsUserCheckable));

            QVERIFY(!other.data(Qt::CheckStateRole).isValid());
            QVERIFY(!(other.flags() & Qt::ItemIsUserCheckable));
        }
    }

    void setDataEmitsToggledOnly()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        const QModelIndex state = findSignal(model, QStringLiteral("1A/K_OK/STATE"));
        QSignalSpy spy(&model, &SignalTreeModel::signalToggled);

        QVERIFY(model.setData(state, Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("1A/K_OK/STATE"));
        QCOMPARE(spy.at(0).at(1).toBool(), true);
        QVERIFY(model.checkedPaths().isEmpty());

        model.setCheckedPaths({QStringLiteral("1A/K_OK/STATE")});

        QVERIFY(model.setData(state, Qt::Unchecked, Qt::CheckStateRole));
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.at(1).at(1).toBool(), false);
        QCOMPARE(model.checkedPaths().size(), 1);

        /* Всё остальное - не галочка сигнала. */
        const QModelIndex group = state.parent();

        QVERIFY(!model.setData(state, QStringLiteral("x"), Qt::EditRole));
        QVERIFY(!model.setData(model.index(0, SignalTreeModel::ColValue, group), Qt::Checked, Qt::CheckStateRole));
        QVERIFY(!model.setData(group, Qt::Checked, Qt::EditRole));
        QCOMPARE(spy.count(), 2);
    }

    void setCheckedPathsEmitsOnlyChanged()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);
        model.setCheckedPaths({QStringLiteral("1A/K_OK/STATE"), QStringLiteral("2B/G/S")});

        QSignalSpy spy(&model, &SignalTreeModel::dataChanged);

        /* STATE остаётся, S снимается, X ставится; неизвестный путь не мешает. */
        model.setCheckedPaths({QStringLiteral("1A/K_OK/STATE"), QStringLiteral("1A/K_AUX/X"), QStringLiteral("no/such/path")});

        /* Два сигнала, их две группы и два устройства. */
        QCOMPARE(spy.count(), 6);

        QSet<QString> changed;

        for (const QList<QVariant> &args : spy) {
            const QModelIndex first = args.at(0).toModelIndex();

            if (first.data(SignalTreeModel::PathRole).toString().isEmpty()) {
                continue;
            }

            QCOMPARE(args.at(1).toModelIndex(), first);
            QCOMPARE(first.column(), static_cast<int>(SignalTreeModel::ColName));
            QVERIFY(args.at(2).value<QVector<int>>().contains(Qt::CheckStateRole));
            QCOMPARE(args.at(2).value<QVector<int>>().size(), 1);
            changed.insert(first.data(SignalTreeModel::PathRole).toString());
        }

        QCOMPARE(changed, (QSet<QString>{QStringLiteral("2B/G/S"), QStringLiteral("1A/K_AUX/X")}));

        spy.clear();
        model.setCheckedPaths({QStringLiteral("1A/K_OK/STATE"), QStringLiteral("1A/K_AUX/X"), QStringLiteral("no/such/path")});
        QCOMPARE(spy.count(), 0);
    }

    void nodeStatesFollowSignals()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        QCOMPARE(stateOf(model, QStringLiteral("1A")), kUnchecked);
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_OK")), kUnchecked);

        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP")});
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_OK")), kPartial);
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_AUX")), kUnchecked);
        QCOMPARE(stateOf(model, QStringLiteral("1A")), kPartial);
        QCOMPARE(stateOf(model, QStringLiteral("2B")), kUnchecked);

        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP"), QStringLiteral("1A/K_OK/STATE")});
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_OK")), kChecked);
        QCOMPARE(stateOf(model, QStringLiteral("1A")), kPartial);

        model.setCheckedPaths(
            {QStringLiteral("1A/K_OK/UP"), QStringLiteral("1A/K_OK/STATE"), QStringLiteral("1A/K_AUX/X")});
        QCOMPARE(stateOf(model, QStringLiteral("1A")), kChecked);
        QCOMPARE(stateOf(model, QStringLiteral("2B")), kUnchecked);

        /* Другие колонки узла галочки не имеют. */
        QVERIFY(!model.index(0, SignalTreeModel::ColValue).data(Qt::CheckStateRole).isValid());

        model.setCheckedPaths({});
        QCOMPARE(stateOf(model, QStringLiteral("1A")), kUnchecked);
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_OK")), kUnchecked);
    }

    void clickGroupTogglesAllBelow()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        QSignalSpy spy(&model, &SignalTreeModel::signalToggled);
        const QModelIndex group = findKey(model, QStringLiteral("1A/K_OK"));

        /* Ничего не отмечено: ставим всё, сверху вниз. */
        QVERIFY(model.setData(group, Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:1"), QStringLiteral("1A/K_OK/UP:1")}));

        /* Часть отмечена: добиваем недостающие, а не снимаем. */
        spy.clear();
        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP")});
        QVERIFY(model.setData(group, Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:1")}));

        /* Значение в setData не важно: представление без ItemIsTristate шлёт то Checked, то Unchecked. */
        spy.clear();
        QVERIFY(model.setData(group, Qt::Unchecked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:1")}));

        /* Все отмечены: снимаем все; соседняя группа не трогается. */
        spy.clear();
        model.setCheckedPaths(
            {QStringLiteral("1A/K_OK/UP"), QStringLiteral("1A/K_OK/STATE"), QStringLiteral("1A/K_AUX/X")});
        QVERIFY(model.setData(group, Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:0"), QStringLiteral("1A/K_OK/UP:0")}));

        /* Сам набор модель не меняет. */
        QCOMPARE(model.checkedPaths().size(), 3);
    }

    void clickDeviceTogglesAllBelow()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        QSignalSpy spy(&model, &SignalTreeModel::signalToggled);
        const QModelIndex device = findKey(model, QStringLiteral("1A"));

        QVERIFY(model.setData(device, Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:1"), QStringLiteral("1A/K_OK/UP:1"),
                                            QStringLiteral("1A/K_AUX/X:1")}));

        spy.clear();
        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP"), QStringLiteral("2B/G/S")});
        QVERIFY(model.setData(device, Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:1"), QStringLiteral("1A/K_AUX/X:1")}));

        spy.clear();
        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP"), QStringLiteral("1A/K_OK/STATE"),
                               QStringLiteral("1A/K_AUX/X"), QStringLiteral("2B/G/S")});
        QVERIFY(model.setData(device, Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:0"), QStringLiteral("1A/K_OK/UP:0"),
                                            QStringLiteral("1A/K_AUX/X:0")}));
    }

    void clickAndStatesUnderFilter()
    {
        Registry registry;
        SignalTreeModel model(&registry);
        SignalFilterModel proxy;

        proxy.setSourceModel(&model);
        fill(registry);

        /* Виден только STATE; UP и X отмечены, но под отбором их нет. */
        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP"), QStringLiteral("1A/K_AUX/X")});
        proxy.setQuery(QStringLiteral("state"));

        QCOMPARE(stateOf(proxy, QStringLiteral("1A/K_OK")), kUnchecked);
        QCOMPARE(stateOf(proxy, QStringLiteral("1A")), kUnchecked);
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_OK")), kPartial);
        QVERIFY(!findKey(proxy, QStringLiteral("1A/K_AUX")).isValid());

        QSignalSpy spy(&model, &SignalTreeModel::signalToggled);

        QVERIFY(proxy.setData(findKey(proxy, QStringLiteral("1A")), Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:1")}));

        model.setCheckedPaths(
            {QStringLiteral("1A/K_OK/UP"), QStringLiteral("1A/K_AUX/X"), QStringLiteral("1A/K_OK/STATE")});
        QCOMPARE(stateOf(proxy, QStringLiteral("1A/K_OK")), kChecked);
        QCOMPARE(stateOf(proxy, QStringLiteral("1A")), kChecked);

        /* Все видимые отмечены: снимаем только их, скрытые UP и X остаются. */
        spy.clear();
        QVERIFY(proxy.setData(findKey(proxy, QStringLiteral("1A/K_OK")), Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:0")}));

        /* Видны две из трёх отмеченных частично: узел "часть", щелчок добивает. */
        proxy.setQuery(QStringLiteral("k_ok"));
        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP")});
        QCOMPARE(stateOf(proxy, QStringLiteral("1A/K_OK")), kPartial);
        QCOMPARE(stateOf(proxy, QStringLiteral("1A")), kPartial);

        spy.clear();
        QVERIFY(proxy.setData(findKey(proxy, QStringLiteral("1A")), Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:1")}));

        /* Отбор сброшен: узел снова считает по всем сигналам и щелчок действует на всё. */
        proxy.setQuery(QString());
        QCOMPARE(stateOf(proxy, QStringLiteral("1A")), kPartial);

        spy.clear();
        QVERIFY(proxy.setData(findKey(proxy, QStringLiteral("1A")), Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(toggled(spy), (QStringList{QStringLiteral("1A/K_OK/STATE:1"), QStringLiteral("1A/K_AUX/X:1")}));
    }

    void filterChangeNotifiesNodes()
    {
        Registry registry;
        SignalTreeModel model(&registry);
        SignalFilterModel proxy;

        proxy.setSourceModel(&model);
        fill(registry);
        model.setCheckedPaths({QStringLiteral("1A/K_OK/UP")});

        QSignalSpy spy(&proxy, &QAbstractItemModel::dataChanged);

        proxy.setQuery(QStringLiteral("up"));

        const QStringList nodes = changedNodes(spy);

        QVERIFY(nodes.contains(QStringLiteral("1A")));
        QVERIFY(nodes.contains(QStringLiteral("1A/K_OK")));
        QCOMPARE(stateOf(proxy, QStringLiteral("1A/K_OK")), kChecked);
    }

    void parentsNotifiedOnSetCheckedPaths()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        QSignalSpy dataSpy(&model, &QAbstractItemModel::dataChanged);
        QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
        QSignalSpy insertSpy(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removeSpy(&model, &QAbstractItemModel::rowsRemoved);

        /* Меняется только 1A/K_OK/STATE: затронуты его группа и устройство, и только они. */
        model.setCheckedPaths({QStringLiteral("1A/K_OK/STATE")});

        QCOMPARE(changedNodes(dataSpy), (QStringList{QStringLiteral("1A/K_OK"), QStringLiteral("1A")}));

        /* Дерево не перестраивалось: раскрытие узлов в представлении сохранится. */
        QCOMPARE(resetSpy.count(), 0);
        QCOMPARE(insertSpy.count(), 0);
        QCOMPARE(removeSpy.count(), 0);

        /* Изменения в двух устройствах: устройство уведомляется один раз, после своих групп. */
        dataSpy.clear();
        model.setCheckedPaths(
            {QStringLiteral("1A/K_OK/STATE"), QStringLiteral("1A/K_AUX/X"), QStringLiteral("2B/G/S")});
        QCOMPARE(changedNodes(dataSpy), (QStringList{QStringLiteral("1A/K_AUX"), QStringLiteral("1A"),
                                                     QStringLiteral("2B/G"), QStringLiteral("2B")}));
    }

    void newSignalUpdatesNodeStates()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        const int d = registry.ensureDevice(QStringLiteral("1A"), QStringLiteral("test"));
        const int g = registry.ensureGroup(d, QStringLiteral("K_AUX"));

        /* Путь PRE в наборе уже есть, а сигнала пока нет. */
        model.setCheckedPaths({QStringLiteral("1A/K_AUX/X"), QStringLiteral("1A/K_AUX/PRE")});
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_AUX")), kChecked);

        QSignalSpy dataSpy(&model, &QAbstractItemModel::dataChanged);
        QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);

        /* Неотмеченный новичок: "все" превращается в "часть". */
        registry.defineSignal(g, QStringLiteral("NEW"), ValueKind::Unsigned, 8, nullptr);

        QCOMPARE(stateOf(model, QStringLiteral("1A/K_AUX")), kPartial);
        QCOMPARE(stateOf(model, QStringLiteral("1A")), kPartial);
        QCOMPARE(changedNodes(dataSpy), (QStringList{QStringLiteral("1A/K_AUX"), QStringLiteral("1A")}));
        QCOMPARE(resetSpy.count(), 0);

        /* Новичок с путём, уже лежащим в наборе, сразу считается отмеченным. */
        model.setCheckedPaths(
            {QStringLiteral("1A/K_AUX/X"), QStringLiteral("1A/K_AUX/PRE"), QStringLiteral("1A/K_AUX/NEW")});
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_AUX")), kChecked);

        registry.defineSignal(g, QStringLiteral("PRE"), ValueKind::Unsigned, 8, nullptr);
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_AUX")), kChecked);
        QCOMPARE(stateOf(model, QStringLiteral("1A")), kPartial);

        const int late = registry.ensureGroup(d, QStringLiteral("K_LATE"));

        model.setCheckedPaths({QStringLiteral("1A/K_LATE/Z")});
        registry.defineSignal(late, QStringLiteral("Z"), ValueKind::Bool, 1, nullptr);
        QCOMPARE(stateOf(model, QStringLiteral("1A/K_LATE")), kChecked);
        QCOMPARE(stateOf(model, QStringLiteral("1A")), kPartial);
    }

    void resetClearsAndRebuilds()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);
        model.setCheckedPaths({QStringLiteral("1A/K_OK/STATE")});

        QSignalSpy aboutSpy(&model, &QAbstractItemModel::modelAboutToBeReset);
        QSignalSpy doneSpy(&model, &QAbstractItemModel::modelReset);

        registry.reset();

        QCOMPARE(aboutSpy.count(), 1);
        QCOMPARE(doneSpy.count(), 1);
        QCOMPARE(model.rowCount(), 0);

        fill(registry);

        QCOMPARE(model.rowCount(), 2);

        const QModelIndex state = findSignal(model, QStringLiteral("1A/K_OK/STATE"));

        QVERIFY(state.isValid());
        QCOMPARE(state.data(Qt::CheckStateRole).toInt(), static_cast<int>(Qt::Checked));
        QCOMPARE(findSignal(model, QStringLiteral("1A/K_OK/UP")).data(Qt::CheckStateRole).toInt(),
                 static_cast<int>(Qt::Unchecked));
    }

    void filterProxyChecksAndReset()
    {
        Registry registry;
        SignalTreeModel model(&registry);
        SignalFilterModel proxy;

        proxy.setSourceModel(&model);
        fill(registry);
        proxy.setQuery(QStringLiteral("k_ok state"));

        QModelIndex state = findSignal(proxy, QStringLiteral("1A/K_OK/STATE"));

        QVERIFY(state.isValid());
        QVERIFY(!findSignal(proxy, QStringLiteral("2B/G/S")).isValid());
        QCOMPARE(state.data(Qt::CheckStateRole).toInt(), static_cast<int>(Qt::Unchecked));

        model.setCheckedPaths({QStringLiteral("1A/K_OK/STATE")});
        QCOMPARE(state.data(Qt::CheckStateRole).toInt(), static_cast<int>(Qt::Checked));

        QSignalSpy spy(&model, &SignalTreeModel::signalToggled);

        QVERIFY(proxy.setData(state, Qt::Unchecked, Qt::CheckStateRole));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("1A/K_OK/STATE"));
        QCOMPARE(spy.at(0).at(1).toBool(), false);

        registry.reset();
        QCOMPARE(proxy.rowCount(), 0);

        fill(registry);

        state = findSignal(proxy, QStringLiteral("1A/K_OK/STATE"));
        QVERIFY(state.isValid());
        QVERIFY(!findSignal(proxy, QStringLiteral("2B/G/S")).isValid());
        QVERIFY(!findSignal(proxy, QStringLiteral("1A/K_OK/UP")).isValid());
        QCOMPARE(state.data(Qt::CheckStateRole).toInt(), static_cast<int>(Qt::Checked));
    }

    void typeColumnShowsKindsUnitsAndScale()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        const int dev = registry.ensureDevice(QStringLiteral("3C"), QStringLiteral("test"));
        const int grp = registry.ensureGroup(dev, QStringLiteral("ENV"));
        const auto add = [&](const QString &name, const ValueKind kind, const int bits, const QString &unit,
                             const double scale = 1.0, const double offset = 0.0) {
            SignalDesc desc;

            desc.kind = kind;
            desc.bitWidth = bits;
            desc.unit = unit;
            desc.scale = scale;
            desc.offset = offset;
            registry.defineSignal(grp, name, desc);
        };

        add(QStringLiteral("T32"), ValueKind::Float, 32, QStringLiteral("C"));
        add(QStringLiteral("T64"), ValueKind::Float, 64, QString());
        add(QStringLiteral("MSG"), ValueKind::Text, 0, QString());
        add(QStringLiteral("V"), ValueKind::Unsigned, 16, QStringLiteral("V"), 0.001);
        add(QStringLiteral("I"), ValueKind::Signed, 16, QStringLiteral("mV"), 2.0, -5.0);
        add(QStringLiteral("PLAIN"), ValueKind::Signed, 8, QString());

        const auto cell = [&](const QString &name, const int column, const int role = Qt::DisplayRole) {
            const QModelIndex index = findSignal(model, QStringLiteral("3C/ENV/") + name);

            return model.index(index.row(), column, index.parent()).data(role).toString();
        };

        QCOMPARE(cell(QStringLiteral("T32"), SignalTreeModel::ColType), QStringLiteral("f32 C"));
        QCOMPARE(cell(QStringLiteral("T64"), SignalTreeModel::ColType), QStringLiteral("f64"));
        QCOMPARE(cell(QStringLiteral("MSG"), SignalTreeModel::ColType), QStringLiteral("text"));
        QCOMPARE(cell(QStringLiteral("V"), SignalTreeModel::ColType), QStringLiteral("u16 V"));
        QCOMPARE(cell(QStringLiteral("I"), SignalTreeModel::ColType), QStringLiteral("i16 mV"));
        QCOMPARE(cell(QStringLiteral("PLAIN"), SignalTreeModel::ColType), QStringLiteral("i8"));

        /* Подсказка: путь, а у пересчитываемых сигналов ещё и формула. */
        QCOMPARE(cell(QStringLiteral("PLAIN"), SignalTreeModel::ColName, Qt::ToolTipRole),
                 QStringLiteral("3C/ENV/PLAIN"));
        QCOMPARE(cell(QStringLiteral("T32"), SignalTreeModel::ColName, Qt::ToolTipRole), QStringLiteral("3C/ENV/T32"));

        const QString scaled = cell(QStringLiteral("V"), SignalTreeModel::ColName, Qt::ToolTipRole);

        QVERIFY2(scaled.startsWith(QStringLiteral("3C/ENV/V\n")), qPrintable(scaled));
        QVERIFY2(scaled.contains(QStringLiteral("код × 0.001")), qPrintable(scaled));
        QVERIFY2(!scaled.contains(QStringLiteral("+")), qPrintable(scaled));

        const QString shifted = cell(QStringLiteral("I"), SignalTreeModel::ColName, Qt::ToolTipRole);

        QVERIFY2(shifted.contains(QStringLiteral("код × 2 − 5")), qPrintable(shifted));
        QVERIFY2(shifted.endsWith(QStringLiteral("mV")), qPrintable(shifted));

        /* Значение: единица и масштаб применяются через реестр. */
        const int id = registry.findSignal(QStringLiteral("3C/ENV/V"));

        registry.signal(id).series.append(1 * kSec, 0, 3300, 0);
        QCOMPARE(cell(QStringLiteral("V"), SignalTreeModel::ColValue), QStringLiteral("3.3 V"));
    }

    void ageCountsFromCaptureClock()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        fill(registry);

        const int id = registry.findSignal(QStringLiteral("1A/K_OK/STATE"));

        registry.signal(id).series.append(1 * kSec, 0, 5, 0);
        registry.stopClock(3 * kSec);

        const QModelIndex state = findSignal(model, QStringLiteral("1A/K_OK/STATE"));
        const QModelIndex age = model.index(state.row(), SignalTreeModel::ColAge, state.parent());

        QCOMPARE(age.data(Qt::DisplayRole).toString(), QStringLiteral("2.0 с"));
    }

    void silentDeviceIsMarkedAndRecovers()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        /* Захват идёт уже 10 с: устройство, не подавшее голоса, молчит все 10. */
        registry.startClock(monoNowUs() - 10 * kSec);
        fill(registry);
        speak(registry, QStringLiteral("1A"));

        const QModelIndex live = findKey(model, QStringLiteral("1A"));
        const QModelIndex silent = findKey(model, QStringLiteral("2B"));

        QVERIFY(dotColor(live).green() > dotColor(live).red());
        QVERIFY(dotColor(silent).red() > dotColor(silent).green());
        QVERIFY(!live.data(Qt::ForegroundRole).isValid());
        QCOMPARE(silent.data(Qt::ForegroundRole).value<QBrush>(),
                 QBrush(QGuiApplication::palette().color(QPalette::Disabled, QPalette::Text)));
        QVERIFY(!live.data(Qt::ToolTipRole).toString().contains(QStringLiteral("нет данных")));
        QVERIFY2(silent.data(Qt::ToolTipRole).toString().startsWith(QStringLiteral("нет данных 10 с")),
                 qPrintable(silent.data(Qt::ToolTipRole).toString()));

        /* Значок - только в колонке имени устройства; приглушён весь ряд, а у группы отметки нет. */
        QVERIFY(!model.index(silent.row(), SignalTreeModel::ColValue).data(Qt::DecorationRole).isValid());
        QVERIFY(model.index(silent.row(), SignalTreeModel::ColAge).data(Qt::ForegroundRole).isValid());
        QVERIFY(!findKey(model, QStringLiteral("2B/G")).data(Qt::DecorationRole).isValid());
        QVERIFY(!findSignal(model, QStringLiteral("2B/G/S")).data(Qt::DecorationRole).isValid());

        /* Устройства вставлялись молчащими, а 1A потом заговорило: первый тик объявляет это. */
        QSignalSpy spy(&model, &QAbstractItemModel::dataChanged);

        model.refreshValues();
        QCOMPARE(linkChanges(spy), (QStringList{QStringLiteral("1A")}));

        /* Дальше без смен состояния - ни одного объявления. */
        spy.clear();
        model.refreshValues();
        model.refreshValues();
        QCOMPARE(linkChanges(spy), QStringList());

        /* 2B заговорило: объявлено только оно. */
        speak(registry, QStringLiteral("2B"));
        model.refreshValues();
        QCOMPARE(linkChanges(spy), (QStringList{QStringLiteral("2B")}));
        QVERIFY(dotColor(silent).green() > dotColor(silent).red());
        QVERIFY(!silent.data(Qt::ForegroundRole).isValid());

        /* Захват "постарел" на 10 с: 1A молчит уже 10 с, 2B только что говорило. */
        spy.clear();
        registry.startClock(monoNowUs() - 20 * kSec);
        speak(registry, QStringLiteral("2B"));
        model.refreshValues();
        QCOMPARE(linkChanges(spy), (QStringList{QStringLiteral("1A")}));
        QVERIFY(dotColor(live).red() > dotColor(live).green());

        /* 1A снова заговорило. */
        spy.clear();
        speak(registry, QStringLiteral("1A"));
        model.refreshValues();
        QCOMPARE(linkChanges(spy), (QStringList{QStringLiteral("1A")}));
        QVERIFY(dotColor(live).green() > dotColor(live).red());

        /* Роли в объявлении - ровно те, что поменялись. */
        const QVector<int> roles = spy.first().at(2).value<QVector<int>>();

        QCOMPARE(roles.size(), 3);
        QVERIFY(roles.contains(Qt::DecorationRole) && roles.contains(Qt::ForegroundRole)
                && roles.contains(Qt::ToolTipRole));
    }

    void stoppedClockHasNoSilentMarks()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        registry.startClock(monoNowUs() - 40 * kSec);
        fill(registry);
        model.refreshValues();

        const QModelIndex a = findKey(model, QStringLiteral("1A"));
        const QModelIndex b = findKey(model, QStringLiteral("2B"));

        QVERIFY(dotColor(a).red() > dotColor(a).green());

        /* Остановка захвата: устройства замолчали "навсегда", но это уже не отметка. */
        QSignalSpy spy(&model, &QAbstractItemModel::dataChanged);

        registry.stopClock(60 * kSec);
        model.refreshValues();
        QCOMPARE(linkChanges(spy), (QStringList{QStringLiteral("1A"), QStringLiteral("2B")}));

        for (const QModelIndex &index : {a, b}) {
            QVERIFY(dotColor(index).isValid());
            QCOMPARE(dotColor(index), dotColor(a));
            QVERIFY(!index.data(Qt::ForegroundRole).isValid());
            QVERIFY(!index.data(Qt::ToolTipRole).toString().contains(QStringLiteral("нет данных")));
        }

        /* Нейтральный значок не зелёный и не красный. */
        QVERIFY(qAbs(dotColor(a).red() - dotColor(a).green()) < 40);

        spy.clear();
        model.refreshValues();
        QCOMPARE(linkChanges(spy), QStringList());

        /* Захват пошёл снова и давно: оба молчат. */
        registry.startClock(monoNowUs() - 60 * kSec);
        model.refreshValues();
        QCOMPARE(linkChanges(spy), (QStringList{QStringLiteral("1A"), QStringLiteral("2B")}));
        QVERIFY(dotColor(a).red() > dotColor(a).green());
    }

    void deviceAddedWhileStoppedIsNeutral()
    {
        Registry registry;
        SignalTreeModel model(&registry);

        /* Часы не запущены (открытый файл): отметки "молчит" нет, а тик ничего не объявляет. */
        fill(registry);

        QSignalSpy spy(&model, &QAbstractItemModel::dataChanged);

        model.refreshValues();
        QCOMPARE(linkChanges(spy), QStringList());
        QVERIFY(!findKey(model, QStringLiteral("1A")).data(Qt::ForegroundRole).isValid());
        QVERIFY(dotColor(findKey(model, QStringLiteral("1A"))).isValid());
    }

    void nameSortOrdersEveryLevel()
    {
        Registry registry;
        SignalTreeModel model(&registry);
        SignalFilterModel filter;

        filter.setSourceModel(&model);

        /* Порядок схемы нарочно не алфавитный; числа в именах и разный регистр. */
        const int dz = registry.ensureDevice(QStringLiteral("z"), QStringLiteral("test"));
        const int da = registry.ensureDevice(QStringLiteral("A"), QStringLiteral("test"));
        const int g2 = registry.ensureGroup(dz, QStringLiteral("K_2"));
        const int g10 = registry.ensureGroup(dz, QStringLiteral("K_10"));
        const int ga = registry.ensureGroup(da, QStringLiteral("G"));

        registry.defineSignal(g2, QStringLiteral("ADC_10"), ValueKind::Unsigned, 8, nullptr);
        registry.defineSignal(g2, QStringLiteral("adc_2"), ValueKind::Unsigned, 8, nullptr);
        registry.defineSignal(g2, QStringLiteral("Adc_1"), ValueKind::Unsigned, 8, nullptr);
        registry.defineSignal(g10, QStringLiteral("X"), ValueKind::Unsigned, 8, nullptr);
        registry.defineSignal(ga, QStringLiteral("Y"), ValueKind::Unsigned, 8, nullptr);

        const auto names = [&filter](const QModelIndex &parent) {
            QStringList out;

            for (int row = 0; row < filter.rowCount(parent); row++) {
                out.append(filter.index(row, SignalTreeModel::ColName, parent).data().toString());
            }

            return out;
        };

        const auto node = [&filter](const QString &key) { return findKey(filter, key); };

        /* По умолчанию - как в схеме. */
        QCOMPARE(filter.nameSort(), NameSort::Schema);
        QCOMPARE(names(QModelIndex()), (QStringList{QStringLiteral("z"), QStringLiteral("A")}));
        QCOMPARE(names(node(QStringLiteral("z/K_2"))),
                 (QStringList{QStringLiteral("ADC_10"), QStringLiteral("adc_2"), QStringLiteral("Adc_1")}));

        /* По имени на каждом уровне: без учёта регистра, числа по значению. */
        filter.setNameSort(NameSort::Ascending);
        QCOMPARE(names(QModelIndex()), (QStringList{QStringLiteral("A"), QStringLiteral("z")}));
        QCOMPARE(names(node(QStringLiteral("z"))), (QStringList{QStringLiteral("K_2"), QStringLiteral("K_10")}));
        QCOMPARE(names(node(QStringLiteral("z/K_2"))),
                 (QStringList{QStringLiteral("Adc_1"), QStringLiteral("adc_2"), QStringLiteral("ADC_10")}));

        /* Сигналы для графика идут в порядке дерева. */
        QCOMPARE(filter.signalPaths({node(QStringLiteral("z/K_2"))}),
                 (QStringList{QStringLiteral("z/K_2/Adc_1"), QStringLiteral("z/K_2/adc_2"),
                              QStringLiteral("z/K_2/ADC_10")}));

        /* Новый сигнал встаёт на своё место сразу. */
        registry.defineSignal(g2, QStringLiteral("adc_3"), ValueKind::Unsigned, 8, nullptr);
        QCOMPARE(names(node(QStringLiteral("z/K_2"))),
                 (QStringList{QStringLiteral("Adc_1"), QStringLiteral("adc_2"), QStringLiteral("adc_3"),
                              QStringLiteral("ADC_10")}));

        filter.setNameSort(NameSort::Descending);
        QCOMPARE(names(QModelIndex()), (QStringList{QStringLiteral("z"), QStringLiteral("A")}));
        QCOMPARE(names(node(QStringLiteral("z/K_2"))),
                 (QStringList{QStringLiteral("ADC_10"), QStringLiteral("adc_3"), QStringLiteral("adc_2"),
                              QStringLiteral("Adc_1")}));

        /* Отбор и сортировка вместе. */
        filter.setQuery(QStringLiteral("adc"));
        QCOMPARE(names(QModelIndex()), QStringList{QStringLiteral("z")});
        QCOMPARE(names(node(QStringLiteral("z"))), QStringList{QStringLiteral("K_2")});
        filter.setQuery(QString());

        /* Обратно к схеме. */
        filter.setNameSort(NameSort::Schema);
        QCOMPARE(names(QModelIndex()), (QStringList{QStringLiteral("z"), QStringLiteral("A")}));
        QCOMPARE(names(node(QStringLiteral("z/K_2"))),
                 (QStringList{QStringLiteral("ADC_10"), QStringLiteral("adc_2"), QStringLiteral("Adc_1"),
                              QStringLiteral("adc_3")}));
    }

    void nameSortKeepsSchemaOrderForEqualNames()
    {
        Registry registry;
        SignalTreeModel model(&registry);
        SignalFilterModel filter;

        filter.setSourceModel(&model);

        /* Имена, равные без учёта регистра, стоят порядком схемы при любом направлении. */
        const int d = registry.ensureDevice(QStringLiteral("D"), QStringLiteral("test"));
        const int g = registry.ensureGroup(d, QStringLiteral("G"));
        const int s1 = registry.defineSignal(g, QStringLiteral("b"), ValueKind::Unsigned, 8, nullptr);
        const int s2 = registry.defineSignal(g, QStringLiteral("B"), ValueKind::Unsigned, 8, nullptr);

        for (const NameSort sort : {NameSort::Ascending, NameSort::Descending}) {
            filter.setNameSort(sort);

            const QModelIndex group = findKey(filter, QStringLiteral("D/G"));

            QCOMPARE(filter.index(0, 0, group).data(SignalTreeModel::PathRole).toString(), registry.signal(s1).path);
            QCOMPARE(filter.index(1, 0, group).data(SignalTreeModel::PathRole).toString(), registry.signal(s2).path);
        }
    }
};

QTEST_MAIN(TestSignalTree)
#include "tst_signaltree.moc"
