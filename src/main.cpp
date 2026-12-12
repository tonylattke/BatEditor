#include "I18n.h"
#include "MainWindow.h"
#include "Profile.h"
#include "RebaseHelper.h"
#include "ShellIntegration.h"
#include "SingleInstance.h"
#include "Theme.h"

#include <QApplication>
#include <QIcon>
#include <QCommandLineParser>
#include <QTimer>

int main(int argc, char *argv[])
{
    Profile::start();
    // git invoca a BatCode como editor durante los rebases del menú de commits
    const int helperResult = RebaseHelper::run(argc, argv);
    if (helperResult >= 0)
        return helperResult;

    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("BatCode"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/logo.png")));
    // En Linux el escritorio toma el icono de batcode.desktop, no de la ventana
    QGuiApplication::setDesktopFileName(QStringLiteral("batcode"));
    QApplication::setOrganizationName(QStringLiteral("BatCode"));
    QApplication::setApplicationVersion(QStringLiteral(BATCODE_VERSION));
    I18n::install(app); // inglés por defecto; español desde Archivo › Preferencias

    QCommandLineParser parser;
    parser.setApplicationDescription(QCoreApplication::translate("main", "BatCode: editor de texto con Git integrado"));
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument(QCoreApplication::translate("main", "rutas"),
                                 QCoreApplication::translate("main", "Archivos o carpeta a abrir."),
                                 QStringLiteral("[rutas...]"));
    const QCommandLineOption newWindow(QStringLiteral("new-window"),
                                       QCoreApplication::translate("main", "Abrir una ventana nueva aunque ya haya otra."));
    parser.addOption(newWindow);
    parser.process(app);

    // Si ya hay una ventana de BatCode, las rutas se abren en ella (como en Sublime)
    const QStringList paths = parser.positionalArguments();
    SingleInstance instance;
    if (!parser.isSet(newWindow) && !instance.start(paths))
        return 0;
    ShellIntegration::refreshIfRegistered();   // si se movió el ejecutable, el menú del Explorador lo sigue

    Theme::apply(app);

    Profile::mark(QStringLiteral("arranque.antes_de_la_ventana"));
    MainWindow window;
    Profile::mark(QStringLiteral("arranque.ventana_creada"));
    // La ventana se muestra antes de abrir nada: si una ruta falla, el aviso
    // aparece sobre ella en lugar de quedar como un diálogo suelto
    window.show();
    QObject::connect(&instance, &SingleInstance::openRequested, &window, [&window](const QStringList &requested) {
        if (!requested.isEmpty())
            window.openPaths(requested);
        if (window.isMinimized())
            window.showNormal();
        window.raise();
        window.activateWindow();
    });
    // Al apagar o reiniciar Windows se guarda la sesión (con el texto sin guardar)
    QObject::connect(&app, &QGuiApplication::commitDataRequest, &window, [&window] { window.saveSession(); });
    if (paths.isEmpty())
        window.restoreSession();
    else
        window.openPaths(paths);
    Profile::mark(QStringLiteral("arranque.sesion_restaurada"));
    // Primera vuelta del bucle de eventos: la ventana ya responde
    QTimer::singleShot(0, &window, [] { Profile::mark(QStringLiteral("arranque.lista")); });

    return app.exec();
}
