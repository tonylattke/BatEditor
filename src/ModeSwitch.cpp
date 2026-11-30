#include "ModeSwitch.h"

#include "Theme.h"

#include <QButtonGroup>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QSizePolicy>
#include <QToolButton>

ModeSwitch::ModeSwitch(QWidget *parent)
    : QWidget(parent)
    , m_editor(new QToolButton(this))
    , m_git(new QToolButton(this))
{
    const Theme::Colors &c = Theme::colors();
    m_editor->setText(tr("✎  Editor"));
    m_editor->setToolTip(tr("Modo editor de texto (Ctrl+Shift+Tab)"));
    m_git->setText(tr("⎇  Git"));
    m_git->setToolTip(tr("Modo Git (Ctrl+Shift+Tab)"));

    auto *group = new QButtonGroup(this);
    group->setExclusive(true);
    const int barHeight = QFontMetrics(m_editor->font()).height() + 10;
    for (QToolButton *b : {m_editor, m_git}) {
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setMinimumWidth(84);
        b->setFixedHeight(barHeight);
        b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        group->addButton(b);
    }
    m_editor->setChecked(true);

    // Pastilla segmentada: misma altura en ambos estados (sin negrita al marcar, que desalineaba los segmentos)
    const QString base = QStringLiteral(
        "QToolButton { background:%1; color:%2; border:1px solid %3; padding:2px 12px; margin:0; }"
        "QToolButton:hover { color:%4; }"
        "QToolButton:checked { background:%5; color:%6; border-color:%5; }");
    const QString style = base.arg(c.backgroundAlt.name(), c.muted.name(), c.border.name(), c.foreground.name(),
                                   c.accent.name(), c.background.name());
    m_editor->setStyleSheet(style + QStringLiteral("QToolButton { border-top-left-radius:4px; border-bottom-left-radius:4px; border-right:none; }"));
    m_git->setStyleSheet(style
                         + QStringLiteral("QToolButton { border-top-right-radius:4px; border-bottom-right-radius:4px; "
                                          "margin-left:-1px; }"));

    connect(m_editor, &QToolButton::clicked, this, [this] { setMode(Editor); });
    connect(m_git, &QToolButton::clicked, this, [this] { setMode(Git); });

    setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 8, 0);
    layout->setSpacing(0);
    layout->addWidget(m_editor, 0, Qt::AlignVCenter);
    layout->addWidget(m_git, 0, Qt::AlignVCenter);
}

void ModeSwitch::setMode(Mode mode)
{
    m_editor->setChecked(mode == Editor);
    m_git->setChecked(mode == Git);
    if (mode == m_mode)
        return;
    m_mode = mode;
    Q_EMIT modeChanged(mode);
}
