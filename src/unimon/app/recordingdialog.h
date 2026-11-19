#pragma once

/*
 * Диалог "Запись захвата": куда пишется принятое.
 *
 *   - "Во временный файл (сохранять вручную)" - как раньше: захват живёт во
 *     временном файле, "Сохранить захват" копирует его;
 *   - "В папку архива" - захват сразу пишется в папку частями (ArchiveFolder):
 *     период части, предел размера части, что делать, когда место кончается
 *     (остановить запись или удалять самые старые части - кольцо с пределом в
 *     гигабайтах и/или сутках).
 * Минимум свободного места действует в обоих случаях: когда на диске
 * (временного файла или папки) свободно меньше, запись останавливается (в
 * кольце - сначала удаляются старые части). Предупреждение - когда свободно
 * меньше минимума плюс kWarnMarginGb.
 *
 * Сам ничего не применяет: choice() - выбор для сеанса, options() переводит его
 * в настройки записи (Engine::setRecordMode).
 *
 * Элементы названы для тестов: recordTemp, recordFolder, recordFolderPath,
 * recordFolderBrowse, recordPeriod, recordPartMb, recordLimitStop,
 * recordLimitRing, recordRingGb, recordRingDays, recordMinFreeGb.
 */

#include "unimon/app/workspace.h"
#include "unimon/io/archivefolder.h"

#include <QDialog>

class QComboBox;
class QDialogButtonBox;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QWidget;

namespace um {

class RecordingDialog : public QDialog
{
    Q_OBJECT

public:
    /* Предупреждение о месте - на столько гигабайт раньше минимума. */
    static constexpr int kWarnMarginGb = 5;

    explicit RecordingDialog(const RecordingChoice &choice, QWidget *parent = nullptr);

    RecordingChoice choice() const;

    /* Настройки записи по выбору: приставка частей - "unimon". */
    static ArchiveFolderOptions options(const RecordingChoice &choice);

private:
    void updateControls();
    void browse();

    QRadioButton *m_temp;
    QRadioButton *m_folder;
    QWidget *m_folderBox;
    QLineEdit *m_path;
    QPushButton *m_browse;
    QComboBox *m_period;
    QSpinBox *m_partMb;
    QRadioButton *m_limitStop;
    QRadioButton *m_limitRing;
    QSpinBox *m_ringGb;
    QSpinBox *m_ringDays;
    QSpinBox *m_minFreeGb;
    QDialogButtonBox *m_buttons;
};

} // namespace um
