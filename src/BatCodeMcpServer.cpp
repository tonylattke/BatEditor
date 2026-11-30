#include "BatCodeMcpServer.h"

#include "GitRepository.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QUuid>
#include <QWidget>

namespace {

constexpr quint16 kDefaultPort = 8770;
constexpr int kMaxBody = 8 * 1024 * 1024;
constexpr int kMaxDiff = 400 * 1024;
const char *kProtocolVersion = "2025-06-18";

QJsonObject schema(const QJsonObject &properties = {}, const QStringList &required = {})
{
    QJsonObject s{{QStringLiteral("type"), QStringLiteral("object")}, {QStringLiteral("properties"), properties}};
    if (!required.isEmpty())
        s.insert(QStringLiteral("required"), QJsonArray::fromStringList(required));
    return s;
}

QJsonObject prop(const char *type, const QString &description)
{
    return QJsonObject{{QStringLiteral("type"), QLatin1String(type)}, {QStringLiteral("description"), description}};
}

QJsonObject tool(const char *name, const QString &description, const QJsonObject &inputSchema, bool readOnly)
{
    return QJsonObject{{QStringLiteral("name"), QLatin1String(name)},
                       {QStringLiteral("description"), description},
                       {QStringLiteral("inputSchema"), inputSchema},
                       {QStringLiteral("annotations"), QJsonObject{{QStringLiteral("readOnlyHint"), readOnly}}}};
}

QJsonObject textResult(const QString &text, bool isError = false)
{
    QJsonObject r{{QStringLiteral("content"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                                     {QStringLiteral("text"), text}}}}};
    if (isError)
        r.insert(QStringLiteral("isError"), true);
    return r;
}

QJsonObject jsonResult(const QJsonObject &o)
{
    return textResult(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Indented)));
}

QJsonObject rpcError(const QJsonValue &id, int code, const QString &message)
{
    return QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                       {QStringLiteral("id"), id},
                       {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}}}};
}

QByteArray statusText(int status)
{
    switch (status) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    default: return "Error";
    }
}

// Solo navegadores en la propia máquina (o ningún Origin, como hacen las CLI)
bool originAllowed(const QByteArray &origin)
{
    if (origin.isEmpty() || origin == "null")
        return origin.isEmpty();
    const QString host = QUrl(QString::fromUtf8(origin)).host();
    return host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1") || host == QLatin1String("::1")
           || host == QLatin1String("[::1]");
}

QString statusCodeName(QChar c)
{
    switch (c.unicode()) {
    case 'A': return QStringLiteral("added");
    case 'M': return QStringLiteral("modified");
    case 'D': return QStringLiteral("deleted");
    case 'R': return QStringLiteral("renamed");
    case 'T': return QStringLiteral("typechange");
    case '?': return QStringLiteral("untracked");
    case 'U': return QStringLiteral("conflicted");
    default: return QString(c);
    }
}

} // namespace

BatCodeMcpServer *BatCodeMcpServer::instance()
{
    static BatCodeMcpServer *server = new BatCodeMcpServer(qApp);
    return server;
}

BatCodeMcpServer::BatCodeMcpServer(QObject *parent)
    : QObject(parent)
{
    QSettings settings;
    m_token = settings.value(QStringLiteral("mcp/token")).toString();
    if (m_token.size() < 32) {
        m_token = QUuid::createUuid().toString(QUuid::Id128) + QUuid::createUuid().toString(QUuid::Id128);
        settings.setValue(QStringLiteral("mcp/token"), m_token);
    }
}

bool BatCodeMcpServer::ensureStarted()
{
    if (m_server && m_server->isListening())
        return true;
    if (!m_server) {
        m_server = new QTcpServer(this);
        connect(m_server, &QTcpServer::newConnection, this, &BatCodeMcpServer::onNewConnection);
    }
    // Puerto fijo para que la configuración copiada a otros clientes siga valiendo; si está
    // ocupado (otra instancia, otro programa) se prueba con los siguientes
    const quint16 preferred = quint16(QSettings().value(QStringLiteral("mcp/port"), kDefaultPort).toUInt());
    for (quint16 p = preferred; p < preferred + 20; ++p) {
        if (m_server->listen(QHostAddress::LocalHost, p)) {
            m_lastError.clear();
            return true;
        }
    }
    if (m_server->listen(QHostAddress::LocalHost, 0)) {
        m_lastError.clear();
        return true;
    }
    m_lastError = m_server->errorString();
    return false;
}

bool BatCodeMcpServer::isListening() const
{
    return m_server && m_server->isListening();
}

quint16 BatCodeMcpServer::port() const
{
    return m_server ? m_server->serverPort() : 0;
}

QString BatCodeMcpServer::registerHost(QWidget *window, McpEditorHost *host)
{
    for (const Host &h : std::as_const(m_hosts))
        if (h.window == window)
            return h.key;
    Host h;
    h.window = window;
    h.host = host;
    h.key = QStringLiteral("w%1").arg(++m_hostCounter);
    m_hosts.append(h);
    return h.key;
}

void BatCodeMcpServer::unregisterHost(QWidget *window)
{
    for (int i = m_hosts.size() - 1; i >= 0; --i)
        if (!m_hosts[i].window || m_hosts[i].window == window)
            m_hosts.removeAt(i);
}

QString BatCodeMcpServer::url(const QString &hostKey) const
{
    QString u = QStringLiteral("http://127.0.0.1:%1/mcp").arg(port());
    if (!hostKey.isEmpty())
        u += QLatin1Char('/') + hostKey;
    return u;
}

QJsonObject BatCodeMcpServer::clientConfig(const QString &hostKey) const
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("http")},
                       {QStringLiteral("url"), url(hostKey)},
                       {QStringLiteral("headers"), QJsonObject{{QStringLiteral("Authorization"),
                                                                QStringLiteral("Bearer ") + m_token}}}};
}

McpEditorHost *BatCodeMcpServer::hostFor(const QString &key)
{
    unregisterHost(nullptr);   // limpia ventanas cerradas
    if (!key.isEmpty()) {
        for (const Host &h : std::as_const(m_hosts))
            if (h.key == key)
                return h.host;
    }
    // Sin clave (otro cliente): la ventana activa o, si BatCode no tiene el foco, la primera
    const QWidget *active = QApplication::activeWindow();
    for (const Host &h : std::as_const(m_hosts))
        if (h.window && h.window == active)
            return h.host;
    return m_hosts.isEmpty() ? nullptr : m_hosts.first().host;
}

void BatCodeMcpServer::onNewConnection()
{
    while (QTcpSocket *socket = m_server->nextPendingConnection()) {
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] { onReadyRead(socket); });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }
}

void BatCodeMcpServer::onReadyRead(QTcpSocket *socket)
{
    QByteArray buffer = socket->property("batcodeBuffer").toByteArray() + socket->readAll();
    // Varias peticiones pueden llegar por la misma conexión (keep-alive)
    for (;;) {
        const int headerEnd = buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            if (buffer.size() > 65536) {
                reply(socket, 400, "{}");
                socket->disconnectFromHost();
                return;
            }
            break;
        }
        const QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
        const QList<QByteArray> requestLine = lines.value(0).trimmed().split(' ');
        Request request;
        request.method = requestLine.value(0);
        request.path = requestLine.value(1);
        for (int i = 1; i < lines.size(); ++i) {
            const int colon = lines[i].indexOf(':');
            if (colon > 0)
                request.headers.insert(lines[i].left(colon).trimmed().toLower(), lines[i].mid(colon + 1).trimmed());
        }
        const int length = request.headers.value("content-length", "0").toInt();
        if (length < 0 || length > kMaxBody) {
            reply(socket, 413, "{}");
            socket->disconnectFromHost();
            return;
        }
        if (buffer.size() < headerEnd + 4 + length)
            break;
        request.body = buffer.mid(headerEnd + 4, length);
        buffer.remove(0, headerEnd + 4 + length);
        handleRequest(socket, request);
    }
    socket->setProperty("batcodeBuffer", buffer);
}

void BatCodeMcpServer::reply(QTcpSocket *socket, int status, const QByteArray &body, const QByteArray &contentType,
                             const QList<QPair<QByteArray, QByteArray>> &extraHeaders)
{
    QByteArray out = "HTTP/1.1 " + QByteArray::number(status) + ' ' + statusText(status) + "\r\n";
    if (!body.isEmpty())
        out += "Content-Type: " + contentType + "\r\n";
    out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    for (const auto &h : extraHeaders)
        out += h.first + ": " + h.second + "\r\n";
    out += "\r\n" + body;
    socket->write(out);
}

void BatCodeMcpServer::handleRequest(QTcpSocket *socket, const Request &request)
{
    if (!originAllowed(request.headers.value("origin"))) {
        reply(socket, 403, R"({"error":"origin not allowed"})");
        return;
    }
    const QByteArray auth = request.headers.value("authorization");
    if (auth != "Bearer " + m_token.toUtf8()) {
        reply(socket, 401, R"({"error":"unauthorized"})", "application/json",
              {{"WWW-Authenticate", "Bearer realm=\"BatCode\""}});
        return;
    }
    QByteArray path = request.path;
    const int query = path.indexOf('?');
    if (query >= 0)
        path.truncate(query);
    if (path != "/mcp" && !path.startsWith("/mcp/")) {
        reply(socket, 404, R"({"error":"not found"})");
        return;
    }
    const QString hostKey = QString::fromUtf8(path.mid(5));
    if (request.method == "DELETE") {
        reply(socket, 200, QByteArray());
        return;
    }
    // Sin flujo SSE iniciado por el servidor: el cliente usa solo POST
    if (request.method != "POST") {
        reply(socket, 405, QByteArray(), "application/json", {{"Allow", "POST, DELETE"}});
        return;
    }

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(request.body, &err);
    if (err.error != QJsonParseError::NoError) {
        reply(socket, 400, QJsonDocument(rpcError(QJsonValue::Null, -32700, QStringLiteral("Parse error"))).toJson(QJsonDocument::Compact));
        return;
    }
    QList<QPair<QByteArray, QByteArray>> headers;
    if (doc.isArray()) {
        QJsonArray responses;
        for (const QJsonValue &v : doc.array()) {
            bool notification = false;
            const QJsonObject r = handleRpc(v.toObject(), hostKey, &notification);
            if (!notification)
                responses.append(r);
        }
        if (responses.isEmpty())
            reply(socket, 202, QByteArray());
        else
            reply(socket, 200, QJsonDocument(responses).toJson(QJsonDocument::Compact));
        return;
    }
    bool notification = false;
    const QJsonObject message = doc.object();
    const QJsonObject response = handleRpc(message, hostKey, &notification);
    if (notification) {
        reply(socket, 202, QByteArray());
        return;
    }
    if (message.value(QStringLiteral("method")).toString() == QLatin1String("initialize"))
        headers.append({"Mcp-Session-Id", QUuid::createUuid().toString(QUuid::WithoutBraces).toUtf8()});
    reply(socket, 200, QJsonDocument(response).toJson(QJsonDocument::Compact), "application/json", headers);
}

QJsonObject BatCodeMcpServer::handleRpc(const QJsonObject &message, const QString &hostKey, bool *isNotification)
{
    const QJsonValue id = message.value(QStringLiteral("id"));
    const QString method = message.value(QStringLiteral("method")).toString();
    *isNotification = id.isUndefined();
    if (*isNotification)
        return QJsonObject();   // notifications/initialized, cancelled…
    auto ok = [&id](const QJsonObject &result) {
        return QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
                           {QStringLiteral("result"), result}};
    };
    const QJsonObject params = message.value(QStringLiteral("params")).toObject();
    if (method == QLatin1String("initialize")) {
        const QString requested = params.value(QStringLiteral("protocolVersion")).toString();
        return ok(QJsonObject{
            {QStringLiteral("protocolVersion"), requested.isEmpty() ? QLatin1String(kProtocolVersion) : requested},
            {QStringLiteral("capabilities"), QJsonObject{{QStringLiteral("tools"), QJsonObject{{QStringLiteral("listChanged"), false}}}}},
            {QStringLiteral("serverInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("batcode")},
                                                       {QStringLiteral("version"), QStringLiteral(BATCODE_VERSION)}}},
            {QStringLiteral("instructions"),
             QStringLiteral("BatCode is the user's code editor. Use these tools to see the open project, the file "
                            "the user is looking at, their selection, unsaved editor text and the Git status, and to "
                            "open files or highlight lines for the user.")}});
    }
    if (method == QLatin1String("ping"))
        return ok(QJsonObject());
    if (method == QLatin1String("tools/list"))
        return ok(QJsonObject{{QStringLiteral("tools"), toolList()}});
    if (method == QLatin1String("tools/call")) {
        McpEditorHost *host = hostFor(hostKey);
        if (!host)
            return ok(textResult(QStringLiteral("No BatCode window is open."), true));
        return ok(callTool(params.value(QStringLiteral("name")).toString(),
                           params.value(QStringLiteral("arguments")).toObject(), host));
    }
    if (method == QLatin1String("resources/list"))
        return ok(QJsonObject{{QStringLiteral("resources"), QJsonArray()}});
    if (method == QLatin1String("prompts/list"))
        return ok(QJsonObject{{QStringLiteral("prompts"), QJsonArray()}});
    return rpcError(id, -32601, QStringLiteral("Method not found: %1").arg(method));
}

QJsonArray BatCodeMcpServer::toolList()
{
    const QJsonObject path = prop("string", QStringLiteral("File path, absolute or relative to the project root"));
    return QJsonArray{
        tool("get_workspace",
             QStringLiteral("Project folder open in BatCode and the files open in editor tabs (marks unsaved ones and the active tab)."),
             schema(), true),
        tool("get_active_editor",
             QStringLiteral("File the user is looking at: path, language, cursor line/column, selected text with its line "
                            "range and the visible line range."),
             schema(), true),
        tool("get_editor_text",
             QStringLiteral("Current text of a file as shown in BatCode, including unsaved changes. Optional 1-based line range."),
             schema({{QStringLiteral("path"), path},
                     {QStringLiteral("startLine"), prop("integer", QStringLiteral("First line (1-based)"))},
                     {QStringLiteral("endLine"), prop("integer", QStringLiteral("Last line (inclusive)"))}},
                    {QStringLiteral("path")}),
             true),
        tool("open_file",
             QStringLiteral("Open a file in a BatCode tab and optionally move the cursor to a line/column so the user sees it."),
             schema({{QStringLiteral("path"), path},
                     {QStringLiteral("line"), prop("integer", QStringLiteral("Line (1-based)"))},
                     {QStringLiteral("column"), prop("integer", QStringLiteral("Column (1-based)"))}},
                    {QStringLiteral("path")}),
             false),
        tool("select_range",
             QStringLiteral("Open a file and select whole lines startLine..endLine to point the user at code."),
             schema({{QStringLiteral("path"), path},
                     {QStringLiteral("startLine"), prop("integer", QStringLiteral("First line (1-based)"))},
                     {QStringLiteral("endLine"), prop("integer", QStringLiteral("Last line (inclusive)"))}},
                    {QStringLiteral("path"), QStringLiteral("startLine"), QStringLiteral("endLine")}),
             false),
        tool("get_git_status",
             QStringLiteral("Git status of the project: branch, upstream, ahead/behind and staged/unstaged files."), schema(), true),
        tool("get_git_diff",
             QStringLiteral("Unified diff of working changes (staged=false) or of the index (staged=true), optionally for one file."),
             schema({{QStringLiteral("staged"), prop("boolean", QStringLiteral("Diff of staged changes instead of unstaged"))},
                     {QStringLiteral("path"), path}}),
             true),
    };
}

QJsonObject BatCodeMcpServer::callTool(const QString &name, const QJsonObject &args, McpEditorHost *host)
{
    const QString root = host->mcpRootPath();
    auto resolve = [&root](const QString &p) {
        if (p.isEmpty())
            return QString();
        const QString native = QDir::fromNativeSeparators(p);
        return QDir::cleanPath(QFileInfo(native).isAbsolute() || root.isEmpty() ? native : QDir(root).filePath(native));
    };
    QString error;

    if (name == QLatin1String("get_workspace"))
        return jsonResult(host->mcpWorkspace());
    if (name == QLatin1String("get_active_editor"))
        return jsonResult(host->mcpActiveEditor());
    if (name == QLatin1String("get_editor_text")) {
        const QString path = resolve(args.value(QStringLiteral("path")).toString());
        QString text;
        bool unsaved = false;
        if (!host->mcpEditorText(path, &text, &unsaved, &error))
            return textResult(error, true);
        const int start = args.value(QStringLiteral("startLine")).toInt(0);
        const int end = args.value(QStringLiteral("endLine")).toInt(0);
        if (start > 0 || end > 0) {
            const QStringList lines = text.split(QLatin1Char('\n'));
            const int from = qBound(1, start > 0 ? start : 1, int(lines.size()));
            const int to = qBound(from, end > 0 ? end : int(lines.size()), int(lines.size()));
            text = lines.mid(from - 1, to - from + 1).join(QLatin1Char('\n'));
        }
        return textResult(QStringLiteral("%1%2\n\n%3")
                              .arg(path, unsaved ? QStringLiteral(" (unsaved changes in BatCode)") : QString(), text));
    }
    if (name == QLatin1String("open_file")) {
        const QString path = resolve(args.value(QStringLiteral("path")).toString());
        if (!host->mcpOpenFile(path, args.value(QStringLiteral("line")).toInt(0), args.value(QStringLiteral("column")).toInt(0), &error))
            return textResult(error, true);
        return textResult(QStringLiteral("Opened %1").arg(path));
    }
    if (name == QLatin1String("select_range")) {
        const QString path = resolve(args.value(QStringLiteral("path")).toString());
        const int start = args.value(QStringLiteral("startLine")).toInt(1);
        const int end = args.value(QStringLiteral("endLine")).toInt(start);
        if (!host->mcpSelectRange(path, start, end, &error))
            return textResult(error, true);
        return textResult(QStringLiteral("Selected lines %1-%2 of %3").arg(start).arg(end).arg(path));
    }
    if (name == QLatin1String("get_git_status") || name == QLatin1String("get_git_diff")) {
        if (root.isEmpty())
            return textResult(QStringLiteral("No project folder is open in BatCode."), true);
        GitRepository repo;
        if (!repo.open(root))
            return textResult(QStringLiteral("%1 is not inside a Git repository.").arg(root), true);
        if (name == QLatin1String("get_git_status")) {
            const GitRepository::Status st = repo.status();
            auto entries = [](const QList<GitRepository::StatusEntry> &list) {
                QJsonArray a;
                for (const auto &e : list)
                    a.append(QJsonObject{{QStringLiteral("path"), e.path}, {QStringLiteral("status"), statusCodeName(e.code)}});
                return a;
            };
            QJsonObject o{{QStringLiteral("repository"), repo.workdir()},
                          {QStringLiteral("branch"), repo.branchName()},
                          {QStringLiteral("upstream"), repo.upstreamName()},
                          {QStringLiteral("staged"), entries(st.staged)},
                          {QStringLiteral("unstaged"), entries(st.unstaged)}};
            int ahead = 0, behind = 0;
            if (repo.aheadBehind(&ahead, &behind)) {
                o.insert(QStringLiteral("ahead"), ahead);
                o.insert(QStringLiteral("behind"), behind);
            }
            return jsonResult(o);
        }
        const bool staged = args.value(QStringLiteral("staged")).toBool(false);
        const QString onePath = args.value(QStringLiteral("path")).toString();
        QString out;
        if (!onePath.isEmpty()) {
            const QString rel = QDir(repo.workdir()).relativeFilePath(resolve(onePath));
            out = repo.diff(rel, staged);
        } else {
            for (const GitRepository::FileChange &c : repo.workingChanges(staged)) {
                out += QStringLiteral("diff --git a/%1 b/%2\n").arg(c.oldPath.isEmpty() ? c.path : c.oldPath, c.path);
                out += c.binary ? QStringLiteral("Binary file\n") : c.patch;
                if (!out.endsWith(QLatin1Char('\n')))
                    out += QLatin1Char('\n');
                if (out.size() > kMaxDiff)
                    break;
            }
        }
        if (out.size() > kMaxDiff)
            out = out.left(kMaxDiff) + QStringLiteral("\n… (diff truncated)");
        return textResult(out.isEmpty() ? QStringLiteral("No changes.") : out);
    }
    return textResult(QStringLiteral("Unknown tool: %1").arg(name), true);
}
