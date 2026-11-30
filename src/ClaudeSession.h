#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QStringList>

class QProcess;

// Una conversación con Claude: un proceso `claude -p` en modo stream-json que queda
// vivo entre mensajes. Los permisos de herramientas llegan como control_request y se
// responden desde el chat; al cambiar de modelo, esfuerzo o modo con el chat en reposo
// el proceso se relanza con --resume y la conversación continúa.
class ClaudeSession : public QObject
{
    Q_OBJECT
public:
    enum class Mode { Ask, Agent, Plan };

    struct Options {
        QString workingDirectory;
        Mode mode = Mode::Agent;
        QString model;          // alias ("opus", "sonnet"…) o nombre completo; vacío = el de la cuenta
        QString effort;         // low, medium, high, xhigh, max; vacío = por defecto
        QString systemPrompt;   // se añade al de Claude Code (--append-system-prompt)
        QStringList mcpConfigs; // archivos JSON con "mcpServers"
        QStringList allowedTools; // reglas que no preguntan ("Bash(git status:*)", "mcp__batcode")
        bool operator==(const Options &o) const;
        bool operator!=(const Options &o) const { return !(*this == o); }
    };

    explicit ClaudeSession(QObject *parent = nullptr);
    ~ClaudeSession() override;

    Options options() const { return m_options; }
    void setOptions(const Options &options);

    // Identificador de la conversación de Claude Code (sirve para --resume)
    QString sessionId() const { return m_sessionId; }
    bool hasHistory() const { return m_hasHistory; }
    void setSession(const QString &sessionId, bool hasHistory);

    bool isRunning() const;
    bool isBusy() const { return m_busy; }
    // false = la CLI no admite preguntar permisos por stdio: los usos denegados llegan
    // en el resultado (permission_denials) y el chat ofrece permitirlos y reintentar
    bool interactivePermissions() const { return m_stdioPermissions; }

    // attachments: bloques de contenido extra (imágenes en base64) que van antes del texto
    bool send(const QString &text, const QJsonArray &attachments = QJsonArray());
    void interrupt();
    void stop();   // termina el proceso (la conversación se puede retomar)

    void allowTool(const QString &requestId, const QJsonObject &input);
    void denyTool(const QString &requestId, const QString &message, bool interruptTurn = false);
    // Cambia el modo del proceso en marcha sin relanzarlo (Plan <-> Agent)
    void switchMode(Mode mode);

    static QString modeArgument(Mode mode);
    QStringList arguments() const;   // opciones de la línea de comandos (sin modo ni sesión)

Q_SIGNALS:
    void initialized(const QJsonObject &init);        // system/init: modelo, servidores MCP…
    void modelsReceived(const QJsonArray &models);    // modelos de la cuenta (respuesta a initialize)
    void textDelta(const QString &text);
    void thinkingDelta(const QString &text);
    void assistantMessage(const QJsonObject &message); // mensaje completo: text, thinking, tool_use
    void toolResult(const QString &toolUseId, const QString &text, bool isError);
    void permissionRequested(const QString &requestId, const QString &toolName, const QJsonObject &input,
                             const QString &toolUseId);
    void permissionCancelled(const QString &requestId);
    void statusMessage(const QString &text);
    void turnFinished(const QJsonObject &result);
    void busyChanged(bool busy);
    void sessionChanged(const QString &sessionId);
    void failed(const QString &message);

private:
    bool start();
    void stopProcess();
    void readStdout();
    void handleLine(const QByteArray &line);
    void handleControlRequest(const QJsonObject &obj);
    void handleControlResponse(const QJsonObject &obj);
    void processFinished(int code);
    void write(const QJsonObject &obj);
    QString sendControlRequest(const QJsonObject &request, const QString &kind);
    void respondControl(const QString &requestId, const QJsonObject &response);
    void setBusy(bool busy);

    Options m_options;
    QStringList m_runningArgs;   // argumentos del proceso en marcha (sin el modo de permisos)
    QString m_runningCwd;
    Mode m_runningMode = Mode::Agent;
    QProcess *m_process = nullptr;
    QByteArray m_stdout;
    QByteArray m_stderr;
    QString m_sessionId;
    bool m_hasHistory = false;
    bool m_busy = false;
    bool m_gotOutput = false;   // el proceso ya respondió algo (descarta un fallo de arranque)
    bool m_stopping = false;
    bool m_stdioPermissions = true;
    QSet<QString> m_unsupportedFlags;   // opciones que esta versión de la CLI rechazó
    QString m_unsentMessage;            // se reenvía si la CLI se relanza al arrancar
    QJsonArray m_unsentAttachments;
    int m_startAttempts = 0;
    int m_requestCounter = 0;
    QHash<QString, QString> m_pendingControl;   // request_id -> tipo
    QSet<QString> m_openPermissions;
};
