#pragma once

#include <QElapsedTimer>
#include <QString>

// Registro de tiempos para encontrar lo lento: cada medida se añade a
// batcode-profile.log, junto al ejecutable (en build\windows al compilar con build.bat).
//   BATCODE_PROFILE("git.status");             // mide hasta el final del bloque
//   Profile::mark(QStringLiteral("arranque"));  // un evento suelto con el tiempo desde el inicio
namespace Profile {

void write(const QString &name, qint64 ms, const QString &detail = QString());
void mark(const QString &name, const QString &detail = QString());   // ms desde que arrancó BatCode
void start();   // al principio de main()

class Scope
{
public:
    explicit Scope(const char *name, QString detail = QString()) : m_name(name), m_detail(std::move(detail))
    {
        m_timer.start();
    }
    ~Scope() { write(QString::fromLatin1(m_name), m_timer.elapsed(), m_detail); }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;

private:
    const char *m_name;
    QString m_detail;
    QElapsedTimer m_timer;
};

} // namespace Profile

#define BATCODE_PROFILE_CAT2(a, b) a##b
#define BATCODE_PROFILE_CAT(a, b) BATCODE_PROFILE_CAT2(a, b)
#define BATCODE_PROFILE(...) Profile::Scope BATCODE_PROFILE_CAT(profileScope_, __LINE__)(__VA_ARGS__)
