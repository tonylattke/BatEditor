#include "ShellIntegration.h"

#include <QCoreApplication>
#include <QDir>
#include <QSettings>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <shlobj.h>   // SHChangeNotify
#endif

namespace ShellIntegration {

#ifdef Q_OS_WIN
namespace {
const QString kClasses = QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes");

QString exePath()
{
    return QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
}

QString fileCommand() { return QStringLiteral("\"%1\" \"%2\"").arg(exePath(), QStringLiteral("%1")); }
QString folderCommand() { return QStringLiteral("\"%1\" \"%2\"").arg(exePath(), QStringLiteral("%V")); }

// Entradas del menú contextual: archivos (*), carpetas y el fondo de una carpeta
struct Entry {
    QString key;      // ruta bajo Software\Classes
    QString label;
    QString command;
};

QList<Entry> entries()
{
    const QString openWith = QCoreApplication::translate("ShellIntegration", "Abrir con BatCode");
    const QString openFolder = QCoreApplication::translate("ShellIntegration", "Abrir carpeta con BatCode");
    return {
        {QStringLiteral("*/shell/BatCode"), openWith, fileCommand()},
        {QStringLiteral("Directory/shell/BatCode"), openFolder, folderCommand()},
        {QStringLiteral("Directory/Background/shell/BatCode"), openFolder, folderCommand()},
    };
}

void notifyShell()
{
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}
} // namespace
#endif

bool isSupported()
{
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

bool isRegistered()
{
#ifdef Q_OS_WIN
    QSettings reg(kClasses, QSettings::NativeFormat);
    const QString command = reg.value(QStringLiteral("*/shell/BatCode/command/Default")).toString();
    return command.compare(fileCommand(), Qt::CaseInsensitive) == 0;
#else
    return false;
#endif
}

bool setRegistered(bool registered, QString *error)
{
#ifdef Q_OS_WIN
    QSettings reg(kClasses, QSettings::NativeFormat);
    const QString icon = QStringLiteral("\"%1\",0").arg(exePath());
    for (const Entry &e : entries()) {
        if (registered) {
            reg.setValue(e.key + QStringLiteral("/Default"), e.label);
            reg.setValue(e.key + QStringLiteral("/Icon"), icon);
            reg.setValue(e.key + QStringLiteral("/command/Default"), e.command);
        } else {
            reg.remove(e.key);
        }
    }
    // BatCode en «Abrir con» (y en «Elegir otra aplicación») para cualquier tipo de archivo
    const QString app = QStringLiteral("Applications/BatCode.exe");
    if (registered) {
        reg.setValue(app + QStringLiteral("/FriendlyAppName"), QStringLiteral("BatCode"));
        reg.setValue(app + QStringLiteral("/DefaultIcon/Default"), icon);
        reg.setValue(app + QStringLiteral("/shell/open/command/Default"), fileCommand());
        reg.setValue(QStringLiteral("*/OpenWithList/BatCode.exe/Default"), QString());
    } else {
        reg.remove(app);
        reg.remove(QStringLiteral("*/OpenWithList/BatCode.exe"));
    }
    reg.sync();
    if (reg.status() != QSettings::NoError) {
        if (error)
            *error = QCoreApplication::translate("ShellIntegration", "No se pudo escribir en el Registro de Windows.");
        return false;
    }
    notifyShell();
    return true;
#else
    Q_UNUSED(registered);
    if (error)
        *error = QCoreApplication::translate("ShellIntegration", "Solo disponible en Windows.");
    return false;
#endif
}

void refreshIfRegistered()
{
#ifdef Q_OS_WIN
    QSettings reg(kClasses, QSettings::NativeFormat);
    const QString command = reg.value(QStringLiteral("*/shell/BatCode/command/Default")).toString();
    if (!command.isEmpty() && command.compare(fileCommand(), Qt::CaseInsensitive) != 0
        && command.contains(QLatin1String("BatCode.exe"), Qt::CaseInsensitive))
        setRegistered(true);
#endif
}

} // namespace ShellIntegration
