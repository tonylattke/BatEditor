#pragma once

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

class QObject;
class QRecursiveMutex;
class QProcess;
struct git_repository;
struct git_index;

// Envoltorio mínimo y seguro (RAII) sobre libgit2.
class GitRepository
{
public:
    struct StatusEntry {
        QString path;       // relativo a la raíz del repositorio, con '/'
        QChar code;         // 'A' nuevo, 'M' modificado, 'D' borrado, 'R' renombrado, 'T' tipo, '?' sin seguimiento, 'U' conflicto
        QString oldPath;    // renombrados: ruta anterior
    };
    struct Status {
        QList<StatusEntry> staged;
        QList<StatusEntry> unstaged;
    };
    struct CommitInfo {
        QString id;         // SHA completo
        QString shortId;
        QString summary;
        QString author;
        QDateTime time;
        int parentCount = 0;
        QStringList parents;   // SHA completos (solo en log())
    };
    struct RefInfo {
        QString name;       // nombre corto ("master", "origin/master", "v1.0", "stash@{0}")
        QString target;     // SHA del commit al que apunta
        QString detail;     // mensaje del stash, etc.
        bool isHead = false;
        bool hasRemote = true;   // solo ramas locales: existe la rama en algún remoto
    };
    struct Locations {
        QList<RefInfo> branches;
        QMap<QString, QList<RefInfo>> remotes;   // remoto → ramas remotas
        QList<RefInfo> tags;
        QList<RefInfo> stashes;
        QStringList submodules;                  // rutas relativas a la raíz del repositorio
        struct WorktreeInfo {
            QString name;        // nombre administrativo libgit2 (vacío en el worktree principal)
            QString path;        // directorio de trabajo absoluto
            QString branch;      // rama comprobada (o etiqueta de HEAD desacoplado)
            bool isMain = false;
            bool isCurrent = false;   // es el repositorio que estás viendo en esta pestaña
            bool locked = false;
            QString lockReason;
            bool valid = true;        // el directorio de trabajo existe y es coherente
            bool prunable = false;    // git puede eliminar el enlace administrativo
        };
        QList<WorktreeInfo> worktrees;
    };
    struct WorkState {
        bool initialized = false;   // hay un repositorio propio en la carpeta (submódulo descargado)
        QString branch;             // rama comprobada; vacía con HEAD desacoplado
        QString shortId;            // 8 caracteres del commit de HEAD
        int changes = 0;            // archivos distintos con cambios (índice, directorio, sin seguimiento)
    };
    struct CommitDetails {
        QString id;
        QString summary;
        QString body;
        QString authorName;
        QString authorEmail;
        QDateTime authorTime;
        QString committerName;
        QDateTime commitTime;
        QStringList parents;
    };
    struct FileChange {
        QString path;
        QString oldPath;
        QChar code;          // como StatusEntry::code
        int additions = 0;
        int deletions = 0;
        bool binary = false;
        bool truncated = false;
        QString patch;       // solo los bloques "@@ ... @@" del diff unificado
    };

    struct BlameLine {
        QString commitId;    // vacío si la línea aún no está confirmada
        QString author;
        QDateTime time;
        QString text;
    };

    GitRepository();
    ~GitRepository();
    GitRepository(const GitRepository &) = delete;
    GitRepository &operator=(const GitRepository &) = delete;

    // Ruta del programa git (vacía si no está instalado); se usa para las operaciones remotas y clonar.
    static QString gitExecutable();
    // Copia una versión de un archivo a destFile con "git cat-file --filters" (aplica Git LFS).
    // rev: commit ("HEAD", SHA) o vacío para la del índice. Devuelve el proceso ya lanzado
    // (se borra solo al terminar) o nullptr si no hay git.
    static QProcess *exportVersion(const QString &workdir, const QString &rev, const QString &path,
                                   const QString &destFile, QObject *parent);
    // Crea un repositorio vacío en `path` (git init).
    static bool init(const QString &path, QString *error = nullptr);
    // Rama y número de cambios del repositorio cuya raíz es exactamente `path`. Abre su propio
    // repositorio, así que se puede llamar desde otro hilo.
    static WorkState workState(const QString &path);

    // Busca un repositorio en `path` o en cualquiera de sus carpetas padre.
    bool open(const QString &path);
    void close();
    bool isOpen() const { return m_repo != nullptr; }
    QString workdir() const { return m_workdir; }
    QString gitDir() const;      // carpeta de Git de este worktree (HEAD, index)
    QString commonDir() const;   // carpeta compartida entre worktrees (refs, packed-refs)
    QString displayName() const;

    // --- Consultas ---
    QString branchName() const;
    QString headCommitId() const;
    QString signatureText() const;                 // "Nombre <correo>" de la configuración
    Status status() const;
    QString diff(const QString &path, bool staged) const;
    QString commitDiff(const QString &commitId) const;
    // hiddenRefs: claves "heads:<rama>", "remotes:<remoto/rama>", "tags:<etiqueta>" que no se recorren
    QList<CommitInfo> log(int maxCount = 100, bool allRefs = false, const QSet<QString> &hiddenRefs = {}) const;
    Locations locations() const;
    QHash<QString, QStringList> refLabels() const;  // commit → ramas y "tag:<nombre>"
    CommitDetails commitDetails(const QString &commitId) const;
    QList<FileChange> commitChanges(const QString &commitId) const;
    QList<FileChange> workingChanges(bool staged) const;
    // Huella barata de lo preparado (sin parches ni leer el disco) para saber si recargar
    QString stagedSignature() const;
    // Cambios preparados y sin preparar con un solo "git status" (más parches de libgit2 solo de
    // esos archivos). Pensado para un hilo aparte, con su propio GitRepository.
    bool loadWorkingState(QList<FileChange> *staged, QList<FileChange> *unstaged) const;
    // Cerrojo por repositorio: las escrituras (preparar, commit…) esperan a la carga en curso
    static QRecursiveMutex *repositoryLock(const QString &workdir);
    QString resolveCommit(const QString &revspec) const;
    QList<CommitInfo> fileHistory(const QString &path, int maxCount = 500) const;
    QList<BlameLine> blame(const QString &path) const;   // usa el contenido actual del archivo
    QString upstreamName() const;                        // "origin/master" o vacío
    bool aheadBehind(int *ahead, int *behind) const;     // respecto a la rama remota
    QString upstreamCommitId() const;                    // commit de la rama remota o vacío
    bool isAncestor(const QString &ancestor, const QString &descendant) const;  // true también si son iguales
    // Commits desde HEAD hasta commitId (incluidos) por primeros padres; vacía si no llega o cruza un merge
    QStringList firstParentChain(const QString &commitId) const;
    QStringList remoteNames() const;
    bool isHeadDetached() const;
    bool isIgnored(const QString &absolutePath, bool isDirectory) const;  // según .gitignore

    // --- Acciones ---
    bool stage(const QString &path);
    bool stagePaths(const QStringList &paths);     // una sola escritura del índice
    bool stageAll();
    bool unstage(const QString &path);
    bool unstagePaths(const QStringList &paths);
    bool unstageAll();
    bool discard(const QString &path);
    // Resuelve conflictos de merge quedándose con la versión de la otra rama (theirs) o la
    // propia (ours) y deja el archivo preparado; si esa versión borró el archivo, lo borra
    bool resolveConflicts(const QStringList &paths, bool theirs);
    bool restartMerge(const QStringList &paths);     // git checkout -m: vuelve a dejar el conflicto
    bool markUnresolved(const QStringList &paths);   // git update-index --unresolve
    bool isMerging() const;                          // hay un merge en curso (MERGE_HEAD)
    QString configValue(const QString &key) const;   // git config --get (vacío si no existe)
    bool discardAll();   // índice y directorio de trabajo como HEAD (git reset --hard); no toca los sin seguimiento
    // Aplica un bloque @@ de diff unificado (con cabecera generada para este archivo)
    bool applyHunk(const FileChange &file, const QString &hunk, bool toIndex, bool reverse);
    static QStringList splitPatchHunks(const QString &patch);
    bool commit(const QString &message, QString *newCommitId = nullptr);
    bool checkoutBranch(const QString &branchName);

    QString lastError() const { return m_lastError; }

private:
    bool check(int result, const char *what) const;
    bool freshIndex(git_index **out) const;
    void reloadIndex() const;   // para las funciones de libgit2 que usan el índice del repositorio por dentro

    git_repository *m_repo = nullptr;
    QString m_workdir;
    mutable QString m_lastError;
};
