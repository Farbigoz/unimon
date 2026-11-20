#pragma once

/*
 * Большой архив на графиках unimon: весь период сразу, подробный участок - по
 * приближению (ArchiveReader, ArchiveWindowLoader).
 *
 * Объект один на окно программы и общий для всех графиков. Реестр захвата у
 * архива - очертание (ArchiveReader::fillOutline): лучи, дерево сигналов,
 * разрывы приёма и перезапуски берутся из него, как у захвата в памяти, а
 * отсчёты - отсюда:
 *   - сводка (summary): по интервалам на оси архива, разрешение кратно минуте
 *     индекса; на отдалении - кратно интервалу сводки в памяти
 *     (overviewBucketUs), такие запросы отвечаются из памяти; ближе - читаются
 *     индексы частей. Ответы кэшируются по сигналу кусками в 256 интервалов:
 *     кадры и небольшие сдвиги окна сводку заново не считают;
 *   - подробный участок (window): когда окно графика не шире detailSpanUs(),
 *     request() грузит в фоне участок вокруг него - втрое шире окна, но не
 *     короче minWindowUs() и не длиннее maxWindowUs() (память - по участку, а
 *     не по архиву), так что небольшие сдвиги и приближение его не перезагружают.
 *     Новый запрос отменяет прежний, готовый участок заменяет прежний
 *     (windowChanged). Поток интерфейса загрузка не держит: участок разбирается в
 *     потоке загрузчика и переносится в поток этого объекта.
 *
 * Работать с объектом можно только из потока, которому он принадлежит.
 */

#include "unimon/app/traceconfig.h"
#include "unimon/core/trace.h"
#include "unimon/io/archivereader.h"

#include <QHash>
#include <QObject>

#include <memory>

namespace um {

/*
 * Отрезки луча по сводке архива - то, что рисует график на отдалении. Дописываются
 * в out (по возрастанию времени). buckets - интервалы сводки подряд; первый
 * интервал, кончающийся не позже from, служит только значением на начало.
 * Отрезки обрезаются по [from, to) и по эпохам приёма устройства: от начала
 * первого интервала spans эпохи до конца последнего (перерывы внутри эпохи
 * значение не обрывают, как у захвата в памяти). Интервал без данных частей с
 * индексом (covered == false) и с неизвестным значением - без отрезка.
 *   Analog - огибающая: интервал со сменами - плотный отрезок (samples > 1) от
 *            наименьшего до наибольшего значения, включая значение на начало
 *            (last предыдущего интервала); без смен - значение;
 *   Bit    - уровень по значению на конец интервала; интервал с несколькими
 *            сменами (или одной, вернувшей прежнее значение) - плотный отрезок;
 *   State  - полосы по значению на конец интервала, соседние с тем же значением
 *            сливаются.
 */
void summaryRuns(const QVector<SignalSummary> &buckets, TraceStyle style, const QVector<AxisSpan> &spans, TimeUs from,
                 TimeUs to, QVector<TraceRun> &out);

/*
 * Значение сигнала в интервале сводки bucket текстом; prev - интервал перед ним
 * (значение на начало), может быть nullptr. Без смен - само значение (точно);
 * со сменами - у чисел "наименьшее … наибольшее", у остальных "было → стало".
 * Пусто - значение неизвестно. shortForm - имя из словаря без числа (как в
 * полосе), иначе как в дереве.
 */
QString summaryValueText(const SignalInfo &signal, const SignalSummary &bucket, const SignalSummary *prev, bool shortForm);

class ArchiveView : public QObject
{
    Q_OBJECT

public:
    explicit ArchiveView(QObject *parent = nullptr);
    ~ArchiveView() override;

    /* Архив для показа; nullptr - архива нет (графики рисуют реестр, как обычно). Участок и сводка сбрасываются. */
    void setReader(std::shared_ptr<const ArchiveReader> reader);
    std::shared_ptr<const ArchiveReader> reader() const { return m_reader; }
    bool isActive() const { return m_reader != nullptr; }

    /* ---- Сводка ---- */

    /*
     * Разрешение сводки для окна, где пиксель - usPerPixel: не мельче пикселя,
     * кратно overviewBucketUs(), если пиксель не мельче его (из памяти), иначе
     * кратно минуте индекса (bucketUs()).
     */
    TimeUs summaryResolution(TimeUs usPerPixel) const;

    /*
     * Сводка сигнала архива path, покрывающая [from - resolution, to) по
     * интервалам resolution (см. summaryRuns: интервал перед from - значение на
     * начало); пусто - сигнала нет в архиве. Ссылка действительна до следующего
     * вызова для этого сигнала.
     */
    const QVector<SignalSummary> &summary(const QString &path, TimeUs from, TimeUs to, TimeUs resolution);

    /* Интервал сводки, в который попадает t, и предыдущий; false - сигнала нет или t вне архива. */
    bool summaryAt(const QString &path, TimeUs t, TimeUs resolution, SignalSummary *bucket, SignalSummary *prev);

    /* ---- Подробный участок ---- */

    /*
     * Окно графика [from, to]: если оно не шире detailSpanUs() и участок его не
     * покрывает (ни готовый, ни загружаемый) - загрузка участка вокруг него в
     * фоне. Окно шире - начатая загрузка отменяется, готовый участок остаётся.
     */
    void request(TimeUs from, TimeUs to);

    /* Готовый участок; nullptr - нет. Действителен до windowChanged. */
    const ArchiveWindow *window() const { return m_window.get(); }

    /* Участок покрывает [from, to] (по оси архива, с учётом концов архива). */
    bool covers(TimeUs from, TimeUs to) const;

    /* Номер участка: меняется с каждым новым участком (кэши графиков). */
    quint64 windowGeneration() const { return m_generation; }

    bool isLoading() const { return m_loading; }

    /* Сколько загрузок начато с открытия архива (проверки). */
    int loadsStarted() const { return m_loads; }

    /* Что грузится сейчас: [from, to); false - ничего. */
    bool pending(TimeUs *from = nullptr, TimeUs *to = nullptr) const;

    /* Окно графика не шире этого - подробно; по умолчанию 30 мин. */
    TimeUs detailSpanUs() const { return m_detailSpan; }
    void setDetailSpanUs(TimeUs us) { m_detailSpan = qMax<TimeUs>(1, us); }

    /* Длина участка: втрое шире окна, в пределах [minWindowUs, maxWindowUs]; по умолчанию 2 мин и 1 ч. */
    TimeUs minWindowUs() const { return m_minWindow; }
    TimeUs maxWindowUs() const { return m_maxWindow; }
    void setWindowLimits(TimeUs minUs, TimeUs maxUs);

    /*
     * Ближайшая смена значения сигнала path строго правее (forward) или левее
     * момента t на оси mode: в участке - по нему, дальше - по сводке и
     * небольшим участкам, разобранным тут же (минута-другая разбора).
     * false - смены нет.
     */
    bool findChange(const QString &path, TimeUs t, bool forward, TimeMode mode, TimeUs *found) const;

signals:
    /* Готов новый участок (или участка больше нет): графики перерисовываются. */
    void windowChanged();
    void loadingChanged(bool loading);

private:
    struct Cached {
        TimeUs from = 0;
        TimeUs to = 0;
        TimeUs resolution = 0;
        QVector<SignalSummary> buckets;
    };

    void onFinished(quint64 request, bool ok, const QString &error);
    void setLoading(bool on);

    std::shared_ptr<const ArchiveReader> m_reader;
    ArchiveWindowLoader *m_loader = nullptr;
    std::unique_ptr<ArchiveWindow> m_window;
    quint64 m_generation = 0;
    quint64 m_request = 0;
    bool m_loading = false;
    TimeUs m_pendingFrom = 0;
    TimeUs m_pendingTo = 0;
    TimeUs m_failedFrom = 0; // участок, который не загрузился: не просить его снова на каждом кадре
    TimeUs m_failedTo = 0;
    int m_loads = 0;

    TimeUs m_detailSpan = 1800000000;
    TimeUs m_minWindow = 120000000;
    TimeUs m_maxWindow = 3600000000;

    QHash<QString, Cached> m_cache;
    QVector<SignalSummary> m_none;
};

} // namespace um
