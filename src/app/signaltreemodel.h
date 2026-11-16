#pragma once

/*
 * Дерево "устройство -> группа -> сигнал" с текущими значениями.
 *
 * Модель держит собственную копию структуры реестра (только номера), потому
 * что о новом объекте реестр сообщает уже после его добавления, а представлению
 * вставку нужно объявлять заранее.
 */

#include "core/registry.h"

#include <QAbstractItemModel>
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

    /* Галочка сигнала не меняет набор: модель лишь сообщает о щелчке (signalToggled). */
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;

    /* Перечитать значения: реестр о каждом отсчёте не сообщает. */
    void refreshValues();

    /* Пути сигналов, стоящих на текущем графике. Набор переживает сброс реестра. */
    void setCheckedPaths(const QSet<QString> &paths);
    const QSet<QString> &checkedPaths() const { return m_checked; }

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
    };

    struct DeviceNode {
        int id = -1;
        QVector<GroupNode> groups;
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

    QVariant deviceData(const DeviceInfo &device, int column, int role) const;
    QVariant groupData(const GroupInfo &group, int column, int role) const;
    QVariant signalData(const SignalInfo &signal, int column, int role) const;

    Registry *m_registry;
    QVector<DeviceNode> m_devices;
    QHash<int, int> m_deviceRow;           // номер устройства -> строка
    QHash<int, QPair<int, int>> m_groupRow; // номер группы -> строка устройства, строка группы
    QSet<QString> m_checked;
};

/* Отбор сигналов по подстрокам пути: все слова запроса должны встретиться в пути. */
class SignalFilterModel : public QSortFilterProxyModel
{
    Q_OBJECT

public:
    explicit SignalFilterModel(QObject *parent = nullptr);

    void setQuery(const QString &query);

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

private:
    void collectPaths(const QModelIndex &index, QStringList &out, QSet<QString> &seen) const;

    QStringList m_words;
};

} // namespace um
