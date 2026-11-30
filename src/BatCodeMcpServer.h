#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QObject>
#include <QPointer>

class QTcpServer;
class QTcpSocket;

// Lo que una ventana de BatCode ofrece a Claude a través del servidor MCP
class McpEditorHost
{
public:
    virtual ~McpEditorHost() = default;
    virtual QString mcpRootPath() const = 0;
    virtual QJsonObject mcpWorkspace() const = 0;
    virtual QJsonObject mcpActiveEditor() const = 0;
    // Texto actual de un archivo (con los cambios sin guardar si está abierto)
    virtual bool mcpEditorText(const QString &path, QString *text, bool *unsaved, QString *error) = 0;
    virtual bool mcpOpenFile(const QString &path, int line, int column, QString *error) = 0;
    virtual bool mcpSelectRange(const QString &path, int startLine, int endLine, QString *error) = 0;
};

// Servidor MCP (Streamable HTTP, solo respuestas JSON) en 127.0.0.1. Lo usan los chats
// de BatCode y cualquier cliente MCP (Claude Code en una terminal, Claude Desktop…)
// para ver el proyecto abierto, el archivo activo, la selección y el estado de Git.
// Pide un token Bearer y rechaza peticiones con un Origin que no sea local.
class BatCodeMcpServer : public QObject
{
    Q_OBJECT
public:
    static BatCodeMcpServer *instance();

    bool ensureStarted();
    bool isListening() const;
    quint16 port() const;
    QString token() const { return m_token; }
    QString lastError() const { return m_lastError; }

    // Cada ventana se registra con una clave propia: /mcp/<clave> actúa sobre ella;
    // /mcp sobre la ventana activa
    QString registerHost(QWidget *window, McpEditorHost *host);
    void unregisterHost(QWidget *window);

    QString url(const QString &hostKey = QString()) const;
    // Entrada "batcode" para un .mcp.json / --mcp-config
    QJsonObject clientConfig(const QString &hostKey = QString()) const;

private:
    explicit BatCodeMcpServer(QObject *parent = nullptr);
    struct Host {
        QPointer<QWidget> window;
        McpEditorHost *host = nullptr;
        QString key;
    };
    struct Request {
        QByteArray method;
        QByteArray path;
        QHash<QByteArray, QByteArray> headers;   // nombres en minúsculas
        QByteArray body;
    };

    void onNewConnection();
    void onReadyRead(QTcpSocket *socket);
    void handleRequest(QTcpSocket *socket, const Request &request);
    void reply(QTcpSocket *socket, int status, const QByteArray &body, const QByteArray &contentType = "application/json",
               const QList<QPair<QByteArray, QByteArray>> &extraHeaders = {});
    QJsonObject handleRpc(const QJsonObject &message, const QString &hostKey, bool *isNotification);
    QJsonObject callTool(const QString &name, const QJsonObject &args, McpEditorHost *host);
    McpEditorHost *hostFor(const QString &key);
    static QJsonArray toolList();

    QTcpServer *m_server = nullptr;
    QString m_token;
    QString m_lastError;
    QList<Host> m_hosts;
    int m_hostCounter = 0;
};
