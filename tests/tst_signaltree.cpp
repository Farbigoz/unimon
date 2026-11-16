#include "app/signaltreemodel.h"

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

        QVERIFY(!dev.data(Qt::CheckStateRole).isValid());
        QVERIFY(!group.data(Qt::CheckStateRole).isValid());
        QVERIFY(!(dev.flags() & Qt::ItemIsUserCheckable));
        QVERIFY(!(group.flags() & Qt::ItemIsUserCheckable));

        for (int col = SignalTreeModel::ColValue; col < SignalTreeModel::ColCount; col++) {
            const QModelIndex other = model.index(0, col, group);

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
        QVERIFY(!model.setData(group, Qt::Checked, Qt::CheckStateRole));
        QVERIFY(!model.setData(model.index(0, 0), Qt::Checked, Qt::CheckStateRole));
        QVERIFY(!model.setData(model.index(0, SignalTreeModel::ColValue, group), Qt::Checked, Qt::CheckStateRole));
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

        QCOMPARE(spy.count(), 2);

        QSet<QString> changed;

        for (const QList<QVariant> &args : spy) {
            const QModelIndex first = args.at(0).toModelIndex();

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
};

QTEST_MAIN(TestSignalTree)
#include "tst_signaltree.moc"
