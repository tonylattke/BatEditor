#include "PreferencesDialog.h"
#include "ClaudeCli.h"
#include "ShellIntegration.h"

#include "Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QGroupBox>
#include <QLabel>
#include <QSpinBox>
#include <QVBoxLayout>

namespace {

QGroupBox *group(const QString &title, QFormLayout **form, QWidget *parent)
{
    auto *box = new QGroupBox(title, parent);
    *form = new QFormLayout(box);
    (*form)->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    (*form)->setHorizontalSpacing(14);
    (*form)->setVerticalSpacing(8);
    return box;
}

QLabel *hint(const QString &text, QWidget *parent)
{
    auto *l = new QLabel(text, parent);
    l->setWordWrap(true);
    QPalette p = l->palette();
    p.setColor(QPalette::WindowText, Theme::colors().muted);
    l->setPalette(p);
    return l;
}

} // namespace

PreferencesDialog::PreferencesDialog(const Values &values, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Preferencias"));
    setMinimumWidth(460);

    // --- General ---
    QFormLayout *general = nullptr;
    auto *generalBox = group(tr("General"), &general, this);
    m_language = new QComboBox(generalBox);
    m_language->addItem(I18n::displayName(I18n::Language::English), int(I18n::Language::English));
    m_language->addItem(I18n::displayName(I18n::Language::Spanish), int(I18n::Language::Spanish));
    m_language->setCurrentIndex(m_language->findData(int(values.language)));
    general->addRow(tr("Idioma"), m_language);
    general->addRow(QString(), hint(tr("El cambio de idioma se aplica al reiniciar BatCode."), generalBox));

    // --- Editor ---
    QFormLayout *editor = nullptr;
    auto *editorBox = group(tr("Editor"), &editor, this);
    m_fontSize = new QSpinBox(editorBox);
    m_fontSize->setRange(6, 48);
    m_fontSize->setSuffix(tr(" pt"));
    m_fontSize->setValue(values.fontSize);
    m_indent = new QSpinBox(editorBox);
    m_indent->setRange(1, 16);
    m_indent->setSuffix(tr(" espacios"));
    m_indent->setValue(values.indentWidth);
    m_wordWrap = new QCheckBox(tr("Ajustar las líneas largas al ancho de la ventana"), editorBox);
    m_wordWrap->setChecked(values.wordWrap);
    m_lineNumbers = new QCheckBox(tr("Mostrar los números de línea"), editorBox);
    m_lineNumbers->setChecked(values.lineNumbers);
    m_minimap = new QCheckBox(tr("Mostrar el minimapa"), editorBox);
    m_minimap->setChecked(values.minimap);
    m_autoClose = new QCheckBox(tr("Cerrar automáticamente paréntesis, comillas y etiquetas"), editorBox);
    m_autoClose->setChecked(values.autoClose);
    m_wordCompletion = new QCheckBox(tr("Sugerir palabras del proyecto al escribir"), editorBox);
    m_wordCompletion->setChecked(values.wordCompletion);
    editor->addRow(tr("Tamaño de fuente"), m_fontSize);
    editor->addRow(tr("Sangría"), m_indent);
    editor->addRow(QString(), m_wordWrap);
    editor->addRow(QString(), m_lineNumbers);
    editor->addRow(QString(), m_minimap);
    editor->addRow(QString(), m_autoClose);
    editor->addRow(QString(), m_wordCompletion);
    if (ShellIntegration::isSupported()) {
        m_shellIntegration = new QCheckBox(tr("Mostrar «Abrir con BatCode» en el menú contextual del Explorador"), editorBox);
        m_shellIntegration->setToolTip(tr("Añade BatCode al clic derecho de archivos y carpetas y a «Abrir con» "
                                          "(solo para tu usuario; no necesita permisos de administrador)."));
        m_shellIntegration->setChecked(values.shellIntegration);
        editor->addRow(QString(), m_shellIntegration);
    }

    // --- Git ---
    QFormLayout *git = nullptr;
    auto *gitBox = group(tr("Git"), &git, this);
    m_pull = new QComboBox(gitBox);
    for (const char *c : {"pull", "pull --ff-only", "pull --rebase", "pull --rebase --autostash"})
        m_pull->addItem(QStringLiteral("git ") + QLatin1String(c), QString::fromLatin1(c));
    m_pull->setCurrentIndex(qMax(0, m_pull->findData(values.pullCommand)));
    m_push = new QComboBox(gitBox);
    for (const char *c : {"push", "push --follow-tags"})
        m_push->addItem(QStringLiteral("git ") + QLatin1String(c), QString::fromLatin1(c));
    m_push->setCurrentIndex(qMax(0, m_push->findData(values.pushCommand)));
    git->addRow(tr("Botón Pull"), m_pull);
    git->addRow(tr("Botón Push"), m_push);

    // --- Claude ---
    QFormLayout *claude = nullptr;
    auto *claudeBox = group(tr("Chat con Claude"), &claude, this);
    m_claudePath = new QLineEdit(values.claudePath, claudeBox);
    const QString detected = ClaudeCli::executable();
    m_claudePath->setPlaceholderText(detected.isEmpty() ? tr("No encontrado: se buscará en el PATH y en ~/.local/bin")
                                                        : tr("Automático: %1").arg(detected));
    auto *browse = new QPushButton(tr("Examinar…"), claudeBox);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getOpenFileName(this, tr("Ejecutable de Claude Code"), m_claudePath->text());
        if (!file.isEmpty())
            m_claudePath->setText(file);
    });
    auto *pathRow = new QHBoxLayout;
    pathRow->addWidget(m_claudePath, 1);
    pathRow->addWidget(browse);
    claude->addRow(tr("Claude Code"), pathRow);
    claude->addRow(QString(), hint(tr("Déjalo vacío para usar el «claude» instalado por build.sh / build.bat."), claudeBox));

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    layout->addWidget(generalBox);
    layout->addWidget(editorBox);
    layout->addWidget(gitBox);
    layout->addWidget(claudeBox);
    layout->addStretch(1);
    layout->addWidget(buttons);
}

PreferencesDialog::Values PreferencesDialog::values() const
{
    Values v;
    v.language = I18n::Language(m_language->currentData().toInt());
    v.fontSize = m_fontSize->value();
    v.indentWidth = m_indent->value();
    v.wordWrap = m_wordWrap->isChecked();
    v.lineNumbers = m_lineNumbers->isChecked();
    v.minimap = m_minimap->isChecked();
    v.autoClose = m_autoClose->isChecked();
    v.wordCompletion = m_wordCompletion->isChecked();
    v.shellIntegration = m_shellIntegration && m_shellIntegration->isChecked();
    v.pullCommand = m_pull->currentData().toString();
    v.pushCommand = m_push->currentData().toString();
    v.claudePath = m_claudePath->text().trimmed();
    return v;
}
