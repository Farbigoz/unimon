#pragma once

/*
 * Дерево "устройство -> группа -> сигнал" с текущими значениями.
 *
 * Модель держит собственную копию структуры реестра (только номера), потому
 * что о новом объекте реестр сообщает уже после его добавления, а представлению
 * вставку нужно объявлять заранее.
 *
 * Галочка есть у каждого узла колонки имени. У сигнала она значит "луч стоит
 * на текущем графике"; у группы и устройства - сводка по сигналам под ними:
 * все отмечены (Checked), часть (PartiallyChecked), ни одного (Unchecked).
 * Сводка считается в data(), а не хранится как флаг ItemIsTristate: тот в Qt 6
 * переименован, а щелчок по нему всё равно решаем сами ("не все -> отметить
 * все, все -> снять все"). Чтобы data() не обходила поддерево на каждую
 * отрисовку, на каждой группе и устройстве лежит счётчик отмеченных сигналов.
 *
 * Устройство, от которого при идущем захвате дольше 3 с ничего не приходило
 * (тот же порог, по которому график считает устройство замолчавшим), помечено:
 * красноватый кружок в колонке имени вместо зелёного, текст строки приглушён
 * (цвет Disabled из текущей палитры, поэтому годится и тёмной теме), в подсказке
 * "нет данных N с". Пока часы реестра стоят (захват остановлен, открыт файл),
 * "молчит" не бывает: у всех устройств нейтральный серый кружок. Группа не
 * помечается: реестр не хранит время её последней записи, а выводить его из
 * сигналов на каждом тике было бы обходом всего дерева. Смену состояния
 * refreshValues() объявляет отдельным dataChanged по колонке имени устройства,
 * ролями Decoration, Foreground и ToolTip; на каждом тике он не испускается.
 */

#include "unimon/app/workspace.h"
#include "unimon/core/registry.h"

#include <QAbstractItemModel>
#include <QCollator>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QStringList>

namespace um {

class SignalTreeModel : public QAbstractItemModel
{
    Q_OBJECT

public:
    enum Column {
        ColName,
        ColValue,
        ColType,
        ColStored,
        ColAge,
        ColCount,
    };

    enum Role {
        PathRole = Qt::UserRole, // полный путь сигнала; у устройств и групп пусто
        KeyRole,                 // устройство - имя, группа - путь группы, сигнал - путь сигнала
    };

    explicit SignalTreeModel(Registry *registry, QObject *parent = nullptr);

    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;

    /*
     * Галочка не меняет набор: модель лишь сообщает о щелчке (signalToggled).
     * Щелчок по группе или устройству - то же по каждому сигналу под ними, у
     * которого состояние действительно меняется, сверху вниз.
     */
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;

    /* Перечитать значения: реестр о каждом отсчёте не сообщает. */
    void refreshValues();

    /* Пути сигналов, стоящих на текущем графике. Набор переживает сброс реестра. */
    void setCheckedPaths(const QSet<QString> &paths);
    const QSet<QString> &checkedPaths() const { return m_checked; }

    /*
     * Щелчок по узлу, у которого видна лишь часть сигналов (см. SignalFilterModel):
     * испустить signalToggled(path, on) для тех из paths, чьё состояние отличается.
     */
    void toggleSignals(const QStringList &paths, bool on);

signals:
    /* Пользователь щёлкнул по галочке; владелец сам ставит луч и зовёт setCheckedPaths. */
    void signalToggled(const QString &path, bool on);

private:
    enum Level {
        LevelDevice,
        LevelGroup,
        LevelSignal,
    };

    struct GroupNode {
        int id = -1;
        QVector<int> signalIds;
        int checked = 0; // сколько из signalIds сейчас отмечено
    };

    /* Связь с устройством: Idle - часы стоят (запись или остановленный захват), метки нет. */
    enum class Link {
        Idle,
        Live,
        Silent,
    };

    struct DeviceNode {
        int id = -1;
        Link link = Link::Idle; // последнее объявленное состояние: dataChanged - только при его смене
        QVector<GroupNode> groups;
        int signalCount = 0; // сигналов во всех группах
        int checked = 0;     // из них отмечено
    };

    struct Position {
        Level level = LevelDevice;
        int device = 0; // строки, не номера реестра
        int group = 0;
        int signal = 0;
    };

    static quintptr pack(Level level, int deviceRow, int groupRow);
    Position position(const QModelIndex &index) const;

    void onDeviceAdded(int id);
    void onGroupAdded(int id);
    void onSignalAdded(int id);
    void onSignalChanged(int id);
    void onAboutToReset();

    static Qt::CheckState summary(int checked, int total);
    void emitCheckChanged(const QModelIndex &index);

    /* Чистая функция времени: data() считает её на лету, а m_devices[].link нужен лишь чтобы заметить смену. */
    Link linkOf(const DeviceInfo &device) const;

    QVariant deviceData(const DeviceInfo &device, int column, int role) const;
    QVariant groupData(const GroupInfo &group, int column, int role) const;
    QVariant signalData(const SignalInfo &signal, int column, int role) const;

    Registry *m_registry;
    QVector<DeviceNode> m_devices;
    QHash<int, int> m_deviceRow;           // номер устройства -> строка
    QHash<int, QPair<int, int>> m_groupRow; // номер группы -> строка устройства, строка группы
    QSet<QString> m_checked;
};

/*
 * Отбор сигналов по подстрокам пути: все слова запроса должны встретиться в пути.
 * Здесь же порядок строк: как в схеме или по имени на каждом уровне дерева
 * (устройства, группы внутри устройства, поля внутри группы). Имена сравниваются
 * без учёта регистра и с числами по значению: ADC_2 стоит раньше ADC_10.
 */
class SignalFilterModel : public QSortFilterProxyModel
{
    Q_OBJECT

public:
    explicit SignalFilterModel(QObject *parent = nullptr);

    void setQuery(const QString &query);

    NameSort nameSort() const { return m_nameSort; }
    void setNameSort(NameSort sort);

    /*
     * При активном отборе галочка группы и устройства считается по видимым под
     * ними сигналам, и щелчок действует только на них; без отбора - как в модели.
     */
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;

    /*
     * Пути сигналов для строк дерева: устройство и группа раскрываются в свои
     * сигналы, причём только в те, что проходят текущий отбор. Порядок - как в
     * дереве, без повторов.
     */
    QStringList signalPaths(const QModelIndexList &indexes) const;

    /* Перетаскивание на график: пути сигналов, см. WaveformView::signalMimeType(). */
    QStringList mimeTypes() const override;
    QMimeData *mimeData(const QModelIndexList &indexes) const override;

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    void collectPaths(const QModelIndex &index, QStringList &out, QSet<QString> &seen) const;
    void countVisible(const QModelIndex &parent, int &total, int &checked) const;
    void notifyNodeStates(const QModelIndex &parent);

    QStringList m_words;
    NameSort m_nameSort = NameSort::Schema;
    QCollator m_collator;
};

} // namespace um
