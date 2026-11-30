#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <functional>

class QObject;

// La CLI de Claude Code (`claude`): es quien habla con Anthropic usando la cuenta
// del usuario (Claude Pro/Max), así que BatCode no guarda claves de API.
namespace ClaudeCli {

// Ruta elegida en Preferencias (vacía = buscarla sola)
QString configuredPath();
void setConfiguredPath(const QString &path);

// Ruta del ejecutable o vacío si no está instalada. Busca en el PATH y en las
// carpetas donde la deja el instalador oficial aunque no estén en el PATH.
QString executable();

// Programa y argumentos para lanzar `claude args…` (en Windows una instalación con
// npm es un .cmd, que se lanza a través de node)
bool resolveCommand(const QStringList &args, QString *program, QStringList *fullArgs);

// Entorno de los procesos de claude: PATH con ~/.local/bin y sin las variables que
// harían creer a la CLI que se ejecuta dentro de otra sesión de Claude Code
QProcessEnvironment environment();

struct Status {
    bool installed = false;
    bool loggedIn = false;
    QString version;
    QString authMethod;   // "claude.ai", "api_key"…
    QString account;      // correo u organización, si la CLI lo da
    QString subscription; // "pro", "max"…
    QString error;
};

// `claude --version` + `claude auth status` sin bloquear; el resultado llega a `done`
// (se descarta si `context` se destruye antes)
void queryStatus(QObject *context, const std::function<void(const Status &)> &done);

// `claude auth logout`
void logout(QObject *context, const std::function<void(bool ok, const QString &output)> &done);

// Línea de comandos para la terminal (iniciar sesión e instalar)
QString loginCommand();
QString installCommand();

} // namespace ClaudeCli
