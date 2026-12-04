#include "ChatPanel.h"

#include "BatCodeMcpServer.h"
#include "DiffHighlighter.h"
#include "Theme.h"

#include <QAbstractTextDocumentLayout>
#include <QActionGroup>
#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QLocale>
#include <QTextBlock>
#include <QTextCursor>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabBar>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <QDateTime>
#include <QUrl>
#include <QPixmap>
#include <QMimeData>
#include <QImage>
#include <QDropEvent>
#include <QBuffer>

#include <cmath>

// ---------------------------------------------------------------------------
// Piezas de la conversación
// ---------------------------------------------------------------------------

// Texto Markdown de solo lectura que crece con su contenido (sin barra propia)
class ChatMarkdown : public QTextBrowser
{
public:
    explicit ChatMarkdown(QWidget *parent = nullptr)
        : QTextBrowser(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setOpenExternalLinks(true);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setTextInteractionFlags(Qt::TextBrowserInteraction | Qt::TextSelectableByKeyboard);
        viewport()->setAutoFillBackground(false);
        setStyleSheet(QStringLiteral("QTextBrowser { background: transparent; }"));
        document()->setDocumentMargin(2);
        setFixedHeight(24);
    }

    void setContent(const QString &text, bool plain = false)
    {
        m_text = text;
        if (plain)
            setPlainText(text);
        else
            setMarkdown(text);
        // Los bloques de código del Markdown, en la fuente del editor
        const QFont code = Theme::editorFont(9);
        for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
            if (!b.blockFormat().nonBreakableLines())
                continue;
            QTextCursor c(b);
            c.select(QTextCursor::BlockUnderCursor);
            QTextCharFormat f;
            f.setFont(code);
            c.mergeCharFormat(f);
        }
        fit();
    }
    QString content() const { return m_text; }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QTextBrowser::resizeEvent(event);
        if (event->size().width() != event->oldSize().width())
            fit();
    }
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }

private:
    void fit()
    {
        document()->setTextWidth(viewport()->width() > 20 ? viewport()->width() : 300);
        const int h = int(std::ceil(document()->size().height())) + 4;
        if (h != height())
            setFixedHeight(h);
    }
    QString m_text;
};

// Fila plegable de una herramienta: «▸ Leer  src/x.cpp   ✓»
class ChatToolRow : public QFrame
{
public:
    ChatToolRow(const QString &title, const QString &subtitle, QWidget *parent = nullptr)
        : QFrame(parent)
    {
        setObjectName(QStringLiteral("chatTool"));
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);
        auto *row = new QHBoxLayout;
        row->setSpacing(6);
        m_header = new QPushButton(this);
        m_header->setObjectName(QStringLiteral("chatToolHeader"));
        m_header->setFlat(true);
        m_header->setCursor(Qt::PointingHandCursor);
        m_header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_title = title;
        m_subtitle = subtitle;
        m_state = new QLabel(this);
        m_state->setObjectName(QStringLiteral("chatMuted"));
        row->addWidget(m_header, 1);
        row->addWidget(m_state);
        layout->addLayout(row);
        m_body = new QWidget(this);
        m_bodyLayout = new QVBoxLayout(m_body);
        m_bodyLayout->setContentsMargins(16, 0, 0, 4);
        m_bodyLayout->setSpacing(4);
        m_body->hide();
        layout->addWidget(m_body);
        connect(m_header, &QPushButton::clicked, this, [this] {
            m_body->setVisible(!m_body->isVisible());
            updateHeader();
        });
        updateHeader();
    }

    void setDetail(const QString &text, bool diff)
    {
        if (text.isEmpty())
            return;
        if (!m_detail) {
            m_detail = makeText();
            m_bodyLayout->insertWidget(0, m_detail);
        }
        setText(m_detail, text);
        if (diff && !m_highlighter)
            m_highlighter = new DiffHighlighter(m_detail->document());
        updateHeader();
    }
    void setResult(const QString &text, bool isError)
    {
        m_done = true;
        m_error = isError;
        m_state->setText(isError ? QStringLiteral("✗") : QStringLiteral("✓"));
        m_state->setStyleSheet(QStringLiteral("color:%1;").arg((isError ? Theme::colors().removed : Theme::colors().added).name()));
        if (!text.trimmed().isEmpty()) {
            if (!m_result) {
                m_result = makeText();
                m_bodyLayout->addWidget(m_result);
            }
            setText(m_result, text.size() > 20000 ? text.left(20000) + QStringLiteral("\n…") : text);
        }
        updateHeader();
    }
    void setRunning()
    {
        m_state->setText(QStringLiteral("…"));
    }
    void setTitleText(const QString &title)
    {
        m_title = title;
        updateHeader();
    }
    void expand(bool on)
    {
        m_body->setVisible(on);
        updateHeader();
    }

private:
    QPlainTextEdit *makeText()
    {
        auto *t = new QPlainTextEdit(m_body);
        t->setReadOnly(true);
        t->setFont(Theme::editorFont(9));
        t->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        t->setObjectName(QStringLiteral("chatCode"));
        return t;
    }
    static void setText(QPlainTextEdit *t, const QString &text)
    {
        t->setPlainText(text);
        const int lines = qBound(1, int(text.count(QLatin1Char('\n'))) + 1, 16);
        t->setFixedHeight(lines * t->fontMetrics().lineSpacing() + 12);
    }
    void updateHeader()
    {
        const bool expandable = m_detail || m_result;
        const QString arrow = expandable ? (m_body->isVisible() ? QStringLiteral("▾ ") : QStringLiteral("▸ ")) : QStringLiteral("  ");
        m_header->setText(arrow + m_title + (m_subtitle.isEmpty() ? QString() : QStringLiteral("  ") + m_subtitle));
        m_header->setToolTip(m_subtitle);
    }

    QPushButton *m_header;
    QLabel *m_state;
    QWidget *m_body;
    QVBoxLayout *m_bodyLayout;
    QPlainTextEdit *m_detail = nullptr;
    QPlainTextEdit *m_result = nullptr;
    DiffHighlighter *m_highlighter = nullptr;
    QString m_title;
    QString m_subtitle;
    bool m_done = false;
    bool m_error = false;
};

namespace {

const char *kEditTools[] = {"Edit", "MultiEdit", "Write", "NotebookEdit"};

bool isEditTool(const QString &name)
{
    for (const char *t : kEditTools)
        if (name == QLatin1String(t))
            return true;
    return false;
}

QString effortLabel(const QString &effort)
{
    if (effort == QLatin1String("low"))
        return ChatView::tr("Bajo");
    if (effort == QLatin1String("medium"))
        return ChatView::tr("Medio");
    if (effort == QLatin1String("high"))
        return ChatView::tr("Alto");
    if (effort == QLatin1String("xhigh"))
        return ChatView::tr("Muy alto");
    if (effort == QLatin1String("max"))
        return ChatView::tr("Máximo");
    return ChatView::tr("Por defecto");
}

// "claude-sonnet-5-5-20261001" -> "Sonnet 5.5"; alias conocidos -> nombre comercial
QString prettyModel(const QString &model)
{
    static const QHash<QString, QString> aliases{
        {QStringLiteral("opus"), QStringLiteral("Opus 5.5")},
        {QStringLiteral("sonnet"), QStringLiteral("Sonnet 5.5")},
        {QStringLiteral("haiku"), QStringLiteral("Haiku 5.5")},
        {QStringLiteral("fable"), QStringLiteral("Fable 5.2")},
        {QStringLiteral("opusplan"), QStringLiteral("Opus Plan")},
        {QStringLiteral("opus[1m]"), QStringLiteral("Opus 5.5 (1M)")},
        {QStringLiteral("sonnet[1m]"), QStringLiteral("Sonnet 5.5 (1M)")},
    };
    if (aliases.contains(model))
        return aliases.value(model);
    QString m = model;
    QString suffix;
    if (m.endsWith(QLatin1String("[1m]"))) {
        m.chop(4);
        suffix = QStringLiteral(" (1M)");
    }
    if (!m.startsWith(QLatin1String("claude-")))
        return model;
    QStringList parts = m.mid(7).split(QLatin1Char('-'), Qt::SkipEmptyParts);
    if (!parts.isEmpty() && parts.last().size() == 8)
        parts.removeLast();   // fecha
    if (parts.isEmpty())
        return model;
    QString name = parts.takeFirst();
    name[0] = name[0].toUpper();
    return parts.isEmpty() ? name + suffix : name + QLatin1Char(' ') + parts.join(QLatin1Char('.')) + suffix;
}

// Recorta textos largos para no inflar el historial guardado
QJsonValue trimJson(const QJsonValue &v, int max = 4000)
{
    if (v.isString()) {
        const QString s = v.toString();
        return s.size() > max ? QJsonValue(s.left(max) + QStringLiteral("\n…")) : v;
    }
    if (v.isObject()) {
        QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it)
            it.value() = trimJson(it.value(), max);
        return o;
    }
    if (v.isArray()) {
        QJsonArray a = v.toArray();
        for (int i = 0; i < a.size(); ++i)
            a[i] = trimJson(a[i], max);
        return a;
    }
    return v;
}

QString diffFor(const QString &tool, const QJsonObject &input)
{
    auto block = [](const QString &oldText, const QString &newText) {
        QString out = QStringLiteral("@@\n");
        if (!oldText.isEmpty())
            for (const QString &l : oldText.split(QLatin1Char('\n')))
                out += QLatin1Char('-') + l + QLatin1Char('\n');
        for (const QString &l : newText.split(QLatin1Char('\n')))
            out += QLatin1Char('+') + l + QLatin1Char('\n');
        return out;
    };
    if (tool == QLatin1String("Edit"))
        return block(input.value(QStringLiteral("old_string")).toString(), input.value(QStringLiteral("new_string")).toString());
    if (tool == QLatin1String("MultiEdit")) {
        QString out;
        for (const QJsonValue &e : input.value(QStringLiteral("edits")).toArray())
            out += block(e.toObject().value(QStringLiteral("old_string")).toString(),
                         e.toObject().value(QStringLiteral("new_string")).toString());
        return out;
    }
    if (tool == QLatin1String("Write")) {
        QString content = input.value(QStringLiteral("content")).toString();
        const QStringList lines = content.split(QLatin1Char('\n'));
        if (lines.size() > 400)
            content = QStringList(lines.mid(0, 400)).join(QLatin1Char('\n')) + QStringLiteral("\n…");
        return block(QString(), content);
    }
    return QString();
}

QLabel *mutedLabel(const QString &text, QWidget *parent)
{
    auto *l = new QLabel(text, parent);
    l->setObjectName(QStringLiteral("chatMuted"));
    l->setWordWrap(true);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return l;
}

QString compactJson(const QJsonObject &o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Indented)).trimmed();
}

QString formatTokens(qint64 n)
{
    if (n >= 1000000)
        return QString::number(n / 1000000.0, 'f', 1) + QLatin1Char('M');
    if (n >= 1000)
        return QString::number(n / 1000.0, 'f', 1) + QLatin1Char('k');
    return QString::number(n);
}

} // namespace

// ---------------------------------------------------------------------------
// ChatView
// ---------------------------------------------------------------------------

ChatView::ChatView(const Environment &env, const QJsonObject &record, QWidget *parent)
    : QWidget(parent)
    , m_env(env)
    , m_session(new ClaudeSession(this))
{
    QSettings settings;
    m_id = record.value(QStringLiteral("id")).toString();
    if (m_id.isEmpty())
        m_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_title = record.value(QStringLiteral("title")).toString(tr("Nuevo chat"));
    m_customTitle = record.value(QStringLiteral("customTitle")).toBool();
    m_created = QDateTime::fromString(record.value(QStringLiteral("created")).toString(), Qt::ISODate);
    if (!m_created.isValid())
        m_created = QDateTime::currentDateTime();
    const QString mode = record.value(QStringLiteral("mode")).toString(settings.value(QStringLiteral("chat/mode"), QStringLiteral("agent")).toString());
    m_mode = mode == QLatin1String("ask") ? ClaudeSession::Mode::Ask
             : mode == QLatin1String("plan") ? ClaudeSession::Mode::Plan
                                             : ClaudeSession::Mode::Agent;
    m_model = record.contains(QStringLiteral("model")) ? record.value(QStringLiteral("model")).toString()
                                                       : settings.value(QStringLiteral("chat/model")).toString();
    m_effort = record.contains(QStringLiteral("effort")) ? record.value(QStringLiteral("effort")).toString()
                                                         : settings.value(QStringLiteral("chat/effort"), QStringLiteral("medium")).toString();
    m_autoContext = record.value(QStringLiteral("autoContext")).toBool(settings.value(QStringLiteral("chat/autoContext"), true).toBool());
    for (const QJsonValue &v : record.value(QStringLiteral("alwaysAllow")).toArray())
        m_alwaysAllow << v.toString();
    m_session->setSession(record.value(QStringLiteral("sessionId")).toString(), record.value(QStringLiteral("hasHistory")).toBool());

    buildUi();
    for (const QJsonValue &v : record.value(QStringLiteral("items")).toArray())
        addItem(v.toObject(), true);
    m_emptyHint->setVisible(m_items.isEmpty());

    connect(m_session, &ClaudeSession::textDelta, this, &ChatView::onTextDelta);
    connect(m_session, &ClaudeSession::thinkingDelta, this, &ChatView::onThinkingDelta);
    connect(m_session, &ClaudeSession::assistantMessage, this, &ChatView::onAssistantMessage);
    connect(m_session, &ClaudeSession::toolResult, this, &ChatView::onToolResult);
    connect(m_session, &ClaudeSession::permissionRequested, this, &ChatView::onPermission);
    connect(m_session, &ClaudeSession::permissionCancelled, this, &ChatView::removeCard);
    connect(m_session, &ClaudeSession::turnFinished, this, &ChatView::onTurnFinished);
    connect(m_session, &ClaudeSession::failed, this, &ChatView::onFailed);
    connect(m_session, &ClaudeSession::statusMessage, this, [this](const QString &text) {
        m_busyLabel->setText(text);
    });
    connect(m_session, &ClaudeSession::modelsReceived, this, &ChatView::modelsReceived);
    connect(m_session, &ClaudeSession::initialized, this, [this](const QJsonObject &init) {
        m_activeModel = init.value(QStringLiteral("model")).toString();
        updateModelButton();
        Q_EMIT mcpStatusChanged(init.value(QStringLiteral("mcp_servers")).toArray());
    });
    connect(m_session, &ClaudeSession::busyChanged, this, [this](bool busy) {
        m_sendButton->setText(busy ? QStringLiteral("■") : QStringLiteral("↑"));
        m_sendButton->setToolTip(busy ? tr("Detener (Esc)") : tr("Enviar (Enter)"));
        m_busyLabel->setVisible(busy);
        if (busy) {
            m_busyTick = 0;
            m_busyLabel->setText(tr("Claude está trabajando"));
            m_busyTimer->start();
        } else {
            m_busyTimer->stop();
        }
        Q_EMIT busyChanged(busy);
    });
}

ChatView::~ChatView()
{
    m_session->disconnect(this);
}

void ChatView::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list = new QWidget(m_scroll);
    m_list->setObjectName(QStringLiteral("chatList"));
    m_listLayout = new QVBoxLayout(m_list);
    m_listLayout->setContentsMargins(12, 10, 12, 10);
    m_listLayout->setSpacing(8);
    m_emptyHint = mutedLabel(tr("Pregunta sobre el proyecto, pide cambios o planifica una tarea.\n"
                                "Claude ve el archivo activo y tu selección, y trabaja en la carpeta abierta."),
                             m_list);
    m_emptyHint->setAlignment(Qt::AlignCenter);
    m_emptyHint->setContentsMargins(0, 40, 0, 0);
    m_listLayout->addWidget(m_emptyHint);
    m_listLayout->addStretch(1);
    m_scroll->setWidget(m_list);
    layout->addWidget(m_scroll, 1);

    // Caja de entrada
    auto *composer = new QFrame(this);
    composer->setObjectName(QStringLiteral("chatComposer"));
    auto *cl = new QVBoxLayout(composer);
    cl->setContentsMargins(8, 6, 8, 6);
    cl->setSpacing(4);
    m_contextChip = new QLabel(composer);
    m_contextChip->setObjectName(QStringLiteral("chatChip"));
    m_contextChip->hide();
    cl->addWidget(m_contextChip, 0, Qt::AlignLeft);
    m_attachBar = new QWidget(composer);
    auto *attachLayout = new QHBoxLayout(m_attachBar);
    attachLayout->setContentsMargins(0, 0, 0, 0);
    attachLayout->setSpacing(4);
    m_attachBar->hide();
    cl->addWidget(m_attachBar);
    m_input = new QPlainTextEdit(composer);
    m_input->setObjectName(QStringLiteral("chatInput"));
    m_input->setPlaceholderText(tr("Pregunta, pide cambios o planifica… (Enter envía, Mayús+Enter nueva línea)"));
    m_input->setTabChangesFocus(true);
    m_input->installEventFilter(this);
    m_input->viewport()->installEventFilter(this);   // soltar archivos = adjuntarlos
    auto fitInput = [this] {
        const int lines = qBound(2, int(m_input->document()->size().height()), 10);
        m_input->setFixedHeight(lines * m_input->fontMetrics().lineSpacing() + 12);
    };
    connect(m_input->document(), &QTextDocument::contentsChanged, this, fitInput);
    fitInput();
    cl->addWidget(m_input);

    auto *row = new QHBoxLayout;
    row->setSpacing(4);
    auto pill = [composer](const QString &text) {
        auto *b = new QToolButton(composer);
        b->setObjectName(QStringLiteral("chatPill"));
        b->setText(text);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolButtonStyle(Qt::ToolButtonTextOnly);
        return b;
    };
    m_modeButton = pill(QString());
    m_modeButton->setPopupMode(QToolButton::InstantPopup);
    auto *modeMenu = new QMenu(m_modeButton);
    const struct { ClaudeSession::Mode mode; QString text; } modes[] = {
        {ClaudeSession::Mode::Agent, tr("∞  Agent — edita archivos y ejecuta comandos (pide permiso)")},
        {ClaudeSession::Mode::Ask, tr("?  Ask — solo lee y responde, sin cambios")},
        {ClaudeSession::Mode::Plan, tr("☰  Plan — investiga y propone un plan antes de tocar nada")},
    };
    for (const auto &m : modes) {
        const ClaudeSession::Mode mode = m.mode;
        modeMenu->addAction(m.text, this, [this, mode] { setMode(mode); });
    }
    m_modeButton->setMenu(modeMenu);
    m_modeButton->setToolTip(tr("Modo de trabajo (Mayús+Tab cambia de modo)"));

    m_modelButton = pill(QString());
    m_modelButton->setPopupMode(QToolButton::InstantPopup);
    connect(m_modelButton, &QToolButton::pressed, this, [this] {
        QMenu *menu = buildModelMenu();
        menu->exec(m_modelButton->mapToGlobal(QPoint(0, -menu->sizeHint().height())));
        menu->deleteLater();
        m_modelButton->setDown(false);
    });
    m_modelButton->setToolTip(tr("Modelo, esfuerzo y contexto"));

    m_busyLabel = mutedLabel(QString(), composer);
    m_busyLabel->setWordWrap(false);
    m_busyLabel->hide();
    m_busyTimer = new QTimer(this);
    m_busyTimer->setInterval(400);
    connect(m_busyTimer, &QTimer::timeout, this, [this] {
        m_busyTick = (m_busyTick + 1) % 4;
        QString t = m_busyLabel->text();
        while (t.endsWith(QLatin1Char('.')))
            t.chop(1);
        m_busyLabel->setText(t + QString(m_busyTick, QLatin1Char('.')));
    });

    m_attachButton = pill(QStringLiteral("@"));
    m_attachButton->setToolTip(tr("Mencionar archivos del proyecto"));
    connect(m_attachButton, &QToolButton::clicked, this, [this] {
        const QStringList files = QFileDialog::getOpenFileNames(this, tr("Mencionar archivos"), m_env.projectRoot);
        for (const QString &f : files)
            m_input->insertPlainText(QLatin1Char('@') + relativePath(f) + QLatin1Char(' '));
        m_input->setFocus();
    });

    m_fileButton = pill(QStringLiteral("📎"));
    m_fileButton->setToolTip(tr("Adjuntar archivos o imágenes (también puedes pegar una imagen con Ctrl+V o arrastrar archivos)"));
    connect(m_fileButton, &QToolButton::clicked, this, &ChatView::chooseAttachments);

    // Modo automático: lo que necesitaría tu permiso (comandos, web, MCP…) se permite solo
    m_autoApprove = QSettings().value(QStringLiteral("chat/autoApprove"), false).toBool();
    m_autoCheck = new QCheckBox(tr("Auto"), composer);
    m_autoCheck->setObjectName(QStringLiteral("chatAuto"));
    m_autoCheck->setCursor(Qt::PointingHandCursor);
    m_autoCheck->setChecked(m_autoApprove);
    m_autoCheck->setToolTip(tr("Modo automático: todo lo que necesite tu permiso (ejecutar comandos, usar la web, "
                               "servidores MCP, archivos fuera del proyecto…) se permite sin preguntar, y el agente "
                               "puede hacer cualquier cambio. El plan del modo Plan y las preguntas de Claude se "
                               "siguen mostrando."));
    connect(m_autoCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_autoApprove = on;
        QSettings().setValue(QStringLiteral("chat/autoApprove"), on);
    });

    m_contextButton = pill(QStringLiteral("◎"));
    m_contextButton->setCheckable(true);
    m_contextButton->setChecked(m_autoContext);
    m_contextButton->setToolTip(tr("Contexto automático: enviar el archivo activo y la selección con cada mensaje"));
    connect(m_contextButton, &QToolButton::toggled, this, [this](bool on) {
        m_autoContext = on;
        QSettings().setValue(QStringLiteral("chat/autoContext"), on);
        refreshContextChip();
    });

    m_sendButton = pill(QStringLiteral("↑"));
    m_sendButton->setObjectName(QStringLiteral("chatSend"));
    m_sendButton->setToolTip(tr("Enviar (Enter)"));
    connect(m_sendButton, &QToolButton::clicked, this, [this] {
        if (m_session->isBusy())
            m_session->interrupt();
        else
            sendCurrent();
    });

    row->addWidget(m_modeButton);
    row->addWidget(m_modelButton);
    row->addWidget(m_autoCheck);
    row->addStretch(1);
    row->addWidget(m_busyLabel);
    row->addWidget(m_fileButton);
    row->addWidget(m_attachButton);
    row->addWidget(m_contextButton);
    row->addWidget(m_sendButton);
    cl->addLayout(row);

    auto *composerHolder = new QWidget(this);
    auto *hl = new QVBoxLayout(composerHolder);
    hl->setContentsMargins(8, 4, 8, 8);
    hl->addWidget(composer);
    layout->addWidget(composerHolder);

    m_renderTimer = new QTimer(this);
    m_renderTimer->setSingleShot(true);
    m_renderTimer->setInterval(60);
    connect(m_renderTimer, &QTimer::timeout, this, [this] {
        if (m_liveText)
            m_liveText->setContent(m_liveBuffer);
        if (m_liveThinking)
            m_liveThinking->setDetail(m_thinkingBuffer, false);
        scrollToBottomSoon();
    });

    updateModeButton();
    updateModelButton();
    refreshContextChip();
}

// --- Adjuntos ----------------------------------------------------------------
// Las imágenes se envían a Claude como imagen (base64); los archivos de texto
// pequeños, con su contenido en el mensaje; el resto, por su ruta (Claude
// puede leerlos con la herramienta Read).
namespace {
constexpr qint64 kMaxInlineText = 256 * 1024;
constexpr qint64 kMaxImageBytes = 3700 * 1024;   // la API admite ~5 MB en base64
constexpr int kMaxImageSide = 1568;

bool isImageFile(const QString &path)
{
    static const QStringList ext = {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                    QStringLiteral("gif"), QStringLiteral("webp"), QStringLiteral("bmp")};
    return ext.contains(QFileInfo(path).suffix().toLower());
}

// Bloque de imagen para la API; si es muy grande o de un formato no admitido, se reescala/convierte
QJsonObject imageBlock(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.errorString();
        return {};
    }
    QByteArray data = file.readAll();
    const QString ext = QFileInfo(path).suffix().toLower();
    QString mediaType = ext == QLatin1String("png")   ? QStringLiteral("image/png")
                        : ext == QLatin1String("gif")  ? QStringLiteral("image/gif")
                        : ext == QLatin1String("webp") ? QStringLiteral("image/webp")
                        : (ext == QLatin1String("jpg") || ext == QLatin1String("jpeg")) ? QStringLiteral("image/jpeg")
                                                                                         : QString();
    QImage image;
    image.loadFromData(data);
    if (image.isNull() && mediaType.isEmpty()) {
        *error = QCoreApplication::translate("ChatView", "no es una imagen válida");
        return {};
    }
    const bool tooBig = data.size() > kMaxImageBytes || image.width() > kMaxImageSide || image.height() > kMaxImageSide;
    if (!image.isNull() && (tooBig || mediaType.isEmpty())) {
        if (image.width() > kMaxImageSide || image.height() > kMaxImageSide)
            image = image.scaled(kMaxImageSide, kMaxImageSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QBuffer buffer(&data);
        data.clear();
        buffer.open(QIODevice::WriteOnly);
        if (image.hasAlphaChannel()) {
            image.save(&buffer, "PNG");
            mediaType = QStringLiteral("image/png");
        }
        if (!image.hasAlphaChannel() || data.size() > kMaxImageBytes) {
            data.clear();
            buffer.seek(0);
            image.convertToFormat(QImage::Format_RGB32).save(&buffer, "JPEG", 85);
            mediaType = QStringLiteral("image/jpeg");
        }
    }
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                       {QStringLiteral("source"), QJsonObject{{QStringLiteral("type"), QStringLiteral("base64")},
                                                              {QStringLiteral("media_type"), mediaType},
                                                              {QStringLiteral("data"), QString::fromLatin1(data.toBase64())}}}};
}

// Contenido de un archivo de texto adjunto, o vacío si es binario o grande
QString inlineTextFile(const QString &path)
{
    QFile file(path);
    if (file.size() > kMaxInlineText || !file.open(QIODevice::ReadOnly))
        return QString();
    const QByteArray data = file.readAll();
    if (data.left(8000).contains('\0'))
        return QString();
    return QString::fromUtf8(data);
}
} // namespace

QString ChatView::attachmentsDir() const
{
    return m_env.storageDir + QStringLiteral("/attachments");
}

void ChatView::addAttachment(const QString &path)
{
    const QString absolute = QFileInfo(path).absoluteFilePath();
    if (!QFileInfo(absolute).isFile() || m_attachments.contains(absolute))
        return;
    m_attachments << absolute;
    rebuildAttachmentBar();
}

void ChatView::addAttachments(const QStringList &paths)
{
    for (const QString &p : paths)
        addAttachment(p);
    m_input->setFocus();
}

void ChatView::removeAttachment(const QString &path)
{
    m_attachments.removeAll(path);
    rebuildAttachmentBar();
}

void ChatView::clearAttachments()
{
    m_attachments.clear();
    rebuildAttachmentBar();
}

void ChatView::chooseAttachments()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Adjuntar archivos o imágenes"), m_env.projectRoot,
        tr("Todos los archivos (*);;Imágenes (*.png *.jpg *.jpeg *.gif *.webp *.bmp)"));
    addAttachments(files);
}

// Ctrl+V con una imagen en el portapapeles (captura de pantalla): se guarda como PNG y se adjunta
bool ChatView::pasteImageFromClipboard()
{
    const QMimeData *mime = QApplication::clipboard()->mimeData();
    if (!mime)
        return false;
    if (mime->hasUrls()) {
        QStringList files;
        for (const QUrl &url : mime->urls())
            if (url.isLocalFile() && QFileInfo(url.toLocalFile()).isFile())
                files << url.toLocalFile();
        if (!files.isEmpty()) {
            addAttachments(files);
            return true;
        }
    }
    if (!mime->hasImage())
        return false;
    const QImage image = qvariant_cast<QImage>(mime->imageData());
    if (image.isNull())
        return false;
    QDir().mkpath(attachmentsDir());
    const QString path = QStringLiteral("%1/imagen-%2.png")
                             .arg(attachmentsDir(), QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    if (!image.save(path, "PNG"))
        return false;
    addAttachment(path);
    return true;
}

void ChatView::rebuildAttachmentBar()
{
    QLayout *layout = m_attachBar->layout();
    while (QLayoutItem *item = layout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (const QString &path : std::as_const(m_attachments)) {
        auto *chip = new QFrame(m_attachBar);
        chip->setObjectName(QStringLiteral("chatAttach"));
        chip->setToolTip(QDir::toNativeSeparators(path));
        auto *cl = new QHBoxLayout(chip);
        cl->setContentsMargins(4, 2, 2, 2);
        cl->setSpacing(4);
        auto *icon = new QLabel(chip);
        if (isImageFile(path)) {
            const QPixmap pix(path);
            if (!pix.isNull())
                icon->setPixmap(pix.scaled(36, 36, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            else
                icon->setText(QStringLiteral("🖼"));
        } else {
            icon->setText(QStringLiteral("📄"));
        }
        cl->addWidget(icon);
        auto *name = new QLabel(chip);
        name->setObjectName(QStringLiteral("chatMuted"));
        name->setText(name->fontMetrics().elidedText(QFileInfo(path).fileName(), Qt::ElideMiddle, 160));
        cl->addWidget(name);
        auto *remove = new QToolButton(chip);
        remove->setObjectName(QStringLiteral("chatPill"));
        remove->setText(QStringLiteral("✕"));
        remove->setToolTip(tr("Quitar adjunto"));
        remove->setCursor(Qt::PointingHandCursor);
        connect(remove, &QToolButton::clicked, this, [this, path] { removeAttachment(path); });
        cl->addWidget(remove);
        static_cast<QHBoxLayout *>(layout)->addWidget(chip);
    }
    static_cast<QHBoxLayout *>(layout)->addStretch(1);
    m_attachBar->setVisible(!m_attachments.isEmpty());
}

bool ChatView::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_input->viewport()
        && (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove || event->type() == QEvent::Drop)) {
        auto *de = static_cast<QDropEvent *>(event);
        bool files = false;
        if (de->mimeData()->hasUrls())
            for (const QUrl &url : de->mimeData()->urls())
                files = files || url.isLocalFile();
        if (files) {
            de->acceptProposedAction();
            if (event->type() == QEvent::Drop) {
                QStringList paths;
                for (const QUrl &url : de->mimeData()->urls())
                    if (url.isLocalFile())
                        paths << url.toLocalFile();
                addAttachments(paths);
            }
            return true;
        }
    }
    if (watched == m_input && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if (ke->matches(QKeySequence::Paste) && pasteImageFromClipboard())
            return true;
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) && !(ke->modifiers() & Qt::ShiftModifier)) {
            if (!m_session->isBusy())
                sendCurrent();
            return true;
        }
        if (ke->key() == Qt::Key_Escape && m_session->isBusy()) {
            m_session->interrupt();
            return true;
        }
        if (ke->key() == Qt::Key_Backtab) {
            setMode(m_mode == ClaudeSession::Mode::Agent ? ClaudeSession::Mode::Plan
                    : m_mode == ClaudeSession::Mode::Plan ? ClaudeSession::Mode::Ask
                                                          : ClaudeSession::Mode::Agent);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ChatView::setTitle(const QString &title)
{
    m_title = title.trimmed().isEmpty() ? tr("Nuevo chat") : title.trimmed();
    m_customTitle = true;
    save();
    Q_EMIT titleChanged();
}

bool ChatView::isBusy() const
{
    return m_session->isBusy();
}

void ChatView::stop()
{
    m_session->stop();
}

void ChatView::focusInput()
{
    m_input->setFocus();
}

void ChatView::setModelList(const QJsonArray &models)
{
    m_models = models;
}

void ChatView::applyOptionsChange()
{
    if (!m_session->isBusy())
        m_session->stop();
}

QString ChatView::relativePath(const QString &path) const
{
    if (m_env.projectRoot.isEmpty() || path.isEmpty())
        return QDir::toNativeSeparators(path);
    const QString rel = QDir(m_env.projectRoot).relativeFilePath(path);
    return rel.startsWith(QLatin1String("..")) ? QDir::toNativeSeparators(path) : rel;
}

void ChatView::setMode(ClaudeSession::Mode mode)
{
    m_mode = mode;
    const char *names[] = {"ask", "agent", "plan"};
    QSettings().setValue(QStringLiteral("chat/mode"), QLatin1String(names[int(mode)]));
    // Plan <-> Agent se cambia en caliente; Ask necesita relanzar (al enviar el próximo mensaje)
    if (m_session->isRunning())
        m_session->switchMode(mode);
    updateModeButton();
    save();
}

void ChatView::updateModeButton()
{
    switch (m_mode) {
    case ClaudeSession::Mode::Agent:
        m_modeButton->setText(QStringLiteral("∞ Agent ⌄"));
        break;
    case ClaudeSession::Mode::Ask:
        m_modeButton->setText(QStringLiteral("? Ask ⌄"));
        break;
    case ClaudeSession::Mode::Plan:
        m_modeButton->setText(QStringLiteral("☰ Plan ⌄"));
        break;
    }
}

void ChatView::updateModelButton()
{
    QString name;
    if (!m_model.isEmpty()) {
        name = prettyModel(m_model);
        for (const QJsonValue &v : std::as_const(m_models)) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("value")).toString() == m_model && !o.value(QStringLiteral("displayName")).toString().isEmpty())
                name = o.value(QStringLiteral("displayName")).toString();
        }
    } else {
        name = m_activeModel.isEmpty() ? tr("Modelo por defecto") : prettyModel(m_activeModel);
    }
    m_modelButton->setText(QStringLiteral("%1 · %2 ⌄").arg(name, effortLabel(m_effort)));
}

QMenu *ChatView::buildModelMenu()
{
    auto *menu = new QMenu(this);
    auto *effortMenu = menu->addMenu(tr("Esfuerzo"));
    auto *effortGroup = new QActionGroup(effortMenu);
    for (const char *e : {"low", "medium", "high", "xhigh", "max", ""}) {
        const QString value = QLatin1String(e);
        QAction *a = effortMenu->addAction(effortLabel(value));
        a->setCheckable(true);
        a->setChecked(m_effort == value);
        effortGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, value] {
            m_effort = value;
            QSettings().setValue(QStringLiteral("chat/effort"), value);
            updateModelButton();
            save();
        });
    }
    auto *modelMenu = menu->addMenu(tr("Modelo"));
    auto *modelGroup = new QActionGroup(modelMenu);
    QList<QPair<QString, QString>> entries;
    if (!m_models.isEmpty()) {
        for (const QJsonValue &v : std::as_const(m_models)) {
            const QJsonObject o = v.toObject();
            QString value = o.value(QStringLiteral("value")).toString();
            if (value == QLatin1String("default"))
                value.clear();
            QString label = o.value(QStringLiteral("displayName")).toString(prettyModel(value));
            const QString desc = o.value(QStringLiteral("description")).toString();
            if (!desc.isEmpty())
                label += QStringLiteral("  —  ") + desc;
            entries.append({value, label});
        }
    } else {
        entries = {{QString(), tr("Por defecto (el de tu cuenta)")},
                   {QStringLiteral("opus"), QStringLiteral("Opus 5.5")},
                   {QStringLiteral("sonnet"), QStringLiteral("Sonnet 5.5")},
                   {QStringLiteral("haiku"), QStringLiteral("Haiku 5.5")},
                   {QStringLiteral("fable"), tr("Fable 5.2 (en Pro puede requerir créditos de uso)")},
                   {QStringLiteral("opusplan"), tr("Opus Plan (Opus para planificar, Sonnet para ejecutar)")},
                   {QStringLiteral("opus[1m]"), tr("Opus 5.5 con contexto de 1M")},
                   {QStringLiteral("sonnet[1m]"), tr("Sonnet 5.5 con contexto de 1M")}};
    }
    bool found = false;
    for (const auto &e : entries) {
        QAction *a = modelMenu->addAction(e.second);
        a->setCheckable(true);
        a->setChecked(m_model == e.first);
        found = found || m_model == e.first;
        modelGroup->addAction(a);
        const QString value = e.first;
        connect(a, &QAction::triggered, this, [this, value] {
            m_model = value;
            QSettings().setValue(QStringLiteral("chat/model"), value);
            updateModelButton();
            save();
        });
    }
    if (!found) {
        QAction *a = modelMenu->addAction(prettyModel(m_model));
        a->setCheckable(true);
        a->setChecked(true);
        modelGroup->addAction(a);
    }
    modelMenu->addSeparator();
    modelMenu->addAction(tr("Otro modelo…"), this, [this] {
        bool ok = false;
        const QString value = QInputDialog::getText(this, tr("Otro modelo"),
                                                    tr("Alias o nombre completo del modelo (p. ej. claude-opus-5-5):"),
                                                    QLineEdit::Normal, m_model, &ok).trimmed();
        if (!ok)
            return;
        m_model = value;
        QSettings().setValue(QStringLiteral("chat/model"), value);
        updateModelButton();
        save();
    });

    auto *contextMenu = menu->addMenu(tr("Contexto"));
    QAction *autoCtx = contextMenu->addAction(tr("Enviar el archivo activo y la selección"));
    autoCtx->setCheckable(true);
    autoCtx->setChecked(m_autoContext);
    connect(autoCtx, &QAction::toggled, m_contextButton, &QToolButton::setChecked);
    contextMenu->addAction(tr("Mencionar archivos…"), m_attachButton, &QToolButton::click);
    const QJsonArray tabs = m_env.host ? m_env.host->mcpWorkspace().value(QStringLiteral("tabs")).toArray() : QJsonArray();
    if (!tabs.isEmpty()) {
        auto *open = contextMenu->addMenu(tr("Mencionar un archivo abierto"));
        for (const QJsonValue &v : tabs) {
            const QString path = v.toObject().value(QStringLiteral("path")).toString();
            if (path.isEmpty())
                continue;
            open->addAction(relativePath(path), this, [this, path] {
                m_input->insertPlainText(QLatin1Char('@') + relativePath(path) + QLatin1Char(' '));
                m_input->setFocus();
            });
        }
    }
    return menu;
}

QString ChatView::contextBlock(QString *chip) const
{
    if (!m_env.host)
        return QString();
    const QJsonObject active = m_env.host->mcpActiveEditor();
    const QString path = active.value(QStringLiteral("path")).toString();
    if (path.isEmpty())
        return QString();
    const QString rel = relativePath(path);
    const QJsonObject sel = active.value(QStringLiteral("selection")).toObject();
    const QString selText = sel.value(QStringLiteral("text")).toString();
    QString block = QStringLiteral("<batcode_context>\nThe user is looking at `%1`").arg(rel);
    const QString lang = active.value(QStringLiteral("language")).toString();
    if (!lang.isEmpty())
        block += QStringLiteral(" (%1)").arg(lang);
    block += QStringLiteral(" in BatCode, cursor at line %1.").arg(active.value(QStringLiteral("cursor")).toObject().value(QStringLiteral("line")).toInt());
    if (active.value(QStringLiteral("unsaved")).toBool())
        block += QStringLiteral(" The file has unsaved changes (use mcp__batcode__get_editor_text to see them).");
    *chip = QFileInfo(path).fileName();
    if (!selText.isEmpty()) {
        const int a = sel.value(QStringLiteral("startLine")).toInt();
        const int b = sel.value(QStringLiteral("endLine")).toInt();
        block += QStringLiteral("\nSelected lines %1-%2:\n```\n%3\n```").arg(a).arg(b).arg(selText.size() > 20000 ? selText.left(20000) + QStringLiteral("\n…") : selText);
        *chip += a == b ? QStringLiteral(":%1").arg(a) : QStringLiteral(":%1-%2").arg(a).arg(b);
    }
    block += QStringLiteral("\n</batcode_context>");
    return block;
}

void ChatView::refreshContextChip()
{
    QString chip;
    if (m_autoContext)
        contextBlock(&chip);
    m_contextChip->setVisible(!chip.isEmpty());
    m_contextChip->setText(QStringLiteral("📎 ") + chip);
}

ClaudeSession::Options ChatView::sessionOptions() const
{
    ClaudeSession::Options o = m_env.baseOptions ? m_env.baseOptions() : ClaudeSession::Options();
    o.mode = m_mode;
    o.model = m_model;
    o.effort = m_effort;
    o.allowedTools << QStringLiteral("mcp__batcode") << m_alwaysAllow;
    return o;
}

void ChatView::sendCurrent()
{
    QString text = m_input->toPlainText().trimmed();
    if ((text.isEmpty() && m_attachments.isEmpty()) || m_session->isBusy())
        return;
    if (text.isEmpty())
        text = tr("Mira los archivos adjuntos.");
    if (ClaudeCli::executable().isEmpty()) {
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("error")},
                            {QStringLiteral("text"), tr("Claude Code no está instalado. Usa «Instalar Claude Code» en el aviso de arriba o ejecuta build.sh / build.bat.")}},
                false);
        Q_EMIT accountProblem(QString());
        return;
    }
    QString chip;
    const QString ctx = m_autoContext ? contextBlock(&chip) : QString();
    // Adjuntos: imágenes como bloques de imagen; texto pequeño en el mensaje; el resto por ruta
    QJsonArray blocks;
    QJsonArray attachedItems;
    QString attachedText;
    QStringList failed;
    for (const QString &path : std::as_const(m_attachments)) {
        const bool image = isImageFile(path);
        attachedItems.append(QJsonObject{{QStringLiteral("path"), path}, {QStringLiteral("image"), image}});
        if (image) {
            QString error;
            const QJsonObject block = imageBlock(path, &error);
            if (block.isEmpty())
                failed << QStringLiteral("%1 (%2)").arg(QFileInfo(path).fileName(), error);
            else
                blocks.append(block);
            continue;
        }
        const QString content = inlineTextFile(path);
        if (!content.isNull())
            attachedText += QStringLiteral("<archivo_adjunto ruta=\"%1\">\n%2\n</archivo_adjunto>\n\n")
                                .arg(QDir::toNativeSeparators(path), content);
        else
            attachedText += QStringLiteral("Archivo adjunto (binario o grande; léelo con la herramienta Read si lo necesitas): %1\n\n")
                                .arg(QDir::toNativeSeparators(path));
    }
    if (!failed.isEmpty())
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("error")},
                            {QStringLiteral("text"), tr("No se pudieron adjuntar: %1").arg(failed.join(QStringLiteral(", ")))}},
                false);
    clearAttachments();
    m_input->clear();
    QJsonObject userItem{{QStringLiteral("kind"), QStringLiteral("user")}, {QStringLiteral("text"), text}, {QStringLiteral("chip"), chip}};
    if (!attachedItems.isEmpty())
        userItem.insert(QStringLiteral("attachments"), attachedItems);
    addItem(userItem);
    if (!m_customTitle && m_items.size() <= 1) {
        QString t = text.simplified();
        if (t.size() > 40)
            t = t.left(38) + QStringLiteral("…");
        m_title = t;
        Q_EMIT titleChanged();
    }
    m_editedFiles.clear();
    m_turnStart = QDateTime::currentMSecsSinceEpoch();
    m_session->setOptions(sessionOptions());
    QString prompt = ctx.isEmpty() ? text : ctx + QStringLiteral("\n\n") + text;
    if (!attachedText.isEmpty())
        prompt = attachedText + prompt;
    m_session->send(prompt, blocks);
    scrollToBottomSoon(true);
    save();
}

// --- Construcción de la conversación ---------------------------------------

void ChatView::appendWidget(QWidget *w)
{
    m_emptyHint->hide();
    // La lista acaba en un estiramiento: lo nuevo va justo antes
    m_listLayout->insertWidget(m_listLayout->count() - 1, w);
    scrollToBottomSoon();
}

void ChatView::scrollToBottomSoon(bool force)
{
    QScrollBar *bar = m_scroll->verticalScrollBar();
    const bool atBottom = force || bar->value() >= bar->maximum() - 60;
    if (!atBottom)
        return;
    QTimer::singleShot(0, this, [this] {
        QScrollBar *b = m_scroll->verticalScrollBar();
        b->setValue(b->maximum());
    });
}

void ChatView::addItem(const QJsonObject &item, bool persist)
{
    if (persist)
        m_items.append(item);
    if (QWidget *w = createItemWidget(item))
        appendWidget(w);
}

QWidget *ChatView::createItemWidget(const QJsonObject &item)
{
    const QString kind = item.value(QStringLiteral("kind")).toString();
    const QString text = item.value(QStringLiteral("text")).toString();
    if (kind == QLatin1String("user")) {
        auto *frame = new QFrame(m_list);
        frame->setObjectName(QStringLiteral("chatUser"));
        auto *l = new QVBoxLayout(frame);
        l->setContentsMargins(10, 6, 10, 6);
        l->setSpacing(2);
        auto *md = new ChatMarkdown(frame);
        md->setContent(text, true);
        l->addWidget(md);
        const QString chip = item.value(QStringLiteral("chip")).toString();
        if (!chip.isEmpty())
            l->addWidget(mutedLabel(QStringLiteral("📎 ") + chip, frame));
        const QJsonArray attachments = item.value(QStringLiteral("attachments")).toArray();
        if (!attachments.isEmpty()) {
            auto *strip = new QWidget(frame);
            auto *sl = new QHBoxLayout(strip);
            sl->setContentsMargins(0, 2, 0, 0);
            sl->setSpacing(6);
            for (const QJsonValue &v : attachments) {
                const QString path = v.toObject().value(QStringLiteral("path")).toString();
                auto *label = new QLabel(strip);
                label->setToolTip(QDir::toNativeSeparators(path));
                const QPixmap pix = v.toObject().value(QStringLiteral("image")).toBool() ? QPixmap(path) : QPixmap();
                if (!pix.isNull()) {
                    label->setPixmap(pix.scaled(72, 72, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                } else {
                    label->setObjectName(QStringLiteral("chatChip"));
                    label->setText((v.toObject().value(QStringLiteral("image")).toBool() ? QStringLiteral("🖼 ") : QStringLiteral("📄 "))
                                   + QFileInfo(path).fileName());
                }
                sl->addWidget(label);
            }
            sl->addStretch(1);
            l->addWidget(strip);
        }
        return frame;
    }
    if (kind == QLatin1String("assistant")) {
        auto *md = new ChatMarkdown(m_list);
        md->setContent(text);
        return md;
    }
    if (kind == QLatin1String("thinking")) {
        auto *row = new ChatToolRow(tr("Pensamiento"), QString(), m_list);
        row->setDetail(text, false);
        return row;
    }
    if (kind == QLatin1String("tool")) {
        const QString name = item.value(QStringLiteral("name")).toString();
        const QJsonObject input = item.value(QStringLiteral("input")).toObject();
        QString title = name;
        QString subtitle;
        auto path = [&] { return relativePath(input.value(QStringLiteral("file_path")).toString(input.value(QStringLiteral("notebook_path")).toString())); };
        if (name == QLatin1String("Read")) {
            title = tr("Leer");
            subtitle = path();
        } else if (name == QLatin1String("Edit") || name == QLatin1String("MultiEdit")) {
            title = tr("Editar");
            subtitle = path();
        } else if (name == QLatin1String("Write")) {
            title = tr("Escribir");
            subtitle = path();
        } else if (name == QLatin1String("NotebookEdit")) {
            title = tr("Editar cuaderno");
            subtitle = path();
        } else if (name == QLatin1String("Bash")) {
            title = tr("Ejecutar");
            subtitle = input.value(QStringLiteral("command")).toString().section(QLatin1Char('\n'), 0, 0);
        } else if (name == QLatin1String("Grep")) {
            title = tr("Buscar");
            subtitle = input.value(QStringLiteral("pattern")).toString();
        } else if (name == QLatin1String("Glob")) {
            title = tr("Buscar archivos");
            subtitle = input.value(QStringLiteral("pattern")).toString();
        } else if (name == QLatin1String("WebFetch")) {
            title = tr("Abrir web");
            subtitle = input.value(QStringLiteral("url")).toString();
        } else if (name == QLatin1String("WebSearch")) {
            title = tr("Buscar en la web");
            subtitle = input.value(QStringLiteral("query")).toString();
        } else if (name == QLatin1String("Task") || name == QLatin1String("Agent")) {
            title = tr("Subagente");
            subtitle = input.value(QStringLiteral("description")).toString();
        } else if (name == QLatin1String("TodoWrite")) {
            title = tr("Lista de tareas");
        } else if (name.startsWith(QLatin1String("mcp__"))) {
            const QString server = name.section(QStringLiteral("__"), 1, 1);
            const QString toolName = name.section(QStringLiteral("__"), 2);
            title = server == QLatin1String("batcode") ? QStringLiteral("BatCode") : server;
            subtitle = toolName;
        }
        auto *row = new ChatToolRow(title, subtitle, m_list);
        if (isEditTool(name)) {
            row->setDetail(diffFor(name, input), true);
        } else if (name == QLatin1String("Bash")) {
            row->setDetail(QStringLiteral("$ ") + input.value(QStringLiteral("command")).toString(), false);
        } else if (name == QLatin1String("TodoWrite")) {
            QStringList lines;
            for (const QJsonValue &v : input.value(QStringLiteral("todos")).toArray()) {
                const QJsonObject t = v.toObject();
                const QString st = t.value(QStringLiteral("status")).toString();
                lines << (st == QLatin1String("completed") ? QStringLiteral("☑ ") : st == QLatin1String("in_progress") ? QStringLiteral("◐ ") : QStringLiteral("☐ "))
                             + t.value(QStringLiteral("content")).toString();
            }
            row->setDetail(lines.join(QLatin1Char('\n')), false);
            row->expand(true);
        } else if (!input.isEmpty() && name != QLatin1String("Read")) {
            row->setDetail(compactJson(input), false);
        }
        if (item.value(QStringLiteral("done")).toBool())
            row->setResult(item.value(QStringLiteral("result")).toString(), item.value(QStringLiteral("isError")).toBool());
        else
            row->setRunning();
        return row;
    }
    if (kind == QLatin1String("result")) {
        auto *l = mutedLabel(text, m_list);
        l->setAlignment(Qt::AlignRight);
        return l;
    }
    if (kind == QLatin1String("error")) {
        auto *l = new QLabel(text, m_list);
        l->setWordWrap(true);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        l->setStyleSheet(QStringLiteral("color:%1;").arg(Theme::colors().removed.name()));
        return l;
    }
    if (kind == QLatin1String("notice"))
        return mutedLabel(text, m_list);
    if (kind == QLatin1String("plan")) {
        auto *frame = new QFrame(m_list);
        frame->setObjectName(QStringLiteral("chatUser"));
        auto *l = new QVBoxLayout(frame);
        l->setContentsMargins(10, 6, 10, 6);
        l->addWidget(mutedLabel(item.value(QStringLiteral("state")).toString(), frame));
        auto *md = new ChatMarkdown(frame);
        md->setContent(text);
        l->addWidget(md);
        return frame;
    }
    return nullptr;
}

void ChatView::finalizeThinking()
{
    if (!m_liveThinking)
        return;
    m_liveThinking->setDetail(m_thinkingBuffer, false);
    m_liveThinking->setTitleText(tr("Pensamiento"));
    if (!m_thinkingBuffer.trimmed().isEmpty())
        m_items.append(QJsonObject{{QStringLiteral("kind"), QStringLiteral("thinking")}, {QStringLiteral("text"), m_thinkingBuffer}});
    m_liveThinking = nullptr;
    m_thinkingBuffer.clear();
}

void ChatView::finalizeText()
{
    if (!m_liveText)
        return;
    m_liveText->setContent(m_liveBuffer);
    if (!m_liveBuffer.trimmed().isEmpty())
        m_items.append(QJsonObject{{QStringLiteral("kind"), QStringLiteral("assistant")}, {QStringLiteral("text"), m_liveBuffer}});
    m_liveText = nullptr;
    m_liveBuffer.clear();
}

void ChatView::finalizeLive()
{
    m_renderTimer->stop();
    finalizeThinking();
    finalizeText();
}

void ChatView::onTextDelta(const QString &text)
{
    if (!m_liveText) {
        m_liveText = new ChatMarkdown(m_list);
        appendWidget(m_liveText);
    }
    m_liveBuffer += text;
    if (!m_renderTimer->isActive())
        m_renderTimer->start();
}

void ChatView::onThinkingDelta(const QString &text)
{
    if (!m_liveThinking) {
        m_liveThinking = new ChatToolRow(tr("Pensando…"), QString(), m_list);
        appendWidget(m_liveThinking);
    }
    m_thinkingBuffer += text;
    if (!m_renderTimer->isActive())
        m_renderTimer->start();
}

void ChatView::onAssistantMessage(const QJsonObject &message)
{
    for (const QJsonValue &v : message.value(QStringLiteral("content")).toArray()) {
        const QJsonObject block = v.toObject();
        const QString type = block.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("thinking")) {
            const QString t = block.value(QStringLiteral("thinking")).toString();
            if (m_liveThinking) {
                if (!t.isEmpty())
                    m_thinkingBuffer = t;
                finalizeThinking();
            } else if (!t.trimmed().isEmpty()) {
                addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("thinking")}, {QStringLiteral("text"), t}});
            }
        } else if (type == QLatin1String("text")) {
            const QString t = block.value(QStringLiteral("text")).toString();
            if (m_liveText) {
                if (!t.isEmpty())
                    m_liveBuffer = t;
                finalizeText();
            } else if (!t.trimmed().isEmpty()) {
                addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("assistant")}, {QStringLiteral("text"), t}});
            }
        } else if (type == QLatin1String("tool_use")) {
            finalizeLive();
            const QString id = block.value(QStringLiteral("id")).toString();
            const QString name = block.value(QStringLiteral("name")).toString();
            const QJsonObject input = block.value(QStringLiteral("input")).toObject();
            const QJsonObject item{{QStringLiteral("kind"), QStringLiteral("tool")},
                                   {QStringLiteral("id"), id},
                                   {QStringLiteral("name"), name},
                                   {QStringLiteral("input"), trimJson(input)}};
            m_items.append(item);
            m_toolItems.insert(id, int(m_items.size()) - 1);
            m_toolInputs.insert(id, input);
            auto *row = static_cast<ChatToolRow *>(createItemWidget(item));
            m_toolRows.insert(id, row);
            appendWidget(row);
        }
    }
}

void ChatView::onToolResult(const QString &id, const QString &text, bool isError)
{
    if (ChatToolRow *row = m_toolRows.value(id))
        row->setResult(text, isError);
    if (m_toolItems.contains(id)) {
        const int idx = m_toolItems.value(id);
        QJsonObject item = m_items.at(idx).toObject();
        item.insert(QStringLiteral("done"), true);
        item.insert(QStringLiteral("isError"), isError);
        item.insert(QStringLiteral("result"), text.size() > 4000 ? text.left(4000) + QStringLiteral("\n…") : text);
        m_items[idx] = item;
        const QString name = item.value(QStringLiteral("name")).toString();
        if (isEditTool(name) && !isError) {
            const QJsonObject input = m_toolInputs.value(id);
            const QString path = input.value(QStringLiteral("file_path")).toString(input.value(QStringLiteral("notebook_path")).toString());
            if (!path.isEmpty()) {
                m_editedFiles << path;
                Q_EMIT filesChanged({path});
            }
        }
    }
}

// --- Permisos ---------------------------------------------------------------

QString ChatView::allowRule(const QString &tool, const QJsonObject &input)
{
    if (tool != QLatin1String("Bash"))
        return tool;
    const QStringList tokens = input.value(QStringLiteral("command")).toString().section(QLatin1Char('\n'), 0, 0)
                                   .split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (tokens.isEmpty())
        return tool;
    static const QStringList twoWords{QStringLiteral("git"), QStringLiteral("npm"), QStringLiteral("npx"), QStringLiteral("yarn"),
                                      QStringLiteral("pnpm"), QStringLiteral("cargo"), QStringLiteral("go"), QStringLiteral("python"),
                                      QStringLiteral("python3"), QStringLiteral("pip"), QStringLiteral("make"), QStringLiteral("cmake"),
                                      QStringLiteral("dotnet"), QStringLiteral("docker"), QStringLiteral("kubectl"), QStringLiteral("uv")};
    QString prefix = tokens.first();
    if (twoWords.contains(prefix) && tokens.size() > 1 && !tokens.at(1).startsWith(QLatin1Char('-')))
        prefix += QLatin1Char(' ') + tokens.at(1);
    return QStringLiteral("Bash(%1:*)").arg(prefix);
}

bool ChatView::isAlwaysAllowed(const QString &tool, const QJsonObject &input) const
{
    if (tool == QLatin1String("Bash")) {
        const QString command = input.value(QStringLiteral("command")).toString().trimmed();
        // Un prefijo permitido no cubre comandos encadenados
        for (const char *op : {"&&", "||", ";", "|", "`", "$(", ">", "\n"})
            if (command.contains(QLatin1String(op)))
                return false;
        for (const QString &rule : m_alwaysAllow) {
            if (!rule.startsWith(QLatin1String("Bash(")) || !rule.endsWith(QLatin1String(":*)")))
                continue;
            const QString prefix = rule.mid(5, rule.size() - 8);
            if (command == prefix || command.startsWith(prefix + QLatin1Char(' ')))
                return true;
        }
        return false;
    }
    return m_alwaysAllow.contains(tool);
}

void ChatView::onPermission(const QString &requestId, const QString &tool, const QJsonObject &input, const QString &toolUseId)
{
    Q_UNUSED(toolUseId);
    finalizeLive();
    if (tool == QLatin1String("ExitPlanMode")) {
        showPlanCard(requestId, input);
        return;
    }
    if (tool == QLatin1String("AskUserQuestion")) {
        showQuestionCard(requestId, input);
        return;
    }
    if (m_autoApprove || isAlwaysAllowed(tool, input)) {
        m_session->allowTool(requestId, input);
        return;
    }
    showPermissionCard(requestId, tool, input);
}

static QFrame *makeCard(QWidget *parent, const QString &title, QVBoxLayout **layout)
{
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("chatCard"));
    *layout = new QVBoxLayout(card);
    (*layout)->setContentsMargins(10, 8, 10, 8);
    (*layout)->setSpacing(6);
    auto *t = new QLabel(title, card);
    t->setWordWrap(true);
    QFont f = t->font();
    f.setBold(true);
    t->setFont(f);
    (*layout)->addWidget(t);
    return card;
}

void ChatView::showPermissionCard(const QString &requestId, const QString &tool, const QJsonObject &input)
{
    QVBoxLayout *l = nullptr;
    QString title = tr("Claude quiere usar «%1»").arg(tool);
    if (tool.startsWith(QLatin1String("mcp__")))
        title = tr("Claude quiere usar «%1» del servidor MCP «%2»").arg(tool.section(QStringLiteral("__"), 2), tool.section(QStringLiteral("__"), 1, 1));
    QFrame *card = makeCard(m_list, title, &l);
    auto *detail = new QPlainTextEdit(card);
    detail->setReadOnly(true);
    detail->setFont(Theme::editorFont(9));
    detail->setObjectName(QStringLiteral("chatCode"));
    QString text;
    if (tool == QLatin1String("Bash")) {
        text = QStringLiteral("$ ") + input.value(QStringLiteral("command")).toString();
        const QString desc = input.value(QStringLiteral("description")).toString();
        if (!desc.isEmpty())
            l->addWidget(mutedLabel(desc, card));
    } else if (isEditTool(tool)) {
        l->addWidget(mutedLabel(relativePath(input.value(QStringLiteral("file_path")).toString()), card));
        text = diffFor(tool, input);
        new DiffHighlighter(detail->document());
    } else if (tool == QLatin1String("WebFetch")) {
        text = input.value(QStringLiteral("url")).toString();
    } else {
        text = compactJson(input);
    }
    detail->setPlainText(text);
    detail->setFixedHeight(qBound(1, int(text.count(QLatin1Char('\n'))) + 1, 12) * detail->fontMetrics().lineSpacing() + 12);
    l->addWidget(detail);
    auto *reason = new QLineEdit(card);
    reason->setPlaceholderText(tr("Motivo o indicación para Claude si deniegas (opcional)"));
    l->addWidget(reason);
    auto *buttons = new QHBoxLayout;
    auto *allow = new QPushButton(tr("Permitir"), card);
    allow->setObjectName(QStringLiteral("chatPrimary"));
    const QString rule = allowRule(tool, input);
    auto *always = new QPushButton(tr("Permitir siempre en este chat"), card);
    always->setToolTip(rule);
    auto *deny = new QPushButton(tr("Denegar"), card);
    buttons->addWidget(allow);
    buttons->addWidget(always);
    buttons->addStretch(1);
    buttons->addWidget(deny);
    l->addLayout(buttons);
    const QString summary = tool == QLatin1String("Bash") ? input.value(QStringLiteral("command")).toString().section(QLatin1Char('\n'), 0, 0) : tool;
    connect(allow, &QPushButton::clicked, this, [this, requestId, input, summary] {
        m_session->allowTool(requestId, input);
        removeCard(requestId);
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("notice")}, {QStringLiteral("text"), tr("✓ Permitido: %1").arg(summary)}});
    });
    connect(always, &QPushButton::clicked, this, [this, requestId, input, rule] {
        if (!m_alwaysAllow.contains(rule))
            m_alwaysAllow << rule;
        m_session->allowTool(requestId, input);
        removeCard(requestId);
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("notice")}, {QStringLiteral("text"), tr("✓ Permitido siempre en este chat: %1").arg(rule)}});
        save();
    });
    auto denyFn = [this, requestId, reason, summary] {
        const QString why = reason->text().trimmed();
        m_session->denyTool(requestId, why.isEmpty() ? QStringLiteral("The user denied this action.")
                                                     : QStringLiteral("The user denied this action: %1").arg(why));
        removeCard(requestId);
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("notice")},
                            {QStringLiteral("text"), why.isEmpty() ? tr("✗ Denegado: %1").arg(summary) : tr("✗ Denegado: %1 — %2").arg(summary, why)}});
    };
    connect(deny, &QPushButton::clicked, this, denyFn);
    connect(reason, &QLineEdit::returnPressed, this, denyFn);
    m_cards.insert(requestId, card);
    appendWidget(card);
    scrollToBottomSoon(true);
}

void ChatView::showPlanCard(const QString &requestId, const QJsonObject &input)
{
    QVBoxLayout *l = nullptr;
    QFrame *card = makeCard(m_list, tr("Plan propuesto"), &l);
    const QString plan = input.value(QStringLiteral("plan")).toString();
    auto *md = new ChatMarkdown(card);
    md->setContent(plan);
    l->addWidget(md);
    auto *feedback = new QLineEdit(card);
    feedback->setPlaceholderText(tr("Qué cambiar del plan (opcional)"));
    l->addWidget(feedback);
    auto *buttons = new QHBoxLayout;
    auto *build = new QPushButton(tr("Construir"), card);
    build->setObjectName(QStringLiteral("chatPrimary"));
    build->setToolTip(tr("Aprobar el plan y pasar a modo Agent"));
    auto *keep = new QPushButton(tr("Seguir planificando"), card);
    buttons->addWidget(build);
    buttons->addStretch(1);
    buttons->addWidget(keep);
    l->addLayout(buttons);
    connect(build, &QPushButton::clicked, this, [this, requestId, input, plan] {
        m_session->allowTool(requestId, input);
        removeCard(requestId);
        m_items.append(QJsonObject{{QStringLiteral("kind"), QStringLiteral("plan")}, {QStringLiteral("text"), plan},
                                   {QStringLiteral("state"), tr("Plan aprobado — construyendo en modo Agent")}});
        appendWidget(createItemWidget(m_items.last().toObject()));
        setMode(ClaudeSession::Mode::Agent);
    });
    auto keepFn = [this, requestId, feedback, plan] {
        const QString f = feedback->text().trimmed();
        m_session->denyTool(requestId, f.isEmpty() ? QStringLiteral("The user wants to keep planning. Refine the plan and present it again.")
                                                   : QStringLiteral("The user wants changes to the plan: %1").arg(f));
        removeCard(requestId);
        m_items.append(QJsonObject{{QStringLiteral("kind"), QStringLiteral("plan")}, {QStringLiteral("text"), plan},
                                   {QStringLiteral("state"), f.isEmpty() ? tr("Seguir planificando") : tr("Seguir planificando: %1").arg(f)}});
        appendWidget(createItemWidget(m_items.last().toObject()));
    };
    connect(keep, &QPushButton::clicked, this, keepFn);
    connect(feedback, &QLineEdit::returnPressed, this, keepFn);
    m_cards.insert(requestId, card);
    appendWidget(card);
    scrollToBottomSoon(true);
}

void ChatView::showQuestionCard(const QString &requestId, const QJsonObject &input)
{
    QVBoxLayout *l = nullptr;
    QFrame *card = makeCard(m_list, tr("Claude te pregunta"), &l);
    QList<QPair<QString, QComboBox *>> fields;
    for (const QJsonValue &v : input.value(QStringLiteral("questions")).toArray()) {
        const QJsonObject q = v.toObject();
        const QString question = q.value(QStringLiteral("question")).toString();
        auto *label = new QLabel(question, card);
        label->setWordWrap(true);
        l->addWidget(label);
        auto *combo = new QComboBox(card);
        combo->setEditable(true);
        for (const QJsonValue &o : q.value(QStringLiteral("options")).toArray()) {
            const QJsonObject opt = o.toObject();
            combo->addItem(opt.value(QStringLiteral("label")).toString());
            combo->setItemData(combo->count() - 1, opt.value(QStringLiteral("description")).toString(), Qt::ToolTipRole);
        }
        l->addWidget(combo);
        fields.append({question, combo});
    }
    auto *buttons = new QHBoxLayout;
    auto *answer = new QPushButton(tr("Responder"), card);
    answer->setObjectName(QStringLiteral("chatPrimary"));
    auto *skip = new QPushButton(tr("Omitir"), card);
    buttons->addWidget(answer);
    buttons->addStretch(1);
    buttons->addWidget(skip);
    l->addLayout(buttons);
    connect(answer, &QPushButton::clicked, this, [this, requestId, input, fields] {
        QJsonObject answers;
        QStringList shown;
        for (const auto &f : fields) {
            answers.insert(f.first, f.second->currentText());
            shown << QStringLiteral("%1 → %2").arg(f.first, f.second->currentText());
        }
        QJsonObject updated = input;
        updated.insert(QStringLiteral("answers"), answers);
        m_session->allowTool(requestId, updated);
        removeCard(requestId);
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("notice")}, {QStringLiteral("text"), shown.join(QLatin1Char('\n'))}});
    });
    connect(skip, &QPushButton::clicked, this, [this, requestId] {
        m_session->denyTool(requestId, QStringLiteral("The user preferred not to answer. Continue with your best judgement."));
        removeCard(requestId);
    });
    m_cards.insert(requestId, card);
    appendWidget(card);
    scrollToBottomSoon(true);
}

void ChatView::showDenialsCard(const QJsonArray &denials)
{
    QVBoxLayout *l = nullptr;
    QFrame *card = makeCard(m_list, tr("Claude no tuvo permiso para:"), &l);
    QStringList rules;
    for (const QJsonValue &v : denials) {
        const QJsonObject d = v.toObject();
        const QString tool = d.value(QStringLiteral("tool_name")).toString();
        const QJsonObject input = d.value(QStringLiteral("tool_input")).toObject();
        const QString rule = allowRule(tool, input);
        if (!rules.contains(rule))
            rules << rule;
        l->addWidget(mutedLabel(QStringLiteral("• ") + (tool == QLatin1String("Bash") ? input.value(QStringLiteral("command")).toString() : tool), card));
    }
    auto *buttons = new QHBoxLayout;
    auto *retry = new QPushButton(tr("Permitir y reintentar"), card);
    retry->setObjectName(QStringLiteral("chatPrimary"));
    retry->setToolTip(rules.join(QLatin1Char('\n')));
    buttons->addWidget(retry);
    buttons->addStretch(1);
    l->addLayout(buttons);
    QPointer<QFrame> guard(card);
    connect(retry, &QPushButton::clicked, this, [this, rules, guard] {
        for (const QString &r : rules)
            if (!m_alwaysAllow.contains(r))
                m_alwaysAllow << r;
        if (guard)
            guard->deleteLater();
        if (m_session->isBusy())
            return;
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("notice")}, {QStringLiteral("text"), tr("↻ Reintentando con permiso para: %1").arg(rules.join(QStringLiteral(", ")))}});
        m_session->setOptions(sessionOptions());
        m_session->send(QStringLiteral("I have now granted permission for: %1. Please retry what was denied and continue.").arg(rules.join(QStringLiteral(", "))));
        save();
    });
    appendWidget(card);
}

void ChatView::removeCard(const QString &requestId)
{
    if (QWidget *card = m_cards.take(requestId))
        card->deleteLater();
}

void ChatView::onTurnFinished(const QJsonObject &result)
{
    finalizeLive();
    for (const QPointer<QWidget> &c : std::as_const(m_cards))
        if (c)
            c->deleteLater();
    m_cards.clear();
    const QString subtype = result.value(QStringLiteral("subtype")).toString();
    if (subtype == QLatin1String("interrupted")) {
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("notice")}, {QStringLiteral("text"), tr("■ Detenido")}});
    } else if (result.value(QStringLiteral("is_error")).toBool()) {
        QString text = result.value(QStringLiteral("result")).toString();
        if (text.isEmpty())
            text = subtype == QLatin1String("error_max_turns") ? tr("Se alcanzó el máximo de turnos.") : subtype;
        if (subtype == QLatin1String("error_during_execution") && text == subtype)
            text = tr("■ Detenido");
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("error")}, {QStringLiteral("text"), text}});
        const QString lower = text.toLower();
        if (lower.contains(QLatin1String("login")) || lower.contains(QLatin1String("log in")) || lower.contains(QLatin1String("auth"))
            || lower.contains(QLatin1String("api key")))
            Q_EMIT accountProblem(text);
    } else {
        QStringList parts;
        const double secs = result.value(QStringLiteral("duration_ms")).toDouble(QDateTime::currentMSecsSinceEpoch() - m_turnStart) / 1000.0;
        parts << QStringLiteral("%1 s").arg(secs, 0, 'f', 1);
        const double cost = result.value(QStringLiteral("total_cost_usd")).toDouble(-1);
        if (cost >= 0)
            parts << QStringLiteral("$%1").arg(cost, 0, 'f', 4);
        const QJsonObject usage = result.value(QStringLiteral("usage")).toObject();
        const qint64 in = qint64(usage.value(QStringLiteral("input_tokens")).toDouble()
                                 + usage.value(QStringLiteral("cache_read_input_tokens")).toDouble()
                                 + usage.value(QStringLiteral("cache_creation_input_tokens")).toDouble());
        const qint64 out = qint64(usage.value(QStringLiteral("output_tokens")).toDouble());
        if (in || out)
            parts << tr("%1 → %2 tokens").arg(formatTokens(in), formatTokens(out));
        addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("result")}, {QStringLiteral("text"), parts.join(QStringLiteral(" · "))}});
    }
    const QJsonArray denials = result.value(QStringLiteral("permission_denials")).toArray();
    if (!denials.isEmpty() && !m_session->interactivePermissions())
        showDenialsCard(denials);
    if (!m_editedFiles.isEmpty())
        Q_EMIT filesChanged(m_editedFiles);
    m_toolRows.clear();
    m_toolItems.clear();
    m_toolInputs.clear();
    save();
    Q_EMIT turnCompleted();
}

void ChatView::onFailed(const QString &message)
{
    finalizeLive();
    for (const QPointer<QWidget> &c : std::as_const(m_cards))
        if (c)
            c->deleteLater();
    m_cards.clear();
    addItem(QJsonObject{{QStringLiteral("kind"), QStringLiteral("error")}, {QStringLiteral("text"), message}});
    const QString lower = message.toLower();
    if (lower.contains(QLatin1String("login")) || lower.contains(QLatin1String("log in")) || lower.contains(QLatin1String("not logged"))
        || lower.contains(QLatin1String("authenticat")) || lower.contains(QLatin1String("api key")) || lower.contains(QLatin1String("no se encontró claude")))
        Q_EMIT accountProblem(message);
    save();
}

// --- Persistencia -----------------------------------------------------------

QJsonObject ChatView::record() const
{
    const char *modes[] = {"ask", "agent", "plan"};
    return QJsonObject{{QStringLiteral("id"), m_id},
                       {QStringLiteral("title"), m_title},
                       {QStringLiteral("customTitle"), m_customTitle},
                       {QStringLiteral("created"), m_created.toString(Qt::ISODate)},
                       {QStringLiteral("updated"), QDateTime::currentDateTime().toString(Qt::ISODate)},
                       {QStringLiteral("sessionId"), m_session->sessionId()},
                       {QStringLiteral("hasHistory"), m_session->hasHistory()},
                       {QStringLiteral("mode"), QLatin1String(modes[int(m_mode)])},
                       {QStringLiteral("model"), m_model},
                       {QStringLiteral("effort"), m_effort},
                       {QStringLiteral("autoContext"), m_autoContext},
                       {QStringLiteral("alwaysAllow"), QJsonArray::fromStringList(m_alwaysAllow)},
                       {QStringLiteral("items"), m_items}};
}

void ChatView::save() const
{
    if (m_env.storageDir.isEmpty() || m_items.isEmpty())
        return;
    QDir().mkpath(m_env.storageDir);
    QFile f(QDir(m_env.storageDir).filePath(m_id + QStringLiteral(".json")));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(record()).toJson(QJsonDocument::Compact));
}

// ---------------------------------------------------------------------------
// ChatPanel
// ---------------------------------------------------------------------------

ChatPanel::ChatPanel(McpEditorHost *host, QWidget *parent)
    : QWidget(parent)
    , m_host(host)
{
    setObjectName(QStringLiteral("chatPanel"));
    setMinimumWidth(300);
    const Theme::Colors &c = Theme::colors();
    setStyleSheet(QStringLiteral(
        "#chatPanel { background:%1; }"
        "#chatList { background:%1; }"
        "QFrame#chatUser { background:%2; border:1px solid %3; border-radius:8px; }"
        "QFrame#chatCard { background:%2; border:1px solid %4; border-radius:8px; }"
        "QFrame#chatComposer { background:%2; border:1px solid %3; border-radius:8px; }"
        "QFrame#chatBanner { background:%2; border-bottom:1px solid %3; }"
        "QPlainTextEdit#chatInput { background:transparent; border:none; color:%5; }"
        "QPlainTextEdit#chatCode { background:%6; border:1px solid %3; border-radius:4px; }"
        "QPushButton#chatToolHeader { border:none; color:%7; text-align:left; padding:2px 0; }"
        "QPushButton#chatToolHeader:hover { color:%5; }"
        "QLabel#chatMuted { color:%7; }"
        "QLabel#chatChip { color:%7; background:%6; border-radius:4px; padding:1px 6px; }"
        "QFrame#chatAttach { background:%6; border:1px solid %3; border-radius:6px; }"
        "QToolButton#chatPill { border:none; color:%7; padding:2px 6px; border-radius:4px; }"
        "QToolButton#chatPill:hover, QToolButton#chatPill:checked { color:%5; background:%6; }"
        "QToolButton#chatPill::menu-indicator { image:none; }"
        "QCheckBox#chatAuto { color:%7; spacing:4px; padding:0 4px; }"
        "QCheckBox#chatAuto:checked { color:%4; font-weight:bold; }"
        "QToolButton#chatSend { border:none; background:%4; color:%1; font-weight:bold; padding:2px 9px; border-radius:11px; }"
        "QPushButton#chatPrimary { background:%4; color:%1; font-weight:bold; border:none; border-radius:4px; padding:4px 12px; }"
        "QToolButton#chatHeaderButton { border:none; color:%7; padding:2px 6px; }"
        "QToolButton#chatHeaderButton:hover { color:%5; }"
        "QToolButton#chatHeaderButton::menu-indicator { image:none; }")
                      .arg(c.background.name(), c.panel.name(), c.border.name(), c.accent.name(), c.foreground.name(),
                           c.backgroundAlt.name(), c.muted.name()));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QHBoxLayout;
    header->setContentsMargins(4, 2, 4, 0);
    header->setSpacing(2);
    m_tabBar = new QTabBar(this);
    m_tabBar->setTabsClosable(true);
    m_tabBar->setMovable(true);
    m_tabBar->setExpanding(false);
    m_tabBar->setElideMode(Qt::ElideRight);
    m_tabBar->setDocumentMode(true);
    m_tabBar->setUsesScrollButtons(true);
    m_tabBar->setContextMenuPolicy(Qt::CustomContextMenu);
    header->addWidget(m_tabBar, 1);
    auto headerButton = [this](const QString &text, const QString &tip) {
        auto *b = new QToolButton(this);
        b->setObjectName(QStringLiteral("chatHeaderButton"));
        b->setText(text);
        b->setToolTip(tip);
        b->setCursor(Qt::PointingHandCursor);
        return b;
    };
    auto *plus = headerButton(QStringLiteral("+"), tr("Nuevo chat"));
    auto *history = headerButton(QStringLiteral("≡"), tr("Historial de chats de este proyecto"));
    auto *more = headerButton(QStringLiteral("⋯"), tr("Cuenta, servidores MCP y más"));
    auto *close = headerButton(QStringLiteral("✕"), tr("Ocultar el panel de chat"));
    header->addWidget(plus);
    header->addWidget(history);
    header->addWidget(more);
    header->addWidget(close);
    layout->addLayout(header);

    m_chips = new QWidget(this);
    auto *chipsLayout = new QHBoxLayout(m_chips);
    chipsLayout->setContentsMargins(10, 0, 10, 2);
    chipsLayout->setSpacing(10);
    chipsLayout->addStretch(1);
    m_chips->hide();
    layout->addWidget(m_chips);

    m_banner = new QFrame(this);
    m_banner->setObjectName(QStringLiteral("chatBanner"));
    auto *bl = new QVBoxLayout(m_banner);
    bl->setContentsMargins(12, 8, 12, 8);
    m_bannerText = new QLabel(m_banner);
    m_bannerText->setWordWrap(true);
    bl->addWidget(m_bannerText);
    auto *bb = new QHBoxLayout;
    m_bannerAction = new QPushButton(m_banner);
    m_bannerAction->setObjectName(QStringLiteral("chatPrimary"));
    m_bannerCheck = new QPushButton(tr("Comprobar de nuevo"), m_banner);
    bb->addWidget(m_bannerAction);
    bb->addWidget(m_bannerCheck);
    bb->addStretch(1);
    bl->addLayout(bb);
    m_banner->hide();
    layout->addWidget(m_banner);

    m_stack = new QStackedWidget(this);
    layout->addWidget(m_stack, 1);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(4000);
    connect(m_pollTimer, &QTimer::timeout, this, [this] {
        if (--m_pollLeft <= 0 || (m_status.installed && m_status.loggedIn))
            m_pollTimer->stop();
        else
            checkAccount();
    });

    connect(plus, &QToolButton::clicked, this, [this] { newChat(); });
    connect(history, &QToolButton::clicked, this, &ChatPanel::showHistoryMenu);
    connect(more, &QToolButton::clicked, this, &ChatPanel::showMoreMenu);
    connect(close, &QToolButton::clicked, this, &ChatPanel::closeRequested);
    connect(m_tabBar, &QTabBar::currentChanged, this, [this](int i) {
        if (ChatView *v = viewAt(i)) {
            m_stack->setCurrentWidget(v);
            v->refreshContextChip();
        }
        saveIndex();
    });
    connect(m_tabBar, &QTabBar::tabMoved, this, [this] { saveIndex(); });
    connect(m_tabBar, &QTabBar::tabCloseRequested, this, [this](int i) { closeChat(i); });
    connect(m_tabBar, &QTabBar::tabBarDoubleClicked, this, [this](int i) {
        if (i >= 0)
            renameChat(i);
    });
    connect(m_tabBar, &QTabBar::customContextMenuRequested, this, [this](const QPoint &pos) {
        const int i = m_tabBar->tabAt(pos);
        if (i < 0)
            return;
        QMenu menu(this);
        menu.addAction(tr("Renombrar…"), this, [this, i] { renameChat(i); });
        menu.addAction(tr("Cerrar"), this, [this, i] { closeChat(i); });
        menu.addAction(tr("Eliminar del historial"), this, [this, i] { closeChat(i, true); });
        menu.exec(m_tabBar->mapToGlobal(pos));
    });
    connect(m_bannerCheck, &QPushButton::clicked, this, [this] { checkAccount(); });
    connect(m_bannerAction, &QPushButton::clicked, this, [this] {
        if (!m_status.installed && m_statusKnown)
            install();
        else if (m_statusKnown && !m_status.loggedIn)
            login();
        else
            Q_EMIT openFolderRequested();
    });
}

ChatPanel::~ChatPanel()
{
    shutdown();
}

QString ChatPanel::storageDir() const
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/chats/");
    if (m_root.isEmpty())
        return base + QStringLiteral("no-project");
    const QByteArray hash = QCryptographicHash::hash(QDir::cleanPath(m_root).toUtf8(), QCryptographicHash::Sha1).toHex().left(16);
    return base + QString::fromLatin1(hash);
}

QString ChatPanel::workingDirectory() const
{
    if (!m_root.isEmpty())
        return m_root;
    if (m_host) {
        const QString path = m_host->mcpActiveEditor().value(QStringLiteral("path")).toString();
        if (!path.isEmpty())
            return QFileInfo(path).absolutePath();
    }
    return QDir::homePath();
}

QString ChatPanel::systemPrompt() const
{
    const QString dir = workingDirectory();
    QString prompt = QStringLiteral(
        "You are running inside BatCode, the user's code editor, as its built-in chat panel (the user does not see a terminal). ");
    if (!m_root.isEmpty())
        prompt += QStringLiteral("The project open in BatCode is \"%1\" at %2; treat it as the context for every request. ")
                      .arg(QFileInfo(m_root).fileName(), QDir::toNativeSeparators(m_root));
    else
        prompt += QStringLiteral("No project folder is open; the working directory is %1. ").arg(QDir::toNativeSeparators(dir));
    prompt += QStringLiteral(
        "Use the `batcode` MCP tools to see what the user has open or selected (get_active_editor, get_workspace), to read "
        "unsaved editor text (get_editor_text), to check Git (get_git_status, get_git_diff) and to show code to the user "
        "(open_file, select_range). Messages may start with a <batcode_context> block describing the active file and "
        "selection: \"this\", \"here\" or \"the selection\" refer to it. Files you edit are reloaded automatically in "
        "BatCode. Answer in the language the user writes in.");
    return prompt;
}

QStringList ChatPanel::mcpConfigFiles() const
{
    QStringList files;
    QSettings settings;
    const QString projectMcp = m_root.isEmpty() ? QString() : QDir(m_root).filePath(QStringLiteral(".mcp.json"));
    const bool useProject = settings.value(QStringLiteral("chat/useProjectMcp"), true).toBool() && !projectMcp.isEmpty()
                            && QFileInfo::exists(projectMcp);
    QJsonObject projectServers;
    if (useProject) {
        QFile f(projectMcp);
        if (f.open(QIODevice::ReadOnly))
            projectServers = QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("mcpServers")).toObject();
    }

    QJsonObject servers;
    BatCodeMcpServer *server = BatCodeMcpServer::instance();
    if (server->ensureStarted())
        servers.insert(QStringLiteral("batcode"), server->clientConfig(m_hostKey));
    if (settings.value(QStringLiteral("chat/unrealEnabled"), false).toBool()) {
        const QString url = settings.value(QStringLiteral("chat/unrealUrl"), QStringLiteral("http://127.0.0.1:8000/mcp")).toString();
        bool already = projectServers.contains(QStringLiteral("unreal-mcp"));
        for (auto it = projectServers.begin(); it != projectServers.end() && !already; ++it)
            already = it.value().toObject().value(QStringLiteral("url")).toString() == url;
        if (!already)
            servers.insert(QStringLiteral("unreal-mcp"), QJsonObject{{QStringLiteral("type"), QStringLiteral("http")}, {QStringLiteral("url"), url}});
    }
    if (!servers.isEmpty()) {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/chats");
        QDir().mkpath(dir);
        const QString path = QDir(dir).filePath(QStringLiteral("mcp-%1-%2.json").arg(m_hostKey.isEmpty() ? QStringLiteral("w") : m_hostKey)
                                                    .arg(QCoreApplication::applicationPid()));
        const QByteArray bytes = QJsonDocument(QJsonObject{{QStringLiteral("mcpServers"), servers}}).toJson(QJsonDocument::Indented);
        QFile f(path);
        bool same = false;
        if (f.open(QIODevice::ReadOnly)) {
            same = f.readAll() == bytes;
            f.close();
        }
        if (!same && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(bytes);
            f.close();
            // Lleva el token: solo lo puede leer el usuario
            f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        files << path;
    }
    if (useProject)
        files << projectMcp;
    return files;
}

ClaudeSession::Options ChatPanel::baseOptions() const
{
    ClaudeSession::Options o;
    o.workingDirectory = workingDirectory();
    o.systemPrompt = systemPrompt();
    o.mcpConfigs = mcpConfigFiles();
    return o;
}

ChatView *ChatPanel::viewAt(int index) const
{
    if (index < 0 || index >= m_tabBar->count())
        return nullptr;
    const QString id = m_tabBar->tabData(index).toString();
    for (int i = 0; i < m_stack->count(); ++i)
        if (auto *v = qobject_cast<ChatView *>(m_stack->widget(i)); v && v->id() == id)
            return v;
    return nullptr;
}

ChatView *ChatPanel::currentView() const
{
    return viewAt(m_tabBar->currentIndex());
}

ChatView *ChatPanel::newChat(const QJsonObject &record, bool activate)
{
    ChatView::Environment env;
    env.host = m_host;
    env.projectRoot = m_root;
    env.storageDir = storageDir();
    env.baseOptions = [this] { return baseOptions(); };
    auto *view = new ChatView(env, record, m_stack);
    view->setModelList(m_models);
    m_stack->addWidget(view);
    const int index = m_tabBar->addTab(view->title());
    m_tabBar->setTabData(index, view->id());
    m_tabBar->setTabToolTip(index, view->title());
    connect(view, &ChatView::titleChanged, this, [this, view] {
        updateTabTitle(view);
        saveIndex();
    });
    connect(view, &ChatView::busyChanged, this, [this, view] { updateTabTitle(view); });
    connect(view, &ChatView::filesChanged, this, &ChatPanel::filesChanged);
    connect(view, &ChatView::turnCompleted, this, [this] {
        saveIndex();
        Q_EMIT turnCompleted();
    });
    connect(view, &ChatView::modelsReceived, this, [this](const QJsonArray &models) {
        m_models = models;
        for (int i = 0; i < m_stack->count(); ++i)
            if (auto *v = qobject_cast<ChatView *>(m_stack->widget(i)))
                v->setModelList(models);
    });
    connect(view, &ChatView::mcpStatusChanged, this, &ChatPanel::updateMcpChips);
    connect(view, &ChatView::accountProblem, this, [this] { checkAccount(); });
    if (activate) {
        m_tabBar->setCurrentIndex(index);
        m_stack->setCurrentWidget(view);
        view->focusInput();
    }
    saveIndex();
    return view;
}

void ChatPanel::updateTabTitle(ChatView *view)
{
    for (int i = 0; i < m_tabBar->count(); ++i) {
        if (m_tabBar->tabData(i).toString() != view->id())
            continue;
        m_tabBar->setTabText(i, (view->isBusy() ? QStringLiteral("● ") : QString()) + view->title());
        m_tabBar->setTabToolTip(i, view->title());
    }
}

void ChatPanel::openRecord(const QString &id)
{
    for (int i = 0; i < m_tabBar->count(); ++i)
        if (m_tabBar->tabData(i).toString() == id) {
            m_tabBar->setCurrentIndex(i);
            return;
        }
    QFile f(QDir(storageDir()).filePath(id + QStringLiteral(".json")));
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonObject record = QJsonDocument::fromJson(f.readAll()).object();
    if (!record.isEmpty())
        newChat(record);
}

void ChatPanel::closeChat(int index, bool deleteRecord)
{
    ChatView *view = viewAt(index);
    if (!view)
        return;
    if (view->isBusy()
        && QMessageBox::question(this, tr("Cerrar chat"), tr("Claude todavía está trabajando en este chat. ¿Detenerlo y cerrarlo?"))
               != QMessageBox::Yes)
        return;
    if (deleteRecord) {
        view->stop();
        QFile::remove(QDir(storageDir()).filePath(view->id() + QStringLiteral(".json")));
    } else {
        view->save();
        view->stop();
    }
    m_tabBar->removeTab(index);
    m_stack->removeWidget(view);
    view->deleteLater();
    if (m_tabBar->count() == 0)
        newChat();
    saveIndex();
}

void ChatPanel::renameChat(int index)
{
    ChatView *view = viewAt(index);
    if (!view)
        return;
    bool ok = false;
    const QString title = QInputDialog::getText(this, tr("Renombrar chat"), tr("Título:"), QLineEdit::Normal, view->title(), &ok);
    if (ok)
        view->setTitle(title);
}

void ChatPanel::saveIndex() const
{
    if (m_tabBar->count() == 0)
        return;
    QJsonArray open;
    for (int i = 0; i < m_tabBar->count(); ++i)
        if (ChatView *v = viewAt(i); v && !v->isEmpty())
            open.append(v->id());
    const ChatView *cur = currentView();
    const QJsonObject index{{QStringLiteral("root"), m_root},
                            {QStringLiteral("open"), open},
                            {QStringLiteral("current"), cur ? cur->id() : QString()}};
    QDir().mkpath(storageDir());
    QFile f(QDir(storageDir()).filePath(QStringLiteral("index.json")));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(index).toJson(QJsonDocument::Indented));
}

void ChatPanel::setProject(const QString &root)
{
    const QString clean = root.isEmpty() ? QString() : QDir::cleanPath(root);
    if (clean == m_root && m_tabBar->count() > 0)
        return;
    shutdown();
    m_root = clean;
    QFile f(QDir(storageDir()).filePath(QStringLiteral("index.json")));
    QString current;
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonObject index = QJsonDocument::fromJson(f.readAll()).object();
        current = index.value(QStringLiteral("current")).toString();
        for (const QJsonValue &v : index.value(QStringLiteral("open")).toArray()) {
            QFile rf(QDir(storageDir()).filePath(v.toString() + QStringLiteral(".json")));
            if (!rf.open(QIODevice::ReadOnly))
                continue;
            const QJsonObject record = QJsonDocument::fromJson(rf.readAll()).object();
            if (!record.isEmpty())
                newChat(record, false);
        }
    }
    if (m_tabBar->count() == 0)
        newChat(QJsonObject(), true);
    int currentIndex = 0;
    for (int i = 0; i < m_tabBar->count(); ++i)
        if (m_tabBar->tabData(i).toString() == current)
            currentIndex = i;
    m_tabBar->setCurrentIndex(currentIndex);
    if (ChatView *v = viewAt(currentIndex))
        m_stack->setCurrentWidget(v);
    updateBanner();
}

void ChatPanel::shutdown()
{
    if (m_tabBar->count() > 0)
        saveIndex();
    // Quitar pestañas cambia la actual: sin bloquear, el índice guardado perdería las cerradas aquí
    const QSignalBlocker blocker(m_tabBar);
    while (m_tabBar->count() > 0) {
        ChatView *view = viewAt(0);
        m_tabBar->removeTab(0);
        if (view) {
            view->save();
            view->stop();
            m_stack->removeWidget(view);
            delete view;
        }
    }
    while (m_stack->count() > 0) {
        QWidget *w = m_stack->widget(0);
        m_stack->removeWidget(w);
        delete w;
    }
}

bool ChatPanel::hasBusyChats() const
{
    for (int i = 0; i < m_stack->count(); ++i)
        if (auto *v = qobject_cast<ChatView *>(m_stack->widget(i)); v && v->isBusy())
            return true;
    return false;
}

void ChatPanel::focusInput()
{
    if (ChatView *v = currentView())
        v->focusInput();
}

void ChatPanel::refreshContext()
{
    if (!isVisible())
        return;
    if (ChatView *v = currentView())
        v->refreshContextChip();
}

void ChatPanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_tabBar->count() == 0)
        setProject(m_root);
    if (!m_statusKnown && !m_checking)
        checkAccount();
    refreshContext();
}

void ChatPanel::showHistoryMenu()
{
    QMenu menu(this);
    QDir dir(storageDir());
    QList<QPair<QDateTime, QJsonObject>> records;
    for (const QFileInfo &fi : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        if (fi.fileName() == QLatin1String("index.json"))
            continue;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QJsonObject r = QJsonDocument::fromJson(f.readAll()).object();
        if (r.isEmpty())
            continue;
        records.append({QDateTime::fromString(r.value(QStringLiteral("updated")).toString(), Qt::ISODate), r});
    }
    std::sort(records.begin(), records.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    if (records.isEmpty()) {
        menu.addAction(tr("Todavía no hay chats en este proyecto"))->setEnabled(false);
    }
    for (const auto &r : records) {
        const QString id = r.second.value(QStringLiteral("id")).toString();
        const QString label = QStringLiteral("%1   —   %2").arg(r.second.value(QStringLiteral("title")).toString(),
                                                              QLocale().toString(r.first, QLocale::ShortFormat));
        menu.addAction(label, this, [this, id] { openRecord(id); });
        if (menu.actions().size() >= 40)
            break;
    }
    auto *b = qobject_cast<QWidget *>(sender());
    menu.exec(b ? b->mapToGlobal(QPoint(0, b->height())) : QCursor::pos());
}

void ChatPanel::showMoreMenu()
{
    QMenu menu(this);
    menu.addSection(tr("Cuenta de Claude"));
    QString status;
    if (!m_statusKnown)
        status = tr("Comprobando…");
    else if (!m_status.installed)
        status = tr("Claude Code no está instalado");
    else if (!m_status.loggedIn)
        status = tr("Sin sesión iniciada · %1").arg(m_status.version);
    else {
        status = tr("Sesión iniciada");
        if (!m_status.account.isEmpty())
            status += QStringLiteral(": ") + m_status.account;
        if (!m_status.subscription.isEmpty())
            status += QStringLiteral(" (%1)").arg(m_status.subscription);
        status += QStringLiteral(" · ") + m_status.version;
    }
    menu.addAction(status)->setEnabled(false);
    if (m_statusKnown && !m_status.installed) {
        menu.addAction(tr("Instalar Claude Code…"), this, &ChatPanel::install);
    } else {
        menu.addAction(tr("Iniciar sesión…"), this, &ChatPanel::login);
        QAction *logout = menu.addAction(tr("Cerrar sesión"), this, [this] {
            ClaudeCli::logout(this, [this](bool, const QString &) { checkAccount(); });
        });
        logout->setEnabled(m_status.loggedIn);
    }
    menu.addAction(tr("Comprobar estado"), this, [this] { checkAccount(); });

    QMenu *mcp = menu.addMenu(tr("Servidores MCP"));
    if (m_mcpServers.isEmpty())
        mcp->addAction(tr("El estado aparece tras el primer mensaje"))->setEnabled(false);
    for (const QJsonValue &v : std::as_const(m_mcpServers)) {
        const QJsonObject s = v.toObject();
        mcp->addAction(QStringLiteral("● %1 — %2").arg(s.value(QStringLiteral("name")).toString(), s.value(QStringLiteral("status")).toString()))
            ->setEnabled(false);
    }
    mcp->addSeparator();
    QSettings settings;
    QAction *project = mcp->addAction(tr("Usar el .mcp.json del proyecto"));
    project->setCheckable(true);
    project->setChecked(settings.value(QStringLiteral("chat/useProjectMcp"), true).toBool());
    connect(project, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("chat/useProjectMcp"), on);
        for (int i = 0; i < m_stack->count(); ++i)
            if (auto *v = qobject_cast<ChatView *>(m_stack->widget(i)))
                v->applyOptionsChange();
    });
    QAction *unreal = mcp->addAction(tr("Conectar Unreal Editor (Unreal MCP)"));
    unreal->setCheckable(true);
    unreal->setChecked(settings.value(QStringLiteral("chat/unrealEnabled"), false).toBool());
    unreal->setToolTip(settings.value(QStringLiteral("chat/unrealUrl"), QStringLiteral("http://127.0.0.1:8000/mcp")).toString());
    connect(unreal, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("chat/unrealEnabled"), on);
        for (int i = 0; i < m_stack->count(); ++i)
            if (auto *v = qobject_cast<ChatView *>(m_stack->widget(i)))
                v->applyOptionsChange();
    });
    mcp->addAction(tr("URL de Unreal MCP…"), this, &ChatPanel::setUnrealUrl);

    menu.addAction(tr("Usar BatCode desde otro cliente…"), this, &ChatPanel::showMcpClientDialog);
    menu.addSeparator();
    menu.addAction(tr("Ocultar el panel"), this, &ChatPanel::closeRequested);
    auto *b = qobject_cast<QWidget *>(sender());
    menu.exec(b ? b->mapToGlobal(QPoint(0, b->height())) : QCursor::pos());
}

void ChatPanel::setUnrealUrl()
{
    bool ok = false;
    const QString current = QSettings().value(QStringLiteral("chat/unrealUrl"), QStringLiteral("http://127.0.0.1:8000/mcp")).toString();
    const QString url = QInputDialog::getText(this, tr("Unreal MCP"),
                                              tr("URL del servidor Unreal MCP (Unreal Editor con el plugin activado):"),
                                              QLineEdit::Normal, current, &ok).trimmed();
    if (!ok || url.isEmpty())
        return;
    QSettings().setValue(QStringLiteral("chat/unrealUrl"), url);
    for (int i = 0; i < m_stack->count(); ++i)
        if (auto *v = qobject_cast<ChatView *>(m_stack->widget(i)))
            v->applyOptionsChange();
}

void ChatPanel::showMcpClientDialog()
{
    BatCodeMcpServer *server = BatCodeMcpServer::instance();
    if (!server->ensureStarted()) {
        QMessageBox::warning(this, tr("Servidor MCP de BatCode"), tr("No se pudo iniciar el servidor: %1").arg(server->lastError()));
        return;
    }
    const QJsonObject config{{QStringLiteral("mcpServers"), QJsonObject{{QStringLiteral("batcode"), server->clientConfig()}}}};
    const QString json = QString::fromUtf8(QJsonDocument(config).toJson(QJsonDocument::Indented));
    const QString command = QStringLiteral("claude mcp add --transport http batcode %1 --header \"Authorization: Bearer %2\"")
                                .arg(server->url(), server->token());

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Usar BatCode desde otro cliente"));
    dialog.resize(620, 420);
    auto *l = new QVBoxLayout(&dialog);
    auto *intro = new QLabel(tr("BatCode tiene un servidor MCP local (solo 127.0.0.1, con token). Añádelo a otro cliente "
                                "(Claude Code en una terminal, Claude Desktop, Cursor…) para que vea el proyecto, el archivo "
                                "activo, la selección y el texto sin guardar de la ventana activa de BatCode. BatCode tiene "
                                "que estar abierto."),
                             &dialog);
    intro->setWordWrap(true);
    l->addWidget(intro);
    l->addWidget(new QLabel(tr("Entrada para un .mcp.json:"), &dialog));
    auto *jsonView = new QPlainTextEdit(json, &dialog);
    jsonView->setReadOnly(true);
    jsonView->setFont(Theme::editorFont(9));
    l->addWidget(jsonView, 1);
    l->addWidget(new QLabel(tr("O con Claude Code:"), &dialog));
    auto *cmdView = new QLineEdit(command, &dialog);
    cmdView->setReadOnly(true);
    cmdView->setFont(Theme::editorFont(9));
    l->addWidget(cmdView);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto *copyJson = buttons->addButton(tr("Copiar JSON"), QDialogButtonBox::ActionRole);
    auto *copyCmd = buttons->addButton(tr("Copiar comando"), QDialogButtonBox::ActionRole);
    connect(copyJson, &QPushButton::clicked, &dialog, [json] { QApplication::clipboard()->setText(json); });
    connect(copyCmd, &QPushButton::clicked, &dialog, [command] { QApplication::clipboard()->setText(command); });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    l->addWidget(buttons);
    dialog.exec();
}

void ChatPanel::checkAccount(bool pollUntilLoggedIn)
{
    if (pollUntilLoggedIn) {
        m_pollLeft = 45;
        m_pollTimer->start();
    }
    if (m_checking)
        return;
    m_checking = true;
    ClaudeCli::queryStatus(this, [this](const ClaudeCli::Status &st) {
        m_checking = false;
        m_status = st;
        m_statusKnown = true;
        if (st.installed && st.loggedIn)
            m_pollTimer->stop();
        updateBanner();
    });
}

void ChatPanel::updateBanner()
{
    QString text;
    QString action;
    bool check = true;
    if (m_statusKnown && !m_status.installed) {
        text = tr("Claude Code no está instalado. BatCode lo usa en segundo plano para hablar con Claude con tu "
                  "suscripción (Pro o Max), sin claves de API.");
        action = tr("Instalar Claude Code");
    } else if (m_statusKnown && !m_status.error.isEmpty()) {
        text = tr("Claude Code no responde: %1").arg(m_status.error);
    } else if (m_statusKnown && !m_status.loggedIn) {
        text = tr("Inicia sesión una vez con tu cuenta de Claude. Se abrirá una terminal y después el navegador; "
                  "al terminar, vuelve aquí.");
        action = tr("Iniciar sesión");
    } else if (m_root.isEmpty()) {
        text = tr("Abre una carpeta para que Claude trabaje sobre tu proyecto (sin carpeta usa la del archivo activo).");
        action = tr("Abrir carpeta…");
        check = false;
    }
    m_banner->setVisible(!text.isEmpty());
    m_bannerText->setText(text);
    m_bannerAction->setVisible(!action.isEmpty());
    m_bannerAction->setText(action);
    m_bannerCheck->setVisible(check);
}

void ChatPanel::updateMcpChips(const QJsonArray &servers)
{
    m_mcpServers = servers;
    auto *layout = static_cast<QHBoxLayout *>(m_chips->layout());
    while (layout->count() > 1) {
        QLayoutItem *item = layout->takeAt(0);
        delete item->widget();
        delete item;
    }
    const Theme::Colors &c = Theme::colors();
    for (const QJsonValue &v : servers) {
        const QJsonObject s = v.toObject();
        const QString name = s.value(QStringLiteral("name")).toString();
        const QString status = s.value(QStringLiteral("status")).toString();
        const QColor color = status == QLatin1String("connected") ? c.added
                             : status == QLatin1String("failed")  ? c.removed
                                                                  : c.modified;
        auto *chip = new QLabel(QStringLiteral("<span style='color:%1'>●</span> %2").arg(color.name(), name.toHtmlEscaped()), m_chips);
        chip->setObjectName(QStringLiteral("chatMuted"));
        QString tip = QStringLiteral("%1: %2").arg(name, status);
        if (status != QLatin1String("connected") && name.contains(QLatin1String("unreal"), Qt::CaseInsensitive))
            tip += QLatin1Char('\n') + tr("Abre Unreal Editor con el plugin Unreal MCP activado.");
        chip->setToolTip(tip);
        layout->insertWidget(layout->count() - 1, chip);
    }
    m_chips->setVisible(!servers.isEmpty());
}

void ChatPanel::login()
{
    if (ClaudeCli::executable().isEmpty()) {
        install();
        return;
    }
    Q_EMIT terminalCommandRequested(workingDirectory(), ClaudeCli::loginCommand());
    checkAccount(true);
}

void ChatPanel::install()
{
    Q_EMIT terminalCommandRequested(QDir::homePath(), ClaudeCli::installCommand());
    checkAccount(true);
}
