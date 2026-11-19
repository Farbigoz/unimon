#include "unimon/core/marks.h"

#include "unimon/core/timeformat.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include <QStringList>

#include <algorithm>

namespace um {

QString markAuthorName(const MarkAuthor author)
{
    switch (author) {
    case MarkAuthor::Agent:
        return QStringLiteral("agent");
    case MarkAuthor::Host:
        return QStringLiteral("host");
    case MarkAuthor::User:
        break;
    }

    return QStringLiteral("user");
}

namespace {

constexpr int kMarksVersion = 1;

void setError(QString *error, const QString &text)
{
    if (error) {
        *error = text;
    }
}

} // namespace

bool operator==(const Mark &a, const Mark &b)
{
    return a.id == b.id && a.interval == b.interval && a.start == b.start && a.end == b.end && a.signal == b.signal
           && a.text == b.text && a.author == b.author && a.visible == b.visible;
}

QString markReference(const Mark &mark)
{
    QString text = QStringLiteral("метка %1: ").arg(mark.id);

    if (mark.interval) {
        text += QStringLiteral("интервал %1 - %2 (%3)")
                    .arg(formatAxisTime(mark.start, 1), formatAxisTime(mark.end, 1), formatDuration(mark.duration()));
    } else {
        text += QStringLiteral("момент %1").arg(formatAxisTime(mark.start, 1));
    }

    if (!mark.signal.isEmpty()) {
        text += QStringLiteral(", сигнал %1").arg(mark.signal);
    }

    if (!mark.text.isEmpty()) {
        text += QStringLiteral(" - %1").arg(mark.text);
    }

    return text;
}

QString momentReference(const TimeUs time, const QString &signal)
{
    QString text = QStringLiteral("момент %1").arg(formatAxisTime(time, 1));

    if (!signal.isEmpty()) {
        text += QStringLiteral(", сигнал %1").arg(signal);
    }

    return text;
}

MarkStore::MarkStore(QObject *parent)
    : QObject(parent)
{
}

void MarkStore::sort()
{
    std::stable_sort(m_marks.begin(), m_marks.end(), [](const Mark &a, const Mark &b) {
        return a.start != b.start ? a.start < b.start : a.id < b.id;
    });
}

const Mark *MarkStore::find(const int id) const
{
    for (const Mark &mark : m_marks) {
        if (mark.id == id) {
            return &mark;
        }
    }

    return nullptr;
}

namespace {

/* У точки конец равен началу, у интервала концы идут по возрастанию. */
void normalize(Mark &mark)
{
    if (!mark.interval) {
        mark.end = mark.start;
    } else if (mark.end < mark.start) {
        std::swap(mark.start, mark.end);
    }
}

} // namespace

int MarkStore::add(const Mark &mark)
{
    Mark added = mark;

    added.id = m_nextId++;
    normalize(added);
    m_marks.append(added);
    sort();
    emit changed();

    return added.id;
}

bool MarkStore::update(const Mark &mark)
{
    for (Mark &existing : m_marks) {
        if (existing.id != mark.id) {
            continue;
        }

        Mark updated = mark;

        normalize(updated);

        if (!(existing == updated)) {
            existing = updated;
            sort();
            emit changed();
        }

        return true;
    }

    return false;
}

bool MarkStore::remove(const int id)
{
    for (int i = 0; i < m_marks.size(); i++) {
        if (m_marks[i].id == id) {
            m_marks.remove(i);
            emit changed();
            return true;
        }
    }

    return false;
}

int MarkStore::removeByAuthor(const MarkAuthor author)
{
    const int before = m_marks.size();

    m_marks.erase(std::remove_if(m_marks.begin(), m_marks.end(),
                                 [author](const Mark &mark) { return mark.author == author; }),
                  m_marks.end());

    const int removed = before - m_marks.size();

    if (removed > 0) {
        emit changed();
    }

    return removed;
}

void MarkStore::setNote(const QString &note)
{
    if (m_note == note) {
        return;
    }

    m_note = note;
    emit changed();
}

void MarkStore::clear()
{
    const bool had = !isEmpty();

    m_marks.clear();
    m_note.clear();
    m_nextId = 1;

    if (had) {
        emit changed();
    }
}

QJsonObject MarkStore::toJson() const
{
    QJsonArray marks;

    for (const Mark &mark : m_marks) {
        QJsonObject m;

        m.insert(QStringLiteral("id"), mark.id);
        m.insert(QStringLiteral("kind"), mark.interval ? QStringLiteral("interval") : QStringLiteral("point"));
        m.insert(QStringLiteral("startUs"), static_cast<double>(mark.start));
        m.insert(QStringLiteral("endUs"), static_cast<double>(mark.end));
        m.insert(QStringLiteral("signal"), mark.signal);
        m.insert(QStringLiteral("text"), mark.text);
        m.insert(QStringLiteral("author"), markAuthorName(mark.author));
        m.insert(QStringLiteral("visible"), mark.visible);
        marks.append(m);
    }

    QJsonObject o;

    o.insert(QStringLiteral("format"), QStringLiteral("unimon-marks"));
    o.insert(QStringLiteral("version"), kMarksVersion);
    o.insert(QStringLiteral("note"), m_note);
    o.insert(QStringLiteral("nextId"), m_nextId);
    o.insert(QStringLiteral("marks"), marks);

    return o;
}

bool MarkStore::fromJson(const QJsonObject &json, QString *error)
{
    if (json.value(QStringLiteral("format")).toString() != QLatin1String("unimon-marks")) {
        setError(error, QStringLiteral("Это не файл меток unimon"));
        return false;
    }

    if (json.value(QStringLiteral("version")).toInt(0) > kMarksVersion) {
        setError(error, QStringLiteral("Файл меток создан более новой версией программы"));
        return false;
    }

    QVector<Mark> marks;
    QSet<int> ids;
    int maxId = 0;

    for (const QJsonValue &value : json.value(QStringLiteral("marks")).toArray()) {
        const QJsonObject m = value.toObject();
        Mark mark;

        mark.id = m.value(QStringLiteral("id")).toInt(0);

        /* Метка без номера или с повтором номера: файл правили руками, такую пропускаем. */
        if (mark.id <= 0 || ids.contains(mark.id)) {
            continue;
        }

        ids.insert(mark.id);
        maxId = qMax(maxId, mark.id);
        mark.interval = (m.value(QStringLiteral("kind")).toString() == QLatin1String("interval"));
        mark.start = static_cast<TimeUs>(m.value(QStringLiteral("startUs")).toDouble(0.0));
        mark.end = static_cast<TimeUs>(m.value(QStringLiteral("endUs")).toDouble(0.0));
        mark.signal = m.value(QStringLiteral("signal")).toString();
        mark.text = m.value(QStringLiteral("text")).toString();
        const QString author = m.value(QStringLiteral("author")).toString();

        mark.author = (author == QLatin1String("agent"))  ? MarkAuthor::Agent
                      : (author == QLatin1String("host")) ? MarkAuthor::Host
                                                          : MarkAuthor::User;
        mark.visible = m.value(QStringLiteral("visible")).toBool(true);
        normalize(mark);
        marks.append(mark);
    }

    m_marks = marks;
    m_note = json.value(QStringLiteral("note")).toString();
    m_nextId = qMax(maxId + 1, json.value(QStringLiteral("nextId")).toInt(1));
    sort();
    emit changed();

    return true;
}

bool MarkStore::save(const QString &path, QString *error) const
{
    QSaveFile file(path);

    if (!file.open(QIODevice::WriteOnly)) {
        setError(error, file.errorString());
        return false;
    }

    file.write(QJsonDocument(toJson()).toJson(QJsonDocument::Indented));

    if (!file.commit()) {
        setError(error, file.errorString());
        return false;
    }

    return true;
}

bool MarkStore::load(const QString &path, QString *error)
{
    QFile file(path);

    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, file.errorString());
        return false;
    }

    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parse);

    if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
        setError(error, QStringLiteral("Файл меток испорчен: %1").arg(parse.errorString()));
        return false;
    }

    return fromJson(doc.object(), error);
}

QString MarkStore::markFileFor(const QString &capturePath)
{
    return capturePath + QStringLiteral(".marks.json");
}

void MarkStore::assign(const QVector<Mark> &marks, const QString &note, const int nextId)
{
    QSet<int> ids;
    int maxId = 0;

    m_marks.clear();

    for (Mark mark : marks) {
        if (mark.id <= 0 || ids.contains(mark.id)) {
            continue;
        }

        ids.insert(mark.id);
        maxId = qMax(maxId, mark.id);
        normalize(mark);
        m_marks.append(mark);
    }

    m_note = note;
    m_nextId = qMax(maxId + 1, nextId);
    sort();
    emit changed();
}

QString PartMarks::load(const QVector<Part> &parts, MarkStore *store)
{
    QStringList problems;
    QStringList notes;
    int withNote = 0;

    clear();
    store->clear();

    for (int i = 0; i < parts.size(); i++) {
        State state;
        MarkStore file;

        state.part = parts[i];
        state.marksPath = MarkStore::markFileFor(parts[i].capturePath);

        if (QFile::exists(state.marksPath)) {
            QString error;

            if (!file.load(state.marksPath, &error)) {
                /* Испорченный файл меток не трогаем и поверх него не пишем. */
                state.writable = false;
                problems.append(QStringLiteral("метки %1 не прочитаны: %2")
                                    .arg(QFileInfo(parts[i].capturePath).fileName(), error));
            }
        }

        state.note = file.note();
        state.nextId = file.nextId();
        state.written = file.toJson();

        for (const Mark &mark : file.marks()) {
            Mark shifted = mark;

            shifted.start += parts[i].offsetUs;
            shifted.end += parts[i].offsetUs;
            m_origin.insert(store->add(shifted), qMakePair(i, mark.id));
        }

        if (!state.note.isEmpty()) {
            withNote++;
            notes.append(QStringLiteral("%1: %2").arg(QFileInfo(parts[i].capturePath).fileName(), state.note));
        }

        m_parts.append(state);
    }

    /* Описание одной части, как и одно на все части, показывается как есть, без имени файла. */
    QStringList distinct;

    for (const State &state : qAsConst(m_parts)) {
        if (!state.note.isEmpty() && !distinct.contains(state.note)) {
            distinct.append(state.note);
        }
    }

    m_note = (withNote > 0 && distinct.size() == 1) ? distinct.first() : notes.join(QLatin1Char('\n'));

    store->setNote(m_note);

    return problems.join(QStringLiteral("; "));
}

int PartMarks::partFor(const TimeUs start) const
{
    int found = 0;

    for (int i = 0; i < m_parts.size(); i++) {
        if (m_parts[i].part.offsetUs <= start) {
            found = i;
        }
    }

    return found;
}

bool PartMarks::save(const MarkStore &store, QString *error)
{
    QVector<QVector<Mark>> perPart(m_parts.size());
    QHash<int, QPair<int, int>> origin;

    if (m_parts.isEmpty()) {
        return true;
    }

    for (const Mark &mark : store.marks()) {
        const int index = partFor(mark.start);
        State &state = m_parts[index];
        const auto known = m_origin.constFind(mark.id);
        Mark local = mark;

        local.start -= state.part.offsetUs;
        local.end -= state.part.offsetUs;
        local.id = (known != m_origin.constEnd() && known->first == index) ? known->second : state.nextId++;
        origin.insert(mark.id, qMakePair(index, local.id));
        perPart[index].append(local);
    }

    m_origin = origin;

    if (store.note() != m_note) {
        m_note = store.note();

        for (int i = 0; i < m_parts.size(); i++) {
            m_parts[i].note = (i == 0) ? m_note : QString();
        }
    }

    for (int i = 0; i < m_parts.size(); i++) {
        State &state = m_parts[i];
        MarkStore file;

        if (!state.writable) {
            continue;
        }

        file.assign(perPart[i], state.note, state.nextId);

        const QJsonObject json = file.toJson();

        if (json == state.written) {
            continue;
        }

        if (file.isEmpty()) {
            QFile::remove(state.marksPath);
        } else if (!file.save(state.marksPath, error)) {
            return false;
        }

        state.written = json;
    }

    return true;
}

void PartMarks::addPart(const Part &part)
{
    State state;

    state.part = part;
    state.marksPath = MarkStore::markFileFor(part.capturePath);
    state.written = MarkStore().toJson();
    m_parts.append(state);
}

QVector<int> PartMarks::removePart(const QString &capturePath, const MarkStore &store)
{
    QVector<int> gone;
    int index = -1;

    for (int i = 0; i < m_parts.size(); i++) {
        if (m_parts[i].part.capturePath == capturePath) {
            index = i;
        }
    }

    if (index < 0) {
        return gone;
    }

    for (const Mark &mark : store.marks()) {
        if (partFor(mark.start) == index) {
            gone.append(mark.id);
        }
    }

    m_parts.removeAt(index);

    /* Номера частей в соответствии сдвигаются вслед за удалённой. */
    QHash<int, QPair<int, int>> origin;

    for (auto it = m_origin.constBegin(); it != m_origin.constEnd(); ++it) {
        if (it->first != index) {
            origin.insert(it.key(), qMakePair(it->first > index ? it->first - 1 : it->first, it->second));
        }
    }

    m_origin = origin;

    return gone;
}

void PartMarks::clear()
{
    m_parts.clear();
    m_origin.clear();
    m_note.clear();
}

} // namespace um
