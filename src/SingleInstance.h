#pragma once

#include <QLockFile>
#include <QObject>
#include <QStringList>

#include <memory>

class QFileSystemWatcher;

// Una sola ventana de BatCode: si ya hay una abierta, las rutas recibidas
// (p. ej. desde «Abrir con BatCode» del Explorador) se le envían y este
// proceso termina. Usa solo archivos (QtCore): un bloqueo y una carpeta de
// peticiones que la instancia principal vigila.
class SingleInstance : public QObject
{
    Q_OBJECT
public:
    explicit SingleInstance(QObject *parent = nullptr);

    // true si este proceso es la instancia principal (y empieza a escuchar);
    // false si ya había otra: las rutas se le han enviado y hay que salir
    bool start(const QStringList &paths);

Q_SIGNALS:
    void openRequested(const QStringList &paths);   // rutas absolutas (vacío = solo traer al frente)

private:
    void processRequests();
    QString m_dir;
    std::unique_ptr<QLockFile> m_lock;
    QFileSystemWatcher *m_watcher = nullptr;
};
