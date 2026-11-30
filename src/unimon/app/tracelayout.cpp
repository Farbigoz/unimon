#include "unimon/app/tracelayout.h"

#include "unimon/core/registry.h"

#include <algorithm>

namespace um {

TraceLayout::TraceLayout(const Registry *registry) : m_registry(registry)
{
}

int TraceLayout::findSignal(const QString &path) const
{
    return m_registry ? m_registry->findSignal(path) : -1;
}

int TraceLayout::indexOf(const QString &path) const
{
    for (int row = 0; row < m_traces.size(); row++) {
        if (m_traces[row].path == path) {
            return row;
        }
    }

    return -1;
}

QStringList TraceLayout::paths() const
{
    QStringList paths;

    for (const Trace &t : m_traces) {
        paths.append(t.path);
    }

    return paths;
}

QVector<TraceConfig> TraceLayout::configs() const
{
    QVector<TraceConfig> configs;

    configs.reserve(m_traces.size());

    for (const Trace &t : m_traces) {
        TraceConfig config;

        config.path = t.path;
        config.style = t.style;
        config.color = t.color;
        config.group = t.group;
        configs.append(config);
    }

    return configs;
}

bool TraceLayout::add(const QStringList &paths, int row)
{
    if (row < 0 || row > m_traces.size()) {
        row = m_traces.size();
    }

    bool changed = false;

    /* Луч, вставленный перед лучом группы, попадает в эту группу; вставленный в конец - вне групп. */
    const QString group = (row < m_traces.size()) ? m_traces[row].group : QString();

    for (const QString &path : paths) {
        const bool present = std::any_of(m_traces.cbegin(), m_traces.cend(),
                                         [&path](const Trace &t) { return t.path == path; });

        if (path.isEmpty() || present) {
            continue;
        }

        Trace trace;

        trace.path = path;
        trace.group = group;
        trace.signal = findSignal(path);
        trace.color = m_nextColor++;

        /* Выбранный луч остаётся выбранным, даже если новые встали выше него. */
        if (m_selected >= row) {
            m_selected++;
        }

        m_traces.insert(row++, trace);
        changed = true;
    }

    if (changed) {
        normalize();
    }

    return changed;
}

bool TraceLayout::remove(const int row)
{
    if (row < 0 || row >= m_traces.size()) {
        return false;
    }

    m_selection.remove(m_traces[row].path);
    m_traces.remove(row);
    invalidateRows();

    /* Убрали луч выше выбранного - выбор едет вместе со своим лучом; убрали сам выбранный - выбран следующий. */
    if (row < m_selected) {
        m_selected--;
    }

    m_selected = qMin(m_selected, m_traces.size() - 1);

    return true;
}

bool TraceLayout::clear()
{
    if (m_traces.isEmpty()) {
        return false;
    }

    m_traces.clear();
    invalidateRows();
    selectOnly(-1);

    return true;
}

void TraceLayout::setConfigs(const QVector<TraceConfig> &configs)
{
    QVector<Trace> traces;
    int nextColor = 0;

    for (const TraceConfig &config : configs) {
        const bool present = std::any_of(traces.cbegin(), traces.cend(),
                                         [&config](const Trace &t) { return t.path == config.path; });

        if (config.path.isEmpty() || present) {
            continue;
        }

        Trace trace;

        trace.path = config.path;
        trace.style = config.style;
        trace.color = config.color;
        trace.group = config.group.trimmed();
        trace.signal = findSignal(config.path);

        if (!trace.group.isEmpty() && !m_userGroups.contains(trace.group)) {
            m_userGroups.append(trace.group);
        }
        nextColor = qMax(nextColor, config.color + 1);
        traces.append(trace);
    }

    /* Свободные номера выдаются после всех заданных: цвета лучей не должны совпасть случайно. */
    for (Trace &trace : traces) {
        if (trace.color < 0) {
            trace.color = nextColor++;
        }
    }

    m_traces = traces;
    selectOnly(-1);
    normalize();
    m_nextColor = nextColor;
}

bool TraceLayout::setStyle(const int row, const TraceStyle style)
{
    if (row < 0 || row >= m_traces.size() || m_traces[row].style == style) {
        return false;
    }

    m_traces[row].style = style;
    invalidateRows();

    return true;
}

TraceStyle TraceLayout::effectiveStyle(const Trace &trace) const
{
    const ValueKind kind = (trace.signal >= 0 && m_registry) ? m_registry->signal(trace.signal).kind
                                                             : ValueKind::Unsigned;

    /* У строк числа нет: кривая и импульсы бессмысленны, строки всегда показываются состояниями. */
    if (kind == ValueKind::Text) {
        return TraceStyle::State;
    }

    if (trace.style != TraceStyle::Auto) {
        return trace.style;
    }

    /* Бит - импульсы, число с плавающей точкой - кривая, остальное (перечисления, целые) - состояния. */
    switch (kind) {
    case ValueKind::Bool:
        return TraceStyle::Bit;
    case ValueKind::Float:
        return TraceStyle::Analog;
    case ValueKind::Unsigned:
    case ValueKind::Signed:
    case ValueKind::Enum:
    case ValueKind::Text:
        break;
    }

    return TraceStyle::State;
}

int TraceLayout::rowHeight(const Trace &trace) const
{
    return effectiveStyle(trace) == TraceStyle::Analog ? m_analogRowHeight : m_rowHeight;
}

void TraceLayout::setRowHeights(const int row, const int analogRow, const int header)
{
    m_rowHeight = qMax(1, row);
    m_analogRowHeight = qMax(1, analogRow);
    m_headerHeight = qMax(1, header);
    invalidateRows();
}

bool TraceLayout::resolve(const QString &path, const int signal)
{
    bool resolved = false;

    for (Trace &trace : m_traces) {
        if (trace.signal < 0 && trace.path == path) {
            trace.signal = signal;
            trace.measureValid = false;
            resolved = true;
        }
    }

    /* Вид сигнала стал известен: высота строки могла смениться. */
    if (resolved) {
        invalidateRows();
    }

    return resolved;
}

void TraceLayout::unresolveAll()
{
    /* Номера сигналов после сброса раздаются заново: луч ждёт сигнал и находит его по пути. */
    for (Trace &trace : m_traces) {
        trace.signal = -1;
        trace.measureValid = false;
    }

    invalidateRows();
}

bool TraceLayout::swap(const int from, const int to)
{
    if (to < 0 || to >= m_traces.size()) {
        return false;
    }

    std::swap(m_traces[from], m_traces[to]);
    m_selected = to;
    invalidateRows();

    return true;
}

int TraceLayout::neighbour(const int row, const int step) const
{
    const QString key = groupKey(m_traces[row]);

    for (int i = row + step; i >= 0 && i < m_traces.size(); i += step) {
        if (groupKey(m_traces[i]) == key) {
            return i;
        }
    }

    return -1;
}

bool TraceLayout::isSelected(const int row) const
{
    return row >= 0 && row < m_traces.size() && (row == m_selected || m_selection.contains(m_traces[row].path));
}

void TraceLayout::selectOnly(const int row)
{
    m_selected = (row >= 0 && row < m_traces.size()) ? row : -1;
    m_selection.clear();

    if (m_selected >= 0) {
        m_selection.insert(m_traces[m_selected].path);
    }
}

void TraceLayout::selectRange(const int row)
{
    QVector<int> shown;

    for (const RowItem &item : rowItems()) {
        if (item.trace >= 0) {
            shown.append(item.trace);
        }
    }

    const int a = shown.indexOf(m_selected);
    const int b = shown.indexOf(row);

    if (a < 0 || b < 0) {
        selectOnly(row);
        return;
    }

    m_selection.clear();

    for (int i = qMin(a, b); i <= qMax(a, b); i++) {
        m_selection.insert(m_traces[shown[i]].path);
    }
}

void TraceLayout::toggleSelected(const int row)
{
    const QString path = m_traces[row].path;

    if (isSelected(row)) {
        m_selection.remove(path);

        if (m_selected == row) {
            m_selected = -1;

            const QVector<int> rest = selectedTraces();

            m_selected = rest.isEmpty() ? -1 : rest.first();
        }
    } else {
        if (m_selected >= 0) {
            m_selection.insert(m_traces[m_selected].path);
        }

        m_selection.insert(path);
        m_selected = row;
    }
}

void TraceLayout::selectAllShown()
{
    m_selection.clear();

    for (const RowItem &item : rowItems()) {
        if (item.trace >= 0) {
            m_selection.insert(m_traces[item.trace].path);

            if (m_selected < 0) {
                m_selected = item.trace;
            }
        }
    }
}

QVector<int> TraceLayout::selectedTraces() const
{
    QVector<int> rows;

    for (int row = 0; row < m_traces.size(); row++) {
        if (isSelected(row) && rowShown(row)) {
            rows.append(row);
        }
    }

    return rows;
}

QVector<int> TraceLayout::dragRows(const int row) const
{
    QVector<int> rows = isSelected(row) ? selectedTraces() : QVector<int>();

    if (!rows.contains(row)) {
        rows = {row};
    }

    return rows;
}

bool TraceLayout::setGrouped(const bool on)
{
    if (m_grouped == on) {
        return false;
    }

    m_grouped = on;
    invalidateRows();

    return true;
}

QString TraceLayout::deviceOf(const QString &path)
{
    const int slash = path.indexOf(QLatin1Char('/'));

    return slash < 0 ? path : path.left(slash);
}

QString TraceLayout::groupKey(const Trace &trace) const
{
    return m_grouped ? deviceOf(trace.path) : trace.group;
}

void TraceLayout::normalize()
{
    const QString selected = (m_selected >= 0 && m_selected < m_traces.size()) ? m_traces[m_selected].path : QString();

    /* У луча вне групп место -1: такие идут первыми. Сортировка устойчивая - порядок внутри группы прежний. */
    std::stable_sort(m_traces.begin(), m_traces.end(), [this](const Trace &a, const Trace &b) {
        return m_userGroups.indexOf(a.group) < m_userGroups.indexOf(b.group);
    });

    m_selected = -1;

    for (int row = 0; row < m_traces.size() && !selected.isEmpty(); row++) {
        /* Луч, ушедший в свёрнутую группу, выбранным не остаётся: его не видно. */
        if (m_traces[row].path == selected && (m_grouped || !m_collapsed.contains(m_traces[row].group))) {
            m_selected = row;
        }
    }

    invalidateRows();
}

bool TraceLayout::addGroup(const QString &name)
{
    const QString trimmed = name.trimmed();

    if (trimmed.isEmpty() || m_userGroups.contains(trimmed)) {
        return false;
    }

    m_userGroups.append(trimmed);
    m_collapsed.remove(trimmed);
    normalize();

    return true;
}

bool TraceLayout::renameGroup(const QString &from, const QString &to, bool *changed)
{
    const QString trimmed = to.trimmed();
    const int index = m_userGroups.indexOf(from);

    if (changed) {
        *changed = false;
    }

    if (index < 0 || trimmed.isEmpty() || (trimmed != from && m_userGroups.contains(trimmed))) {
        return false;
    }

    if (trimmed == from) {
        return true;
    }

    m_userGroups[index] = trimmed;

    for (Trace &trace : m_traces) {
        if (trace.group == from) {
            trace.group = trimmed;
        }
    }

    if (m_collapsed.remove(from)) {
        m_collapsed.insert(trimmed);
    }

    normalize();

    if (changed) {
        *changed = true;
    }

    return true;
}

bool TraceLayout::removeGroup(const QString &name, const bool withTraces)
{
    if (!m_userGroups.removeOne(name)) {
        return false;
    }

    for (int row = m_traces.size() - 1; row >= 0; row--) {
        if (m_traces[row].group != name) {
            continue;
        }

        if (withTraces) {
            if (row == m_selected) {
                m_selected = -1;
            } else if (row < m_selected) {
                m_selected--;
            }

            m_traces.remove(row);
        } else {
            m_traces[row].group.clear();
        }
    }

    m_collapsed.remove(name);
    normalize();

    return true;
}

bool TraceLayout::moveGroup(const QString &name, const int index)
{
    const int from = m_userGroups.indexOf(name);
    const int to = qBound(0, index, m_userGroups.size() - 1);

    if (from < 0 || from == to) {
        return false;
    }

    m_userGroups.move(from, to);
    normalize();

    return true;
}

QString TraceLayout::traceGroup(const int row) const
{
    return (row < 0 || row >= m_traces.size()) ? QString() : m_traces[row].group;
}

void TraceLayout::setGroupOfPaths(const QStringList &paths, const QString &group)
{
    const QString trimmed = group.trimmed();
    const QString selected = (m_selected >= 0) ? m_traces[m_selected].path : QString();
    QVector<Trace> moved;

    if (!trimmed.isEmpty() && !m_userGroups.contains(trimmed)) {
        m_userGroups.append(trimmed);
    }

    /* Лучи встают в конец новой группы (или в конец лучей вне групп), в прежнем порядке между собой. */
    for (int row = 0; row < m_traces.size();) {
        if (paths.contains(m_traces[row].path) && m_traces[row].group != trimmed) {
            moved.append(m_traces[row]);
            moved.last().group = trimmed;
            m_traces.remove(row);
        } else {
            row++;
        }
    }

    m_traces += moved;
    m_selected = -1;

    for (int row = 0; row < m_traces.size() && !selected.isEmpty(); row++) {
        if (m_traces[row].path == selected) {
            m_selected = row;
        }
    }

    normalize();
}

QVector<GroupConfig> TraceLayout::groupConfigs() const
{
    QVector<GroupConfig> configs;

    for (const QString &name : m_userGroups) {
        GroupConfig config;

        config.name = name;
        config.collapsed = m_collapsed.contains(name);
        configs.append(config);
    }

    return configs;
}

void TraceLayout::setGroupConfigs(const QVector<GroupConfig> &groups)
{
    for (const QString &name : qAsConst(m_userGroups)) {
        m_collapsed.remove(name);
    }

    m_userGroups.clear();

    for (const GroupConfig &config : groups) {
        const QString name = config.name.trimmed();

        if (name.isEmpty() || m_userGroups.contains(name)) {
            continue;
        }

        m_userGroups.append(name);

        if (config.collapsed) {
            m_collapsed.insert(name);
        }
    }

    for (Trace &trace : m_traces) {
        if (!m_userGroups.contains(trace.group)) {
            trace.group.clear();
        }
    }

    normalize();
}

bool TraceLayout::setGroupCollapsed(const QString &group, const bool collapsed)
{
    if (m_collapsed.contains(group) == collapsed) {
        return false;
    }

    if (collapsed) {
        m_collapsed.insert(group);

        /* Выбранный луч скрылся: Delete не должен убирать то, чего не видно. */
        if (m_selected >= 0 && groupKey(m_traces[m_selected]) == group) {
            m_selected = -1;
        }
    } else {
        m_collapsed.remove(group);
    }

    invalidateRows();

    return true;
}

const QVector<TraceLayout::RowItem> &TraceLayout::rowItems() const
{
    if (!m_itemsDirty) {
        return m_items;
    }

    m_itemsDirty = false;
    m_items.clear();
    m_groupNames.clear();
    m_itemOfTrace.fill(-1, m_traces.size());

    /* Устройство одно на всех: в каждом имени оно повторялось бы, не различая лучей. */
    m_shortNames = m_grouped;

    if (!m_grouped && !m_traces.isEmpty()) {
        const QString device = deviceOf(m_traces.first().path);

        m_shortNames = std::all_of(m_traces.cbegin(), m_traces.cend(),
                                   [&device](const Trace &t) { return deviceOf(t.path) == device; });
    }

    int top = 0;

    const auto addTrace = [&](const int row) {
        RowItem item;

        item.trace = row;
        item.top = top;
        item.height = rowHeight(m_traces[row]);
        top += item.height;
        m_itemOfTrace[row] = m_items.size();
        m_items.append(item);
    };

    QVector<QVector<int>> members;

    if (!m_grouped) {
        /* Свои группы: сверху лучи вне групп, ниже группы в заданном порядке, пустые тоже. */
        m_groupNames = m_userGroups;
        members.resize(m_groupNames.size());

        for (int row = 0; row < m_traces.size(); row++) {
            const int group = m_traces[row].group.isEmpty() ? -1 : m_groupNames.indexOf(m_traces[row].group);

            if (group < 0) {
                addTrace(row);
            } else {
                members[group].append(row);
            }
        }
    } else {
        /* Группы - в порядке первого луча устройства, лучи внутри - в порядке списка: список остаётся прежним. */
        for (int row = 0; row < m_traces.size(); row++) {
            const QString device = deviceOf(m_traces[row].path);
            int group = m_groupNames.indexOf(device);

            if (group < 0) {
                group = m_groupNames.size();
                m_groupNames.append(device);
                members.append(QVector<int>());
            }

            members[group].append(row);
        }
    }

    for (int group = 0; group < m_groupNames.size(); group++) {
        RowItem header;

        header.group = group;
        header.top = top;
        header.height = m_headerHeight;
        top += header.height;
        m_items.append(header);

        if (!m_collapsed.contains(m_groupNames[group])) {
            for (const int row : members[group]) {
                addTrace(row);
            }
        }
    }

    return m_items;
}

const QStringList &TraceLayout::headerNames() const
{
    rowItems();

    return m_groupNames;
}

bool TraceLayout::rowShown(const int row) const
{
    rowItems();

    return row >= 0 && row < m_itemOfTrace.size() && m_itemOfTrace[row] >= 0;
}

int TraceLayout::contentTop(const int row) const
{
    const QVector<RowItem> &items = rowItems();
    const int item = (row >= 0 && row < m_itemOfTrace.size()) ? m_itemOfTrace[row] : -1;

    return (item >= 0) ? items[item].top : -1;
}

int TraceLayout::contentHeight() const
{
    const QVector<RowItem> &items = rowItems();

    return items.isEmpty() ? 0 : items.last().top + items.last().height;
}

int TraceLayout::traceAt(const int y) const
{
    for (const RowItem &item : rowItems()) {
        if (y >= item.top && y < item.top + item.height) {
            return item.trace;
        }
    }

    return -1;
}

int TraceLayout::headerAt(const int y) const
{
    for (const RowItem &item : rowItems()) {
        if (y >= item.top && y < item.top + item.height) {
            return item.group;
        }
    }

    return -1;
}

int TraceLayout::headerItem(const QString &name) const
{
    const QVector<RowItem> &items = rowItems();

    for (int i = 0; i < items.size(); i++) {
        if (items[i].group >= 0 && m_groupNames[items[i].group] == name) {
            return i;
        }
    }

    return -1;
}

bool TraceLayout::shortNames() const
{
    rowItems();

    return m_shortNames;
}

QString TraceLayout::displayName(const Trace &trace) const
{
    const int slash = trace.path.indexOf(QLatin1Char('/'));

    return (slash < 0 || !shortNames()) ? trace.path : trace.path.mid(slash + 1);
}

QVector<int> TraceLayout::dragCandidates(const int dragged) const
{
    QVector<int> rows;

    /* Лучи сверху вниз, как на экране; при группировке - только из группы взятого луча, свёрнутых там нет. */
    const QString device = (m_grouped && dragged >= 0 && dragged < m_traces.size())
                               ? deviceOf(m_traces[dragged].path)
                               : QString();

    for (const RowItem &item : rowItems()) {
        if (item.trace >= 0 && (!m_grouped || deviceOf(m_traces[item.trace].path) == device)) {
            rows.append(item.trace);
        }
    }

    return rows;
}

bool TraceLayout::moveAmong(const QVector<int> &places, const int from, int to)
{
    /* Место вставки считалось при луче на старом месте: если он уходит вниз, после изъятия всё сдвигается на одну строку. */
    if (to > from) {
        to--;
    }

    if (to == from) {
        return false;
    }

    /*
     * Лучи переставляются только по местам в списке, которые заняты places: при
     * группировке это места лучей той же группы, и лучи других устройств, а с ними
     * и порядок групп (по первому лучу устройства), остаются как были. Без
     * группировки места - весь список, это обычный перенос. Луч переезжает вместе
     * со своим цветом и видом: цвет закреплён за лучом, а не за строкой.
     */
    QVector<int> order = places;
    const int dragged = places[from];

    order.remove(from);
    order.insert(to, dragged);

    const QVector<Trace> before = m_traces;

    for (int k = 0; k < places.size(); k++) {
        m_traces[places[k]] = before[order[k]];
    }

    m_selected = places[to];
    invalidateRows();

    return true;
}

bool TraceLayout::dropRows(const QVector<int> &rows, const int pressed, const int header, const int ref,
                           const bool after, const bool ungroup)
{
    if (rows.isEmpty()) {
        return false;
    }

    QString group;
    QString refPath;

    if (header >= 0 && header < m_userGroups.size()) {
        group = m_userGroups[header];
    } else if (ungroup) {
        group.clear();
    } else if (ref >= 0 && ref < m_traces.size() && !rows.contains(ref)) {
        group = m_traces[ref].group;
        refPath = m_traces[ref].path;
    } else {
        return false;
    }

    const QString pressedPath = m_traces[pressed].path;
    QVector<Trace> moved;

    for (int i = rows.size() - 1; i >= 0; i--) {
        moved.prepend(m_traces[rows[i]]);
        moved.first().group = group;
        m_traces.remove(rows[i]);
    }

    int insert = m_traces.size();

    for (int row = 0; row < m_traces.size() && !refPath.isEmpty(); row++) {
        if (m_traces[row].path == refPath) {
            insert = after ? row + 1 : row;
        }
    }

    for (int i = 0; i < moved.size(); i++) {
        m_traces.insert(insert + i, moved[i]);

        if (moved[i].path == pressedPath) {
            m_selected = insert + i;
        }
    }

    /* Свёрнутая группа принимает лучи, не раскрываясь: выбранными они тогда не остаются (см. normalize). */
    normalize();

    return true;
}

} // namespace um
