#include "Profile.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QThread>

namespace Profile {
namespace {

QMutex &mutex()
{
    static QMutex m;
    return m;
}

QElapsedTimer &sinceStart()
{
    static QElapsedTimer t;
    return t;
}

QString logPath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("batcode-profile.log"));
}

} // namespace

void start()
{
    sinceStart().start();
}

void write(const QString &name, qint64 ms, const QString &detail)
{
    const QString line = QStringLiteral("%1  %2  %3 ms%4%5\n")
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")),
                                  name.leftJustified(34))
                             .arg(ms, 7)
                             .arg(QThread::currentThread() == QCoreApplication::instance()->thread()
                                      ? QString()
                                      : QStringLiteral("  [hilo]"),
                                  detail.isEmpty() ? QString() : QStringLiteral("  ") + detail);
    const QMutexLocker lock(&mutex());
    QFile file(logPath());
    // Sin crecer sin límite: por encima de 2 MB se empieza de nuevo
    const bool reset = file.size() > 2 * 1024 * 1024;
    if (file.open(QIODevice::WriteOnly | QIODevice::Text | (reset ? QIODevice::Truncate : QIODevice::Append)))
        file.write(line.toUtf8());
}

void mark(const QString &name, const QString &detail)
{
    write(name, sinceStart().isValid() ? sinceStart().elapsed() : 0, detail);
}

} // namespace Profile
