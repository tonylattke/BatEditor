#include "ClaudeCli.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

#include <memory>

namespace ClaudeCli {

namespace {

const char *kPathKey = "claude/executable";

QStringList extraDirs()
{
    const QString home = QDir::homePath();
    QStringList dirs{home + QStringLiteral("/.local/bin"), home + QStringLiteral("/.claude/local"),
                     home + QStringLiteral("/.claude/bin")};
#ifdef Q_OS_WIN
    const QString appData = qEnvironmentVariable("APPDATA");
    if (!appData.isEmpty())
        dirs << appData + QStringLiteral("/npm");
    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    if (!local.isEmpty())
        dirs << local + QStringLiteral("/Programs/claude");
#else
    dirs << home + QStringLiteral("/.npm-global/bin") << QStringLiteral("/usr/local/bin") << QStringLiteral("/opt/homebrew/bin");
#endif
    return dirs;
}

QString findIn(const QStringList &dirs)
{
#ifdef Q_OS_WIN
    const QStringList names{QStringLiteral("claude.exe"), QStringLiteral("claude.cmd")};
#else
    const QStringList names{QStringLiteral("claude")};
#endif
    for (const QString &dir : dirs)
        for (const QString &name : names) {
            const QFileInfo f(QDir(dir).filePath(name));
            if (f.isFile() && f.isExecutable())
                return f.absoluteFilePath();
        }
    return QString();
}

QString firstLine(const QByteArray &bytes)
{
    return QString::fromUtf8(bytes).trimmed().section(QLatin1Char('\n'), 0, 0).trimmed();
}

// Ejecuta `claude args` de forma asíncrona y entrega código de salida y salida completa
void run(QObject *context, const QStringList &args, int timeoutMs,
         const std::function<void(int code, const QByteArray &out, const QByteArray &err)> &done)
{
    QString program;
    QStringList fullArgs;
    if (!resolveCommand(args, &program, &fullArgs)) {
        done(-1, QByteArray(), QByteArray());
        return;
    }
    auto *p = new QProcess;
    p->setProcessEnvironment(environment());
    p->setProgram(program);
    p->setArguments(fullArgs);
    QPointer<QObject> guard(context);
    auto finished = std::make_shared<bool>(false);
    auto finish = [p, guard, done, finished](int code) {
        if (*finished)
            return;
        *finished = true;
        const QByteArray out = p->readAllStandardOutput();
        const QByteArray err = p->readAllStandardError();
        p->deleteLater();
        if (guard)
            done(code, out, err);
    };
    QObject::connect(p, &QProcess::finished, p, [finish](int code, QProcess::ExitStatus st) {
        finish(st == QProcess::NormalExit ? code : -1);
    });
    QObject::connect(p, &QProcess::errorOccurred, p, [p, finish](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            finish(-1);
        else if (e == QProcess::Timedout)
            p->kill();
    });
    p->start();
    p->closeWriteChannel();
    // Una CLI colgada (p. ej. esperando la red) no debe dejar el panel esperando
    QTimer::singleShot(timeoutMs, p, [p] { p->kill(); });
}

} // namespace

QString configuredPath()
{
    return QSettings().value(QLatin1String(kPathKey)).toString().trimmed();
}

void setConfiguredPath(const QString &path)
{
    if (path.trimmed().isEmpty())
        QSettings().remove(QLatin1String(kPathKey));
    else
        QSettings().setValue(QLatin1String(kPathKey), path.trimmed());
}

QString executable()
{
    const QString configured = configuredPath();
    if (!configured.isEmpty()) {
        const QFileInfo f(configured);
        if (f.isFile() && f.isExecutable())
            return f.absoluteFilePath();
        const QString found = QStandardPaths::findExecutable(configured);
        if (!found.isEmpty())
            return found;
    }
    const QString inPath = QStandardPaths::findExecutable(QStringLiteral("claude"));
    if (!inPath.isEmpty())
        return inPath;
    return findIn(extraDirs());
}

bool resolveCommand(const QStringList &args, QString *program, QStringList *fullArgs)
{
    const QString exe = executable();
    if (exe.isEmpty())
        return false;
#ifdef Q_OS_WIN
    if (exe.endsWith(QLatin1String(".cmd"), Qt::CaseInsensitive) || exe.endsWith(QLatin1String(".bat"), Qt::CaseInsensitive)) {
        // Instalación con npm: el .cmd solo llama a node con el cli.js del paquete. Lanzarlo
        // directamente evita pasar los argumentos (JSON, prompts…) por las comillas de cmd.exe
        const QString cli = QFileInfo(exe).absolutePath()
                            + QStringLiteral("/node_modules/@anthropic-ai/claude-code/cli.js");
        QString node = QFileInfo(exe).absolutePath() + QStringLiteral("/node.exe");
        if (!QFileInfo::exists(node))
            node = QStandardPaths::findExecutable(QStringLiteral("node"));
        if (QFileInfo::exists(cli) && !node.isEmpty()) {
            *program = node;
            *fullArgs = QStringList{cli} + args;
            return true;
        }
        *program = QStringLiteral("cmd.exe");
        *fullArgs = QStringList{QStringLiteral("/c"), exe} + args;
        return true;
    }
#endif
    *program = exe;
    *fullArgs = args;
    return true;
}

QProcessEnvironment environment()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifdef Q_OS_WIN
    const QChar sep = QLatin1Char(';');
#else
    const QChar sep = QLatin1Char(':');
#endif
    QStringList path = env.value(QStringLiteral("PATH")).split(sep, Qt::SkipEmptyParts);
    for (const QString &dir : extraDirs()) {
        const QString native = QDir::toNativeSeparators(dir);
        if (QFileInfo(dir).isDir() && !path.contains(native))
            path.append(native);
    }
    const QString exe = executable();
    if (!exe.isEmpty()) {
        const QString exeDir = QDir::toNativeSeparators(QFileInfo(exe).absolutePath());
        if (!path.contains(exeDir))
            path.prepend(exeDir);
    }
    env.insert(QStringLiteral("PATH"), path.join(sep));
    // BatCode puede abrirse desde una terminal con Claude Code: sus variables harían que la
    // CLI se negara a arrancar ("nested session") o heredara su configuración
    for (const char *name : {"CLAUDECODE", "CLAUDE_CODE_ENTRYPOINT", "CLAUDE_CODE_SSE_PORT"})
        env.remove(QLatin1String(name));
    env.insert(QStringLiteral("CLAUDE_CODE_ENTRYPOINT"), QStringLiteral("sdk-cli"));
    return env;
}

void queryStatus(QObject *context, const std::function<void(const Status &)> &done)
{
    if (executable().isEmpty()) {
        done(Status{});
        return;
    }
    QPointer<QObject> guard(context);
    run(context, {QStringLiteral("--version")}, 15000, [guard, done](int code, const QByteArray &out, const QByteArray &err) {
        Status st;
        st.installed = true;
        if (code != 0) {
            st.error = firstLine(err.isEmpty() ? out : err);
            if (st.error.isEmpty())
                st.error = QObject::tr("No se pudo ejecutar «claude --version».");
            done(st);
            return;
        }
        st.version = firstLine(out);
        if (!guard)
            return;
        run(guard, {QStringLiteral("auth"), QStringLiteral("status")}, 20000,
            [st, done](int code, const QByteArray &out, const QByteArray &err) mutable {
                const QJsonObject o = QJsonDocument::fromJson(out.trimmed()).object();
                if (!o.isEmpty()) {
                    st.loggedIn = o.value(QStringLiteral("loggedIn")).toBool(code == 0);
                    st.authMethod = o.value(QStringLiteral("authMethod")).toString();
                    for (const char *k : {"email", "emailAddress", "account", "orgName", "organization"}) {
                        const QString v = o.value(QLatin1String(k)).toString();
                        if (!v.isEmpty()) {
                            st.account = v;
                            break;
                        }
                    }
                    for (const char *k : {"subscriptionType", "subscription", "plan"}) {
                        const QString v = o.value(QLatin1String(k)).toString();
                        if (!v.isEmpty()) {
                            st.subscription = v;
                            break;
                        }
                    }
                } else {
                    // Versiones sin salida JSON: el código de salida indica si hay sesión
                    st.loggedIn = code == 0;
                    if (code != 0 && code != 1)
                        st.error = firstLine(err.isEmpty() ? out : err);
                }
                done(st);
            });
    });
}

void logout(QObject *context, const std::function<void(bool, const QString &)> &done)
{
    run(context, {QStringLiteral("auth"), QStringLiteral("logout")}, 20000,
        [done](int code, const QByteArray &out, const QByteArray &err) {
            done(code == 0, QString::fromUtf8(out + err).trimmed());
        });
}

QString loginCommand()
{
    const QString exe = executable();
    const QString program = exe.isEmpty() ? QStringLiteral("claude") : QDir::toNativeSeparators(exe);
#ifdef Q_OS_WIN
    return QStringLiteral("\"%1\" auth login").arg(program);
#else
    return QStringLiteral("'%1' auth login").arg(QString(program).replace(QLatin1Char('\''), QLatin1String("'\\''")));
#endif
}

QString installCommand()
{
#ifdef Q_OS_WIN
    return QStringLiteral("powershell -NoProfile -ExecutionPolicy Bypass -Command \"irm https://claude.ai/install.ps1 | iex\"");
#else
    return QStringLiteral("curl -fsSL https://claude.ai/install.sh | bash");
#endif
}

} // namespace ClaudeCli
