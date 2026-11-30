#include "ClaudeSession.h"

#include "ClaudeCli.h"

#include <QDir>
#include <QJsonDocument>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>
#include <QUuid>

namespace {

const QStringList kAskTools{QStringLiteral("Read"), QStringLiteral("Grep"), QStringLiteral("Glob"),
                            QStringLiteral("WebFetch"), QStringLiteral("WebSearch")};

QString toolResultText(const QJsonValue &content)
{
    if (content.isString())
        return content.toString();
    QStringList parts;
    for (const QJsonValue &v : content.toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("type")).toString() == QLatin1String("text"))
            parts << o.value(QStringLiteral("text")).toString();
        else if (o.value(QStringLiteral("type")).toString() == QLatin1String("image"))
            parts << QStringLiteral("[imagen]");
    }
    return parts.join(QLatin1Char('\n'));
}

} // namespace

bool ClaudeSession::Options::operator==(const Options &o) const
{
    return workingDirectory == o.workingDirectory && mode == o.mode && model == o.model && effort == o.effort
           && systemPrompt == o.systemPrompt && mcpConfigs == o.mcpConfigs && allowedTools == o.allowedTools;
}

ClaudeSession::ClaudeSession(QObject *parent)
    : QObject(parent)
    , m_sessionId(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
}

ClaudeSession::~ClaudeSession()
{
    stopProcess();
}

void ClaudeSession::setOptions(const Options &options)
{
    m_options = options;
}

void ClaudeSession::setSession(const QString &sessionId, bool hasHistory)
{
    if (isRunning())
        stopProcess();
    m_sessionId = sessionId.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : sessionId;
    m_hasHistory = hasHistory && !sessionId.isEmpty();
}

bool ClaudeSession::isRunning() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

QString ClaudeSession::modeArgument(Mode mode)
{
    switch (mode) {
    case Mode::Agent:
        return QStringLiteral("acceptEdits");
    case Mode::Plan:
        return QStringLiteral("plan");
    case Mode::Ask:
        break;
    }
    return QStringLiteral("default");
}

QStringList ClaudeSession::arguments() const
{
    QStringList args{QStringLiteral("-p"),
                     QStringLiteral("--input-format"), QStringLiteral("stream-json"),
                     QStringLiteral("--output-format"), QStringLiteral("stream-json"),
                     QStringLiteral("--verbose")};
    auto flag = [&](const char *name) {
        const QString f = QLatin1String(name);
        if (m_unsupportedFlags.contains(f))
            return false;
        args << f;
        return true;
    };
    flag("--include-partial-messages");
    if (m_stdioPermissions && flag("--permission-prompt-tool"))
        args << QStringLiteral("stdio");
    if (!m_options.model.isEmpty() && flag("--model"))
        args << m_options.model;
    if (!m_options.effort.isEmpty() && flag("--effort"))
        args << m_options.effort;
    // Ask solo puede leer y buscar: sin editar ni ejecutar comandos
    if (m_options.mode == Mode::Ask && flag("--tools"))
        args << kAskTools.join(QLatin1Char(','));
    if (!m_options.systemPrompt.isEmpty() && flag("--append-system-prompt"))
        args << m_options.systemPrompt;
    if (!m_options.mcpConfigs.isEmpty() && flag("--mcp-config"))
        args << m_options.mcpConfigs;
    if (!m_options.allowedTools.isEmpty() && flag("--allowedTools"))
        args << m_options.allowedTools;
    return args;
}

bool ClaudeSession::start()
{
    const QStringList args = arguments();
    QStringList full = args;
    if (!m_unsupportedFlags.contains(QStringLiteral("--permission-mode")))
        full << QStringLiteral("--permission-mode") << modeArgument(m_options.mode);
    // La conversación: nueva con un id conocido o retomada (no cuenta al comparar argumentos)
    if (m_hasHistory)
        full << QStringLiteral("--resume") << m_sessionId;
    else if (!m_unsupportedFlags.contains(QStringLiteral("--session-id")))
        full << QStringLiteral("--session-id") << m_sessionId;
    QString program;
    QStringList fullArgs;
    if (!ClaudeCli::resolveCommand(full, &program, &fullArgs)) {
        Q_EMIT failed(tr("No se encontró Claude Code (el comando «claude»)."));
        return false;
    }
    m_process = new QProcess(this);
    m_process->setProcessEnvironment(ClaudeCli::environment());
    m_process->setWorkingDirectory(m_options.workingDirectory.isEmpty() ? QDir::homePath() : m_options.workingDirectory);
    m_process->setProgram(program);
    m_process->setArguments(fullArgs);
    m_stdout.clear();
    m_stderr.clear();
    m_gotOutput = false;
    m_stopping = false;
    m_pendingControl.clear();
    m_openPermissions.clear();
    QProcess *p = m_process;
    connect(p, &QProcess::readyReadStandardOutput, this, [this, p] {
        if (p == m_process)
            readStdout();
    });
    connect(p, &QProcess::readyReadStandardError, this, [this, p] {
        if (p != m_process)
            return;
        m_stderr += p->readAllStandardError();
        if (m_stderr.size() > 16384)
            m_stderr = m_stderr.right(16384);
    });
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus st) {
        if (p == m_process)
            processFinished(st == QProcess::NormalExit ? code : -1);
        p->deleteLater();
    });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart || p != m_process)
            return;
        m_process = nullptr;
        p->deleteLater();
        setBusy(false);
        Q_EMIT failed(tr("No se pudo iniciar Claude Code: %1").arg(p->errorString()));
    });
    p->start();
    if (!p->waitForStarted(10000)) {
        if (m_process == p) {
            m_process = nullptr;
            p->kill();
            p->deleteLater();
            setBusy(false);
            Q_EMIT failed(tr("No se pudo iniciar Claude Code: %1").arg(p->errorString()));
        }
        return false;
    }
    m_runningArgs = args;
    m_runningCwd = m_options.workingDirectory;
    m_runningMode = m_options.mode;
    // Igual que el SDK: pide la lista de modelos y comandos de la cuenta
    sendControlRequest(QJsonObject{{QStringLiteral("subtype"), QStringLiteral("initialize")}}, QStringLiteral("initialize"));
    return true;
}

void ClaudeSession::stopProcess()
{
    if (!m_process)
        return;
    QProcess *p = m_process;
    m_process = nullptr;
    m_stopping = true;
    p->disconnect(this);
    if (p->state() != QProcess::NotRunning) {
        // Cerrar stdin es la forma limpia de terminar: la CLI guarda la conversación y sale
        p->closeWriteChannel();
        if (!p->waitForFinished(1500)) {
            p->terminate();
            if (!p->waitForFinished(1000))
                p->kill();
        }
    }
    p->deleteLater();
    m_openPermissions.clear();
    setBusy(false);
}

void ClaudeSession::stop()
{
    stopProcess();
}

bool ClaudeSession::send(const QString &text, const QJsonArray &attachments)
{
    if (m_busy)
        return false;
    // Cambió algo que solo se puede pasar al arrancar: se relanza y sigue con --resume
    if (isRunning() && (arguments() != m_runningArgs || m_options.workingDirectory != m_runningCwd))
        stopProcess();
    if (isRunning() && m_runningMode != m_options.mode) {
        if ((m_runningMode == Mode::Ask) != (m_options.mode == Mode::Ask))
            stopProcess();
        else
            switchMode(m_options.mode);
    }
    m_unsentMessage = text;
    m_unsentAttachments = attachments;
    m_startAttempts = 0;
    setBusy(true);
    if (!isRunning() && !start())
        return false;
    QJsonArray content = attachments;
    content.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), text}});
    const QJsonObject message{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), content}};
    write(QJsonObject{{QStringLiteral("type"), QStringLiteral("user")},
                      {QStringLiteral("message"), message},
                      {QStringLiteral("parent_tool_use_id"), QJsonValue::Null},
                      {QStringLiteral("session_id"), m_sessionId}});
    return true;
}

void ClaudeSession::interrupt()
{
    if (!m_busy || !isRunning())
        return;
    sendControlRequest(QJsonObject{{QStringLiteral("subtype"), QStringLiteral("interrupt")}}, QStringLiteral("interrupt"));
    // Si la CLI no corta el turno, se detiene el proceso (la conversación queda guardada)
    QPointer<QProcess> p(m_process);
    QTimer::singleShot(5000, this, [this, p] {
        if (!m_busy || !p || p != m_process)
            return;
        stopProcess();
        Q_EMIT turnFinished(QJsonObject{{QStringLiteral("subtype"), QStringLiteral("interrupted")}});
    });
}

void ClaudeSession::allowTool(const QString &requestId, const QJsonObject &input)
{
    if (!m_openPermissions.remove(requestId))
        return;
    respondControl(requestId, QJsonObject{{QStringLiteral("behavior"), QStringLiteral("allow")},
                                          {QStringLiteral("updatedInput"), input}});
}

void ClaudeSession::denyTool(const QString &requestId, const QString &message, bool interruptTurn)
{
    if (!m_openPermissions.remove(requestId))
        return;
    QJsonObject r{{QStringLiteral("behavior"), QStringLiteral("deny")},
                  {QStringLiteral("message"), message.isEmpty() ? tr("El usuario denegó el permiso.") : message}};
    if (interruptTurn)
        r.insert(QStringLiteral("interrupt"), true);
    respondControl(requestId, r);
}

void ClaudeSession::switchMode(Mode mode)
{
    m_options.mode = mode;
    if (!isRunning() || (m_runningMode == Mode::Ask) != (mode == Mode::Ask))
        return;
    sendControlRequest(QJsonObject{{QStringLiteral("subtype"), QStringLiteral("set_permission_mode")},
                                   {QStringLiteral("mode"), modeArgument(mode)}},
                       QStringLiteral("mode"));
    m_runningMode = mode;
}

void ClaudeSession::write(const QJsonObject &obj)
{
    if (!m_process)
        return;
    m_process->write(QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n');
}

QString ClaudeSession::sendControlRequest(const QJsonObject &request, const QString &kind)
{
    const QString id = QStringLiteral("batcode_%1_%2").arg(++m_requestCounter).arg(kind);
    m_pendingControl.insert(id, kind);
    write(QJsonObject{{QStringLiteral("type"), QStringLiteral("control_request")},
                      {QStringLiteral("request_id"), id},
                      {QStringLiteral("request"), request}});
    return id;
}

void ClaudeSession::respondControl(const QString &requestId, const QJsonObject &response)
{
    write(QJsonObject{{QStringLiteral("type"), QStringLiteral("control_response")},
                      {QStringLiteral("response"), QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")},
                                                               {QStringLiteral("request_id"), requestId},
                                                               {QStringLiteral("response"), response}}}});
}

void ClaudeSession::setBusy(bool busy)
{
    if (m_busy == busy)
        return;
    m_busy = busy;
    Q_EMIT busyChanged(busy);
}

void ClaudeSession::readStdout()
{
    m_stdout += m_process->readAllStandardOutput();
    int nl;
    while ((nl = m_stdout.indexOf('\n')) >= 0) {
        const QByteArray line = m_stdout.left(nl).trimmed();
        m_stdout.remove(0, nl + 1);
        if (!line.isEmpty())
            handleLine(line);
        if (!m_process)
            return;
    }
}

void ClaudeSession::handleLine(const QByteArray &line)
{
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (!doc.isObject())
        return;
    if (!m_gotOutput) {
        m_gotOutput = true;
        m_unsentMessage.clear();
        m_unsentAttachments = QJsonArray();
    }
    const QJsonObject obj = doc.object();
    const QString type = obj.value(QStringLiteral("type")).toString();
    const bool subagent = !obj.value(QStringLiteral("parent_tool_use_id")).isNull()
                          && !obj.value(QStringLiteral("parent_tool_use_id")).isUndefined();

    if (type == QLatin1String("system")) {
        const QString subtype = obj.value(QStringLiteral("subtype")).toString();
        if (subtype == QLatin1String("init")) {
            const QString id = obj.value(QStringLiteral("session_id")).toString();
            if (!id.isEmpty() && id != m_sessionId) {
                m_sessionId = id;
                Q_EMIT sessionChanged(id);
            }
            Q_EMIT initialized(obj);
        } else if (subtype == QLatin1String("api_retry")) {
            Q_EMIT statusMessage(tr("Reintentando la conexión con Claude (intento %1)…")
                                     .arg(obj.value(QStringLiteral("attempt")).toInt()));
        } else if (subtype == QLatin1String("compact_boundary")) {
            Q_EMIT statusMessage(tr("Conversación resumida para liberar contexto."));
        }
    } else if (type == QLatin1String("stream_event")) {
        if (subagent)
            return;
        const QJsonObject event = obj.value(QStringLiteral("event")).toObject();
        if (event.value(QStringLiteral("type")).toString() != QLatin1String("content_block_delta"))
            return;
        const QJsonObject delta = event.value(QStringLiteral("delta")).toObject();
        const QString dt = delta.value(QStringLiteral("type")).toString();
        if (dt == QLatin1String("text_delta"))
            Q_EMIT textDelta(delta.value(QStringLiteral("text")).toString());
        else if (dt == QLatin1String("thinking_delta"))
            Q_EMIT thinkingDelta(delta.value(QStringLiteral("thinking")).toString());
    } else if (type == QLatin1String("assistant")) {
        // Los errores de la API ("Not logged in"…) llegan también en el result, que es donde se muestran
        if (!subagent && !obj.value(QStringLiteral("is_api_error_message")).toBool())
            Q_EMIT assistantMessage(obj.value(QStringLiteral("message")).toObject());
    } else if (type == QLatin1String("user")) {
        const QJsonValue content = obj.value(QStringLiteral("message")).toObject().value(QStringLiteral("content"));
        for (const QJsonValue &v : content.toArray()) {
            const QJsonObject block = v.toObject();
            if (block.value(QStringLiteral("type")).toString() != QLatin1String("tool_result"))
                continue;
            Q_EMIT toolResult(block.value(QStringLiteral("tool_use_id")).toString(),
                              toolResultText(block.value(QStringLiteral("content"))),
                              block.value(QStringLiteral("is_error")).toBool());
        }
    } else if (type == QLatin1String("result")) {
        m_hasHistory = true;
        const QString id = obj.value(QStringLiteral("session_id")).toString();
        if (!id.isEmpty() && id != m_sessionId) {
            m_sessionId = id;
            Q_EMIT sessionChanged(id);
        }
        m_openPermissions.clear();
        setBusy(false);
        Q_EMIT turnFinished(obj);
    } else if (type == QLatin1String("control_request")) {
        handleControlRequest(obj);
    } else if (type == QLatin1String("control_response")) {
        handleControlResponse(obj);
    } else if (type == QLatin1String("control_cancel_request")) {
        const QString id = obj.value(QStringLiteral("request_id")).toString();
        if (m_openPermissions.remove(id))
            Q_EMIT permissionCancelled(id);
    }
}

void ClaudeSession::handleControlRequest(const QJsonObject &obj)
{
    const QString id = obj.value(QStringLiteral("request_id")).toString();
    const QJsonObject request = obj.value(QStringLiteral("request")).toObject();
    const QString subtype = request.value(QStringLiteral("subtype")).toString();
    if (subtype == QLatin1String("can_use_tool")) {
        const QString tool = request.value(QStringLiteral("tool_name")).toString();
        const QJsonObject input = request.value(QStringLiteral("input")).toObject();
        m_openPermissions.insert(id);
        // Las herramientas de BatCode solo leen el editor o mueven el cursor
        if (tool.startsWith(QLatin1String("mcp__batcode__"))) {
            allowTool(id, input);
            return;
        }
        Q_EMIT permissionRequested(id, tool, input, request.value(QStringLiteral("tool_use_id")).toString());
        return;
    }
    write(QJsonObject{{QStringLiteral("type"), QStringLiteral("control_response")},
                      {QStringLiteral("response"), QJsonObject{{QStringLiteral("subtype"), QStringLiteral("error")},
                                                               {QStringLiteral("request_id"), id},
                                                               {QStringLiteral("error"), QStringLiteral("BatCode no admite «%1»").arg(subtype)}}}});
}

void ClaudeSession::handleControlResponse(const QJsonObject &obj)
{
    const QJsonObject response = obj.value(QStringLiteral("response")).toObject();
    const QString id = response.value(QStringLiteral("request_id")).toString();
    const QString kind = m_pendingControl.take(id);
    const bool ok = response.value(QStringLiteral("subtype")).toString() == QLatin1String("success");
    if (kind == QLatin1String("initialize") && ok) {
        const QJsonArray models = response.value(QStringLiteral("response")).toObject().value(QStringLiteral("models")).toArray();
        if (!models.isEmpty())
            Q_EMIT modelsReceived(models);
    } else if (kind == QLatin1String("mode") && !ok) {
        // Sin cambio en caliente: el próximo mensaje relanza el proceso con el modo nuevo
        m_runningMode = m_options.mode == Mode::Plan ? Mode::Agent : Mode::Plan;
        m_runningArgs.clear();
    }
}

void ClaudeSession::processFinished(int code)
{
    m_process = nullptr;
    m_openPermissions.clear();
    const QString err = QString::fromUtf8(m_stderr).trimmed();
    if (m_stopping)
        return;

    // Fallo al arrancar por una opción que esta versión de la CLI no conoce: se quita y se reintenta
    if (!m_gotOutput && !m_unsentMessage.isEmpty() && m_startAttempts < 6) {
        bool retry = false;
        static const QRegularExpression unknown(QStringLiteral("unknown option '(--[A-Za-z-]+)'"));
        const QRegularExpressionMatch m = unknown.match(err);
        if (m.hasMatch()) {
            const QString f = m.captured(1);
            m_unsupportedFlags.insert(f);
            if (f == QLatin1String("--permission-prompt-tool"))
                m_stdioPermissions = false;
            retry = true;
        } else if (m_stdioPermissions && err.contains(QLatin1String("permission-prompt-tool"))) {
            m_stdioPermissions = false;
            retry = true;
        } else if (m_hasHistory && err.contains(QLatin1String("No conversation found"), Qt::CaseInsensitive)) {
            // La conversación guardada ya no existe (se borró ~/.claude): se empieza otra
            m_hasHistory = false;
            m_sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            Q_EMIT sessionChanged(m_sessionId);
            retry = true;
        } else if (!m_hasHistory && err.contains(QLatin1String("already in use"), Qt::CaseInsensitive)) {
            m_hasHistory = true;
            retry = true;
        }
        if (retry) {
            ++m_startAttempts;
            const QString text = m_unsentMessage;
            const QJsonArray attachments = m_unsentAttachments;
            setBusy(false);
            const int attempts = m_startAttempts;
            QTimer::singleShot(0, this, [this, text, attachments, attempts] {
                send(text, attachments);
                m_startAttempts = attempts;
            });
            return;
        }
    }

    const bool wasBusy = m_busy;
    setBusy(false);
    if (wasBusy || code != 0) {
        QString message = err.isEmpty() ? tr("Claude Code terminó inesperadamente (código %1).").arg(code)
                                        : err.right(1500);
        Q_EMIT failed(message);
    }
}
