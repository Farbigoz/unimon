#include "unimon/app/signaltreemodel.h"

#include "unimon/app/waveformview.h"

#include <QBrush>
#include <QColor>
#include <QGuiApplication>
#include <QIcon>
#include <QMimeData>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QScreen>
#include <QSet>

#include <algorithm>

namespace um {

namespace {

constexpr int kRowBits = 15;
constexpr quintptr kRowMask = (quintptr(1) << kRowBits) - 1;

/* Сколько устройство может молчать, прежде чем его значения считаются устаревшими. */
constexpr TimeUs kStaleUs = 3000000;

QString formatAge(const TimeUs ageUs)
{
    const double seconds = static_cast<double>(ageUs) / 1e6;

    if (seconds < 10.0) {
        return QStringLiteral("%1 с").arg(seconds, 0, 'f', 1);
    }

    if (seconds < 3600.0) {
        return QStringLiteral("%1 с").arg(static_cast<qint64>(seconds));
    }

    return QStringLiteral("%1 ч").arg(seconds / 3600.0, 0, 'f', 1);
}

QString typeName(const SignalInfo &s)
{
    QString name;

    switch (s.kind) {
    case ValueKind::Bool:
        name = QStringLiteral("бит");
        break;
    case ValueKind::Enum:
        name = QStringLiteral("enum");
        break;
    case ValueKind::Text:
        name = QStringLiteral("text");
        break;
    case ValueKind::Float:
        name = s.bitWidth > 0 ? QStringLiteral("f%1").arg(s.bitWidth) : QStringLiteral("float");
        break;
    case ValueKind::Signed:
        name = QStringLiteral("i%1").arg(s.bitWidth);
        break;
    case ValueKind::Unsigned:
        name = QStringLiteral("u%1").arg(s.bitWidth);
        break;
    }

    /* Единица измерения - рядом с типом: значение в соседней колонке и так уже подписано ею. */
    return s.unit.isEmpty() ? name : name + QLatin1Char(' ') + s.unit;
}

/* Подсказка сигнала: путь и, если код пересчитывается, формула пересчёта. */
QString signalToolTip(const SignalInfo &s)
{
    if (!s.scaled()) {
        return s.path;
    }

    QString formula = QStringLiteral("значение = код");

    if (s.scale != 1.0) {
        formula += QStringLiteral(" × %1").arg(s.scale, 0, 'g', 9);
    }

    if (s.offset != 0.0) {
        formula += s.offset < 0.0 ? QStringLiteral(" − %1").arg(-s.offset, 0, 'g', 9)
                                  : QStringLiteral(" + %1").arg(s.offset, 0, 'g', 9);
    }

    if (!s.unit.isEmpty()) {
        formula += QLatin1Char(' ') + s.unit;
    }

    return s.path + QLatin1Char('\n') + formula;
}

QVariant staleBrush()
{
    return QBrush(QGuiApplication::palette().color(QPalette::Disabled, QPalette::Text));
}

/*
 * Кружок связи. Рисуется кодом: файлы значков не нужны, а размер пикселей берётся
 * по масштабу экрана, иначе на HiDPI кружок мылится. Нейтральный цвет - из палитры
 * в момент запроса, чтобы он не терялся на тёмной теме и менялся вместе с ней.
 */
QIcon linkIcon(const QColor &color)
{
    constexpr int kLogical = 16;
    constexpr qreal kDiameter = 10.0;
    const QScreen *screen = QGuiApplication::primaryScreen();
    const qreal ratio = screen ? screen->devicePixelRatio() : 1.0;
    QPixmap pixmap(QSize(kLogical, kLogical) * ratio);

    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);

    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(QRectF((kLogical - kDiameter) / 2.0, (kLogical - kDiameter) / 2.0, kDiameter, kDiameter));
    painter.end();

    return QIcon(pixmap);
}

} // namespace

SignalTreeModel::SignalTreeModel(Registry *registry, QObject *parent)
    : QAbstractItemModel(parent), m_registry(registry)
{
    connect(registry, &Registry::deviceAdded, this, &SignalTreeModel::onDeviceAdded);
    connect(registry, &Registry::groupAdded, this, &SignalTreeModel::onGroupAdded);
    connect(registry, &Registry::signalAdded, this, &SignalTreeModel::onSignalAdded);
    connect(registry, &Registry::signalChanged, this, &SignalTreeModel::onSignalChanged);
    connect(registry, &Registry::aboutToReset, this, &SignalTreeModel::onAboutToReset);
    connect(registry, &Registry::resetDone, this, [this]() { endResetModel(); });
}

void SignalTreeModel::onAboutToReset()
{
    beginResetModel();

    /* Старые номера после сброса недействительны: к реестру по ним больше не ходим. */
    m_devices.clear();
    m_deviceRow.clear();
    m_groupRow.clear();
}

quintptr SignalTreeModel::pack(const Level level, const int deviceRow, const int groupRow)
{
    return quintptr(level) | (quintptr(deviceRow) << 2) | (quintptr(groupRow) << (2 + kRowBits));
}

SignalTreeModel::Position SignalTreeModel::position(const QModelIndex &index) const
{
    const quintptr id = index.internalId();
    Position p;

    p.level = static_cast<Level>(id & 3);

    switch (p.level) {
    case LevelDevice:
        p.device = index.row();
        break;
    case LevelGroup:
        p.device = static_cast<int>((id >> 2) & kRowMask);
        p.group = index.row();
        break;
    case LevelSignal:
        p.device = static_cast<int>((id >> 2) & kRowMask);
        p.group = static_cast<int>((id >> (2 + kRowBits)) & kRowMask);
        p.signal = index.row();
        break;
    }

    return p;
}

QModelIndex SignalTreeModel::index(const int row, const int column, const QModelIndex &parent) const
{
    if (!hasIndex(row, column, parent)) {
        return QModelIndex();
    }

    if (!parent.isValid()) {
        return createIndex(row, column, pack(LevelDevice, 0, 0));
    }

    const Position p = position(parent);

    if (p.level == LevelDevice) {
        return createIndex(row, column, pack(LevelGroup, p.device, 0));
    }

    return createIndex(row, column, pack(LevelSignal, p.device, p.group));
}

QModelIndex SignalTreeModel::parent(const QModelIndex &child) const
{
    if (!child.isValid()) {
        return QModelIndex();
    }

    const Position p = position(child);

    switch (p.level) {
    case LevelDevice:
        break;
    case LevelGroup:
        return createIndex(p.device, 0, pack(LevelDevice, 0, 0));
    case LevelSignal:
        return createIndex(p.group, 0, pack(LevelGroup, p.device, 0));
    }

    return QModelIndex();
}

int SignalTreeModel::rowCount(const QModelIndex &parent) const
{
    if (!parent.isValid()) {
        return m_devices.size();
    }

    if (parent.column() != 0) {
        return 0;
    }

    const Position p = position(parent);

    switch (p.level) {
    case LevelDevice:
        return m_devices[p.device].groups.size();
    case LevelGroup:
        return m_devices[p.device].groups[p.group].signalIds.size();
    case LevelSignal:
        break;
    }

    return 0;
}

int SignalTreeModel::columnCount(const QModelIndex &) const
{
    return ColCount;
}

QVariant SignalTreeModel::headerData(const int section, const Qt::Orientation orientation, const int role) const
{
    if (orientation == Qt::Horizontal && role == Qt::ToolTipRole && section == ColName) {
        return QStringLiteral("Щелчок - порядок строк: по имени А→Я, Я→А, как в схеме");
    }

    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return QVariant();
    }

    switch (section) {
    case ColName:
        return QStringLiteral("Сигнал");
    case ColValue:
        return QStringLiteral("Значение");
    case ColType:
        return QStringLiteral("Тип");
    case ColStored:
        return QStringLiteral("Изменений");
    case ColAge:
        return QStringLiteral("Обновлён");
    default:
        return QVariant();
    }
}

Qt::ItemFlags SignalTreeModel::flags(const QModelIndex &index) const
{
    if (!index.isValid()) {
        return Qt::NoItemFlags;
    }

    Qt::ItemFlags result = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;

    /* Без ItemIsTristate: частичное состояние отдаёт data(), а щелчок обрабатывает setData(). */
    if (index.column() == ColName) {
        result |= Qt::ItemIsUserCheckable;
    }

    return result;
}

bool SignalTreeModel::setData(const QModelIndex &index, const QVariant &value, const int role)
{
    if (role != Qt::CheckStateRole || !index.isValid() || index.column() != ColName) {
        return false;
    }

    const Position p = position(index);
    const DeviceNode &device = m_devices[p.device];

    if (p.level == LevelSignal) {
        const int id = device.groups[p.group].signalIds[p.signal];

        emit signalToggled(m_registry->signal(id).path, value.toInt() == Qt::Checked);

        return true;
    }

    /* Значение не важно: у частично отмеченного узла представление пришлёт Checked, а нужно "все". */
    const bool whole = p.level == LevelDevice;
    const int from = whole ? 0 : p.group;
    const int to = whole ? device.groups.size() : p.group + 1;
    const bool on = whole ? device.checked != device.signalCount
                          : device.groups[p.group].checked != device.groups[p.group].signalIds.size();
    QStringList paths;

    for (int g = from; g < to; g++) {
        for (const int id : device.groups[g].signalIds) {
            paths.append(m_registry->signal(id).path);
        }
    }

    toggleSignals(paths, on);

    return true;
}

void SignalTreeModel::toggleSignals(const QStringList &paths, const bool on)
{
    /* Окно в ответ на каждый сигнал меняет набор: список строим заранее, а не по живому набору. */
    QStringList changing;

    for (const QString &path : paths) {
        if (m_checked.contains(path) != on) {
            changing.append(path);
        }
    }

    for (const QString &path : changing) {
        emit signalToggled(path, on);
    }
}

Qt::CheckState SignalTreeModel::summary(const int checked, const int total)
{
    if (checked <= 0) {
        return Qt::Unchecked;
    }

    return checked >= total ? Qt::Checked : Qt::PartiallyChecked;
}

void SignalTreeModel::emitCheckChanged(const QModelIndex &index)
{
    emit dataChanged(index, index, {Qt::CheckStateRole});
}

void SignalTreeModel::setCheckedPaths(const QSet<QString> &paths)
{
    if (paths == m_checked) {
        return;
    }

    const QSet<QString> old = m_checked;

    m_checked = paths;

    /* Сначала пересчитываем все счётчики и только потом сообщаем: слушатель увидит согласованное дерево. */
    struct Change {
        int device;
        int group;
        QVector<int> rows;
    };

    QVector<Change> changes;

    for (int d = 0; d < m_devices.size(); d++) {
        DeviceNode &device = m_devices[d];

        device.checked = 0;

        for (int g = 0; g < device.groups.size(); g++) {
            GroupNode &group = device.groups[g];
            Change change{d, g, QVector<int>()};

            group.checked = 0;

            for (int s = 0; s < group.signalIds.size(); s++) {
                const QString &path = m_registry->signal(group.signalIds[s]).path;
                const bool on = m_checked.contains(path);

                if (on) {
                    group.checked++;
                }

                if (on != old.contains(path)) {
                    change.rows.append(s);
                }
            }

            device.checked += group.checked;

            if (!change.rows.isEmpty()) {
                changes.append(change);
            }
        }
    }

    for (int i = 0; i < changes.size(); i++) {
        const Change &change = changes[i];
        const QModelIndex deviceIndex = index(change.device, 0);
        const QModelIndex groupIndex = index(change.group, 0, deviceIndex);

        for (const int s : change.rows) {
            emitCheckChanged(index(s, ColName, groupIndex));
        }

        /* Узлы сообщаем без сравнения состояния: под отбором оно зависит от видимых сигналов. */
        emitCheckChanged(groupIndex);

        if (i + 1 == changes.size() || changes[i + 1].device != change.device) {
            emitCheckChanged(deviceIndex);
        }
    }
}

QVariant SignalTreeModel::data(const QModelIndex &index, const int role) const
{
    if (!index.isValid()) {
        return QVariant();
    }

    const Position p = position(index);
    const DeviceNode &deviceNode = m_devices[p.device];

    if (role == Qt::CheckStateRole && p.level != LevelSignal) {
        if (index.column() != ColName) {
            return QVariant();
        }

        return static_cast<int>(p.level == LevelDevice
                                    ? summary(deviceNode.checked, deviceNode.signalCount)
                                    : summary(deviceNode.groups[p.group].checked,
                                              deviceNode.groups[p.group].signalIds.size()));
    }

    if (p.level == LevelDevice) {
        return deviceData(m_registry->device(deviceNode.id), index.column(), role);
    }

    const GroupNode &groupNode = deviceNode.groups[p.group];

    if (p.level == LevelGroup) {
        return groupData(m_registry->group(groupNode.id), index.column(), role);
    }

    return signalData(m_registry->signal(groupNode.signalIds[p.signal]), index.column(), role);
}

SignalTreeModel::Link SignalTreeModel::linkOf(const DeviceInfo &device) const
{
    /* Когда часы стоят, "сейчас" не движется и молчание устройства ничего не значит. */
    if (!m_registry->clockRunning()) {
        return Link::Idle;
    }

    return m_registry->now() - device.clock.lastPc() > kStaleUs ? Link::Silent : Link::Live;
}

QVariant SignalTreeModel::deviceData(const DeviceInfo &device, const int column, const int role) const
{
    const TimeUs age = m_registry->now() - device.clock.lastPc();
    const Link link = linkOf(device);

    if (role == KeyRole) {
        return device.name;
    }

    if (role == Qt::ForegroundRole && link == Link::Silent) {
        return staleBrush();
    }

    if (role == Qt::DecorationRole) {
        if (column != ColName) {
            return QVariant();
        }

        switch (link) {
        case Link::Live:
            return linkIcon(QColor(0x3c, 0xb3, 0x71));
        case Link::Silent:
            return linkIcon(QColor(0xd0, 0x5a, 0x4e));
        case Link::Idle:
            break;
        }

        return linkIcon(QGuiApplication::palette().color(QPalette::Disabled, QPalette::Text));
    }

    if (role == Qt::ToolTipRole) {
        const QString silence = link == Link::Silent
                                    ? QStringLiteral("нет данных %1 с\n").arg(static_cast<qint64>(age / 1000000))
                                    : QString();

        return silence
            + QStringLiteral("Принято от: %1\nВремя устройства: %2 с\nПакетов: %3\nПотеряно: %4\n"
                             "Повторов: %5\nБез схемы: %6\nПерезапусков: %7")
            .arg(device.origin)
            .arg(static_cast<double>(device.clock.lastDev()) / 1e6, 0, 'f', 3)
            .arg(device.stats.packets)
            .arg(device.stats.lostPackets)
            .arg(device.stats.duplicates)
            .arg(device.stats.undecoded)
            .arg(device.clock.restarts());
    }

    if (role != Qt::DisplayRole) {
        return QVariant();
    }

    switch (column) {
    case ColName:
        return device.name;
    case ColValue: {
        QString text = QStringLiteral("пакетов %1").arg(device.stats.packets);

        if (device.stats.lostPackets) {
            text += QStringLiteral(" · потеряно %1").arg(device.stats.lostPackets);
        }

        if (device.stats.undecoded) {
            text += QStringLiteral(" · без схемы %1").arg(device.stats.undecoded);
        }

        if (device.clock.restarts()) {
            text += QStringLiteral(" · перезапусков %1").arg(device.clock.restarts());
        }

        return text;
    }
    case ColType:
        return device.stats.hasSchema
                   ? QStringLiteral("схема %1").arg(QString::number(device.stats.schemaHash, 16).toUpper(), 8,
                                                    QLatin1Char('0'))
                   : QStringLiteral("нет схемы");
    case ColAge:
        return formatAge(age);
    default:
        return QVariant();
    }
}

QVariant SignalTreeModel::groupData(const GroupInfo &group, const int column, const int role) const
{
    if (role == KeyRole) {
        return group.path;
    }

    if (role != Qt::DisplayRole) {
        return QVariant();
    }

    switch (column) {
    case ColName:
        return group.name;
    case ColValue:
        return QStringLiteral("записей %1").arg(group.records);
    default:
        return QVariant();
    }
}

QVariant SignalTreeModel::signalData(const SignalInfo &signal, const int column, const int role) const
{
    if (role == PathRole || role == KeyRole) {
        return signal.path;
    }

    if (role == Qt::ToolTipRole) {
        return signalToolTip(signal);
    }

    if (role == Qt::CheckStateRole) {
        if (column != ColName) {
            return QVariant();
        }

        return static_cast<int>(m_checked.contains(signal.path) ? Qt::Checked : Qt::Unchecked);
    }

    const bool empty = signal.series.isEmpty();
    const TimeUs age = m_registry->now() - signal.series.lastSeenPc();

    if (role == Qt::ForegroundRole && column != ColName && (empty || age > kStaleUs)) {
        return staleBrush();
    }

    if (role != Qt::DisplayRole) {
        return QVariant();
    }

    switch (column) {
    case ColName:
        return signal.name;
    case ColValue:
        return empty ? QStringLiteral("—") : Registry::formatValue(signal, signal.series.lastValue());
    case ColType:
        return typeName(signal);
    case ColStored:
        return empty ? QVariant() : QVariant(signal.series.stored());
    case ColAge:
        return empty ? QVariant() : QVariant(formatAge(age));
    default:
        return QVariant();
    }
}

void SignalTreeModel::refreshValues()
{
    if (m_devices.isEmpty()) {
        return;
    }

    /* Смену связи объявляем только строкам, у которых она сменилась, и только по колонке имени. */
    for (int d = 0; d < m_devices.size(); d++) {
        const Link link = linkOf(m_registry->device(m_devices[d].id));

        if (link != m_devices[d].link) {
            m_devices[d].link = link;

            const QModelIndex name = index(d, ColName);

            emit dataChanged(name, name, {Qt::DecorationRole, Qt::ForegroundRole, Qt::ToolTipRole});
        }
    }

    emit dataChanged(index(0, ColValue), index(m_devices.size() - 1, ColAge));

    for (int d = 0; d < m_devices.size(); d++) {
        const DeviceNode &device = m_devices[d];

        if (device.groups.isEmpty()) {
            continue;
        }

        const QModelIndex deviceIndex = index(d, 0);

        emit dataChanged(index(0, ColValue, deviceIndex), index(device.groups.size() - 1, ColAge, deviceIndex));

        for (int g = 0; g < device.groups.size(); g++) {
            const int count = device.groups[g].signalIds.size();

            if (count == 0) {
                continue;
            }

            const QModelIndex groupIndex = index(g, 0, deviceIndex);

            emit dataChanged(index(0, ColValue, groupIndex), index(count - 1, ColAge, groupIndex));
        }
    }
}

void SignalTreeModel::onDeviceAdded(const int id)
{
    const int row = m_devices.size();

    beginInsertRows(QModelIndex(), row, row);

    DeviceNode node;

    node.id = id;
    node.link = linkOf(m_registry->device(id)); // иначе первый же тик объявил бы "смену" у только что вставленной строки
    m_devices.append(node);
    m_deviceRow.insert(id, row);

    endInsertRows();
}

void SignalTreeModel::onGroupAdded(const int id)
{
    const int deviceRow = m_deviceRow.value(m_registry->group(id).device, -1);

    if (deviceRow < 0) {
        return;
    }

    DeviceNode &device = m_devices[deviceRow];
    const int row = device.groups.size();

    beginInsertRows(index(deviceRow, 0), row, row);

    GroupNode node;

    node.id = id;
    device.groups.append(node);
    m_groupRow.insert(id, qMakePair(deviceRow, row));

    endInsertRows();
}

void SignalTreeModel::onSignalAdded(const int id)
{
    const auto it = m_groupRow.constFind(m_registry->signal(id).group);

    if (it == m_groupRow.constEnd()) {
        return;
    }

    DeviceNode &device = m_devices[it.value().first];
    GroupNode &group = device.groups[it.value().second];
    const int row = group.signalIds.size();
    const QModelIndex deviceIndex = index(it.value().first, 0);
    const QModelIndex groupIndex = index(it.value().second, 0, deviceIndex);

    beginInsertRows(groupIndex, row, row);
    group.signalIds.append(id);
    device.signalCount++;

    if (m_checked.contains(m_registry->signal(id).path)) {
        group.checked++;
        device.checked++;
    }

    endInsertRows();

    /* Новый сигнал меняет сводку родителей (например, "все" -> "часть"); сами они не пересоздаются. */
    emitCheckChanged(groupIndex);
    emitCheckChanged(deviceIndex);
}

void SignalTreeModel::onSignalChanged(const int id)
{
    const auto it = m_groupRow.constFind(m_registry->signal(id).group);

    if (it == m_groupRow.constEnd()) {
        return;
    }

    const QModelIndex groupIndex = index(it.value().second, 0, index(it.value().first, 0));
    const int row = m_devices[it.value().first].groups[it.value().second].signalIds.indexOf(id);

    if (row >= 0) {
        emit dataChanged(index(row, 0, groupIndex), index(row, ColCount - 1, groupIndex));
    }
}

SignalFilterModel::SignalFilterModel(QObject *parent) : QSortFilterProxyModel(parent)
{
    /* Группа и устройство видны, пока под ними есть хоть один подходящий сигнал. */
    setRecursiveFilteringEnabled(true);

    m_collator.setNumericMode(true);
    m_collator.setCaseSensitivity(Qt::CaseInsensitive);
}

void SignalFilterModel::setNameSort(const NameSort sort)
{
    m_nameSort = sort;

    /* Столбец -1 возвращает порядок исходной модели, то есть схемы. */
    if (sort == NameSort::Schema) {
        QSortFilterProxyModel::sort(-1);
    } else {
        QSortFilterProxyModel::sort(SignalTreeModel::ColName,
                                    sort == NameSort::Ascending ? Qt::AscendingOrder : Qt::DescendingOrder);
    }
}

bool SignalFilterModel::lessThan(const QModelIndex &left, const QModelIndex &right) const
{
    const int order = m_collator.compare(left.data(Qt::DisplayRole).toString(), right.data(Qt::DisplayRole).toString());

    /* Одинаковые имена (устройства на разных портах) - порядком схемы, при любом направлении одинаково. */
    if (order != 0) {
        return order < 0;
    }

    const bool before = left.row() < right.row();

    return (m_nameSort == NameSort::Descending) ? !before : before;
}

void SignalFilterModel::notifyNodeStates(const QModelIndex &parent)
{
    for (int row = 0; row < rowCount(parent); row++) {
        const QModelIndex node = index(row, SignalTreeModel::ColName, parent);

        if (rowCount(node) > 0) {
            emit dataChanged(node, node, {Qt::CheckStateRole});
            notifyNodeStates(node);
        }
    }
}

void SignalFilterModel::countVisible(const QModelIndex &parent, int &total, int &checked) const
{
    for (int row = 0; row < rowCount(parent); row++) {
        const QModelIndex child = index(row, SignalTreeModel::ColName, parent);

        if (child.data(SignalTreeModel::PathRole).toString().isEmpty()) {
            countVisible(child, total, checked);
            continue;
        }

        total++;

        if (child.data(Qt::CheckStateRole).toInt() == Qt::Checked) {
            checked++;
        }
    }
}

QVariant SignalFilterModel::data(const QModelIndex &index, const int role) const
{
    if (role != Qt::CheckStateRole || m_words.isEmpty() || !index.isValid()
        || index.column() != SignalTreeModel::ColName
        || !QSortFilterProxyModel::data(index, SignalTreeModel::PathRole).toString().isEmpty()) {
        return QSortFilterProxyModel::data(index, role);
    }

    /* Под отбором состояние узла - по видимым сигналам, а не по всем под ним. */
    int total = 0;
    int checked = 0;

    countVisible(index, total, checked);

    if (checked == 0) {
        return static_cast<int>(Qt::Unchecked);
    }

    return static_cast<int>(checked == total ? Qt::Checked : Qt::PartiallyChecked);
}

bool SignalFilterModel::setData(const QModelIndex &index, const QVariant &value, const int role)
{
    auto *model = qobject_cast<SignalTreeModel *>(sourceModel());

    if (role != Qt::CheckStateRole || m_words.isEmpty() || !model || !index.isValid()
        || index.column() != SignalTreeModel::ColName
        || !QSortFilterProxyModel::data(index, SignalTreeModel::PathRole).toString().isEmpty()) {
        return QSortFilterProxyModel::setData(index, value, role);
    }

    int total = 0;
    int checked = 0;
    QStringList paths;
    QSet<QString> seen;

    countVisible(index, total, checked);
    collectPaths(index, paths, seen);
    model->toggleSignals(paths, checked != total);

    return true;
}

void SignalFilterModel::setQuery(const QString &query)
{
    m_words = query.simplified().split(QLatin1Char(' '));
    m_words.removeAll(QString());

    invalidateFilter();

    /* Видимые сигналы под узлами изменились, а сами узлы остались: их галочки надо перерисовать. */
    notifyNodeStates(QModelIndex());
}

void SignalFilterModel::collectPaths(const QModelIndex &index, QStringList &out, QSet<QString> &seen) const
{
    const QString path = index.data(SignalTreeModel::PathRole).toString();

    if (!path.isEmpty()) {
        if (!seen.contains(path)) {
            seen.insert(path);
            out.append(path);
        }

        return;
    }

    for (int row = 0; row < rowCount(index); row++) {
        collectPaths(this->index(row, 0, index), out, seen);
    }
}

QStringList SignalFilterModel::signalPaths(const QModelIndexList &indexes) const
{
    /* Положение строки в дереве: номера строк от корня. */
    const auto position = [](QModelIndex index) {
        QVector<int> rows;

        for (; index.isValid(); index = index.parent()) {
            rows.prepend(index.row());
        }

        return rows;
    };

    /* Выделение приходит в порядке щелчков; лучи должны встать в порядке дерева. */
    QVector<QPair<QVector<int>, QModelIndex>> ordered;

    for (const QModelIndex &index : indexes) {
        if (index.column() == 0) {
            ordered.append(qMakePair(position(index), index));
        }
    }

    std::sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) {
        return std::lexicographical_compare(a.first.cbegin(), a.first.cend(), b.first.cbegin(), b.first.cend());
    });

    QStringList paths;
    QSet<QString> seen;

    for (const auto &item : ordered) {
        collectPaths(item.second, paths, seen);
    }

    return paths;
}

QStringList SignalFilterModel::mimeTypes() const
{
    return {WaveformView::signalMimeType()};
}

QMimeData *SignalFilterModel::mimeData(const QModelIndexList &indexes) const
{
    const QStringList paths = signalPaths(indexes);

    if (paths.isEmpty()) {
        return nullptr;
    }

    auto *data = new QMimeData;

    data->setData(WaveformView::signalMimeType(), paths.join(QLatin1Char('\n')).toUtf8());

    return data;
}

bool SignalFilterModel::filterAcceptsRow(const int sourceRow, const QModelIndex &sourceParent) const
{
    if (m_words.isEmpty()) {
        return true;
    }

    const QString path = sourceModel()->index(sourceRow, 0, sourceParent).data(SignalTreeModel::PathRole).toString();

    if (path.isEmpty()) {
        return false;
    }

    for (const QString &word : m_words) {
        if (!path.contains(word, Qt::CaseInsensitive)) {
            return false;
        }
    }

    return true;
}

} // namespace um
