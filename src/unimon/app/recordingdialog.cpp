#include "unimon/app/recordingdialog.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace um {

namespace {

constexpr qint64 kMiB = 1024LL * 1024;

/* Периоды частей: делят сутки, поэтому части каждый день начинаются в одно и то же время. */
const int kPeriods[] = {15, 30, 60, 120, 240, 360, 720, 1440};

QString periodText(const int minutes)
{
    return minutes < 60 ? QStringLiteral("%1 мин").arg(minutes) : QStringLiteral("%1 ч").arg(minutes / 60);
}

} // namespace

RecordingDialog::RecordingDialog(const RecordingChoice &choice, QWidget *parent) : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Запись захвата"));
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

    auto *modeGroup = new QButtonGroup(this);

    m_temp = new QRadioButton(QStringLiteral("Во временный файл (сохранять вручную)"));
    m_folder = new QRadioButton(QStringLiteral("В папку архива: части по времени и размеру, сразу на диск"));
    m_temp->setObjectName(QStringLiteral("recordTemp"));
    m_folder->setObjectName(QStringLiteral("recordFolder"));
    modeGroup->addButton(m_temp);
    modeGroup->addButton(m_folder);
    (choice.folder ? m_folder : m_temp)->setChecked(true);

    /* Папка и нарезка - только для записи в папку. */
    m_folderBox = new QWidget;

    auto *folderForm = new QFormLayout(m_folderBox);
    auto *pathRow = new QHBoxLayout;

    folderForm->setContentsMargins(20, 0, 0, 0);

    m_path = new QLineEdit(QDir::toNativeSeparators(choice.path));
    m_path->setObjectName(QStringLiteral("recordFolderPath"));
    m_path->setPlaceholderText(QStringLiteral("например, D:\\archive"));
    m_browse = new QPushButton(QStringLiteral("Обзор…"));
    m_browse->setObjectName(QStringLiteral("recordFolderBrowse"));
    pathRow->addWidget(m_path, 1);
    pathRow->addWidget(m_browse);

    m_period = new QComboBox;
    m_period->setObjectName(QStringLiteral("recordPeriod"));

    for (const int minutes : kPeriods) {
        m_period->addItem(periodText(minutes), minutes);
    }

    const int period = m_period->findData(choice.periodMinutes);

    m_period->setCurrentIndex(period >= 0 ? period : m_period->findData(60));

    m_partMb = new QSpinBox;
    m_partMb->setObjectName(QStringLiteral("recordPartMb"));
    m_partMb->setRange(kMinPartMb, kMaxPartMb);
    m_partMb->setSingleStep(256);
    m_partMb->setSuffix(QStringLiteral(" МБ"));
    m_partMb->setValue(choice.partMb);

    auto *limitBox = new QWidget;
    auto *limitLayout = new QVBoxLayout(limitBox);
    auto *limitGroup = new QButtonGroup(this);
    auto *ringRow = new QHBoxLayout;

    limitLayout->setContentsMargins(0, 0, 0, 0);
    m_limitStop = new QRadioButton(QStringLiteral("Остановить запись"));
    m_limitRing = new QRadioButton(QStringLiteral("Удалять самые старые части (кольцо)"));
    m_limitStop->setObjectName(QStringLiteral("recordLimitStop"));
    m_limitRing->setObjectName(QStringLiteral("recordLimitRing"));
    limitGroup->addButton(m_limitStop);
    limitGroup->addButton(m_limitRing);
    (choice.ring ? m_limitRing : m_limitStop)->setChecked(true);

    m_ringGb = new QSpinBox;
    m_ringGb->setObjectName(QStringLiteral("recordRingGb"));
    m_ringGb->setRange(0, kMaxRingGb);
    m_ringGb->setSuffix(QStringLiteral(" ГБ"));
    m_ringGb->setSpecialValueText(QStringLiteral("без предела"));
    m_ringGb->setValue(choice.ringGb);

    m_ringDays = new QSpinBox;
    m_ringDays->setObjectName(QStringLiteral("recordRingDays"));
    m_ringDays->setRange(0, kMaxRingDays);
    m_ringDays->setSuffix(QStringLiteral(" сут."));
    m_ringDays->setSpecialValueText(QStringLiteral("без предела"));
    m_ringDays->setValue(choice.ringDays);

    ringRow->setContentsMargins(20, 0, 0, 0);
    ringRow->addWidget(new QLabel(QStringLiteral("хранить не больше")));
    ringRow->addWidget(m_ringGb);
    ringRow->addWidget(new QLabel(QStringLiteral("и не дольше")));
    ringRow->addWidget(m_ringDays);
    ringRow->addStretch(1);

    limitLayout->addWidget(m_limitStop);
    limitLayout->addWidget(m_limitRing);
    limitLayout->addLayout(ringRow);

    folderForm->addRow(QStringLiteral("Папка:"), pathRow);
    folderForm->addRow(QStringLiteral("Новая часть каждые:"), m_period);
    folderForm->addRow(QStringLiteral("и не больше:"), m_partMb);
    folderForm->addRow(QStringLiteral("Когда место кончается:"), limitBox);

    auto *names = new QLabel(QStringLiteral(
        "Части - обычные захваты: unimon_ГГГГ-ММ-ДД_чч-мм-сс.umrec. Часовая часть начинается в чч:00, первая - короче. "
        "Кольцо удаляет только части этого архива, вместе с их метками."));

    names->setWordWrap(true);
    folderForm->addRow(names);

    /* Минимум места - для обоих способов. */
    auto *spaceBox = new QGroupBox(QStringLiteral("Свободное место на диске записи"));
    auto *spaceForm = new QFormLayout(spaceBox);

    m_minFreeGb = new QSpinBox;
    m_minFreeGb->setObjectName(QStringLiteral("recordMinFreeGb"));
    m_minFreeGb->setRange(kMinFreeGbMin, kMinFreeGbMax);
    m_minFreeGb->setSuffix(QStringLiteral(" ГБ"));
    m_minFreeGb->setValue(choice.minFreeGb);

    auto *spaceNote = new QLabel(QStringLiteral(
        "Когда свободно меньше, запись останавливается (захват на экране идёт дальше), в кольце - сначала удаляются "
        "старые части. Предупреждение - когда свободно меньше минимума плюс %1 ГБ.")
                                     .arg(kWarnMarginGb));

    spaceNote->setWordWrap(true);
    spaceForm->addRow(QStringLiteral("Минимум:"), m_minFreeGb);
    spaceForm->addRow(spaceNote);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    m_buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Отмена"));

    auto *layout = new QVBoxLayout(this);

    layout->addWidget(m_temp);
    layout->addWidget(m_folder);
    layout->addWidget(m_folderBox);
    layout->addWidget(spaceBox);
    layout->addWidget(m_buttons);

    connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_browse, &QPushButton::clicked, this, &RecordingDialog::browse);
    connect(m_temp, &QRadioButton::toggled, this, &RecordingDialog::updateControls);
    connect(m_limitRing, &QRadioButton::toggled, this, &RecordingDialog::updateControls);
    connect(m_path, &QLineEdit::textChanged, this, &RecordingDialog::updateControls);

    updateControls();
}

RecordingChoice RecordingDialog::choice() const
{
    RecordingChoice c;

    c.folder = m_folder->isChecked();
    c.path = QDir::fromNativeSeparators(m_path->text().trimmed());
    c.periodMinutes = m_period->currentData().toInt();
    c.partMb = m_partMb->value();
    c.ring = m_limitRing->isChecked();
    c.ringGb = m_ringGb->value();
    c.ringDays = m_ringDays->value();
    c.minFreeGb = m_minFreeGb->value();

    return c;
}

ArchiveFolderOptions RecordingDialog::options(const RecordingChoice &choice)
{
    ArchiveFolderOptions o;

    o.folder = choice.path;
    o.prefix = QStringLiteral("unimon");
    o.partSeconds = choice.periodMinutes * 60;
    o.maxPartBytes = choice.partMb * kMiB;
    o.limit = choice.ring ? ArchiveLimit::Ring : ArchiveLimit::Stop;
    o.ringMaxBytes = choice.ringGb * kGiB;
    o.ringMaxDays = choice.ringDays;
    o.minFreeBytes = choice.minFreeGb * kGiB;
    o.warnFreeBytes = o.minFreeBytes + kWarnMarginGb * kGiB;

    return o;
}

void RecordingDialog::updateControls()
{
    const bool folder = m_folder->isChecked();

    m_folderBox->setEnabled(folder);
    m_ringGb->setEnabled(folder && m_limitRing->isChecked());
    m_ringDays->setEnabled(folder && m_limitRing->isChecked());

    /* В папку без папки писать некуда. */
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(!folder || !m_path->text().trimmed().isEmpty());
}

void RecordingDialog::browse()
{
    const QString start = m_path->text().trimmed();
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Папка архива"), start);

    if (!dir.isEmpty()) {
        m_path->setText(QDir::toNativeSeparators(dir));
    }
}

} // namespace um
