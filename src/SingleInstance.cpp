#include "SingleInstance.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

SingleInstance::SingleInstance(QObject *parent)
    : QObject(parent)
{
    m_dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/instance");
    QDir().mkpath(m_dir + QStringLiteral("/requests"));
}

bool SingleInstance::start(const QStringList &paths)
{
    m_lock = std::make_unique<QLockFile>(m_dir + QStringLiteral("/batcode.lock"));
    m_lock->setStaleLockTime(0);   // el bloqueo de un proceso que ya no existe se descarta solo
    if (m_lock->tryLock(100)) {
        // Instancia principal: atiende las peticiones de las siguientes
        m_watcher = new QFileSystemWatcher({m_dir + QStringLiteral("/requests")}, this);
        connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] {
            QTimer::singleShot(50, this, &SingleInstance::processRequests);   // deja terminar la escritura
        });
        QTimer::singleShot(0, this, &SingleInstance::processRequests);         // las que llegaron antes
        return true;
    }

    // Ya hay una ventana: se le pasan las rutas (absolutas) y este proceso sale
    QJsonArray list;
    for (const QString &p : paths)
        list.append(QFileInfo(p).absoluteFilePath());
    QSaveFile file(QStringLiteral("%1/requests/%2.json").arg(m_dir, QUuid::createUuid().toString(QUuid::WithoutBraces)));
    if (!file.open(QIODevice::WriteOnly))
        return true;   // si no se puede avisar, mejor abrir otra ventana que no abrir nada
    file.write(QJsonDocument(list).toJson(QJsonDocument::Compact));
    if (!file.commit())
        return true;
#ifdef Q_OS_WIN
    // Permite que la ventana que ya está abierta pase al frente
    AllowSetForegroundWindow(ASFW_ANY);
#endif
    return false;
}

void SingleInstance::processRequests()
{
    QDir dir(m_dir + QStringLiteral("/requests"));
    const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Time | QDir::Reversed);
    for (const QFileInfo &info : files) {
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QJsonArray list = QJsonDocument::fromJson(file.readAll()).array();
        file.close();
        file.remove();
        QStringList paths;
        for (const QJsonValue &v : list)
            paths << v.toString();
        Q_EMIT openRequested(paths);
    }
}
