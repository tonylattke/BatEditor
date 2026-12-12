#include "GitRepository.h"

#include "Profile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QMutex>
#include <QRecursiveMutex>
#include <cstring>
#include <QStandardPaths>
#include <QTemporaryFile>

#include <git2.h>
#include <git2/worktree.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace {

// Textos visibles de esta clase (no es un QObject): se traducen con el contexto "GitRepository"
QString gtr(const char *text)
{
    return QCoreApplication::translate("GitRepository", text);
}

// --- RAII para objetos de libgit2 -------------------------------------------
template <typename T, void (*Free)(T *)>
struct GitDeleter {
    void operator()(T *p) const { if (p) Free(p); }
};
template <typename T, void (*Free)(T *)>
using GitPtr = std::unique_ptr<T, GitDeleter<T, Free>>;

using IndexPtr = GitPtr<git_index, git_index_free>;
using ReferencePtr = GitPtr<git_reference, git_reference_free>;
using ObjectPtr = GitPtr<git_object, git_object_free>;
using CommitPtr = GitPtr<git_commit, git_commit_free>;
using TreePtr = GitPtr<git_tree, git_tree_free>;
using DiffPtr = GitPtr<git_diff, git_diff_free>;
using StatusListPtr = GitPtr<git_status_list, git_status_list_free>;
using SignaturePtr = GitPtr<git_signature, git_signature_free>;
using RevwalkPtr = GitPtr<git_revwalk, git_revwalk_free>;
using WorktreePtr = GitPtr<git_worktree, git_worktree_free>;

// libgit2 se inicializa una vez por proceso.
struct LibGit2Init {
    LibGit2Init() { git_libgit2_init(); }
    ~LibGit2Init() { git_libgit2_shutdown(); }
};

void ensureLibGit2()
{
    static LibGit2Init init;
    (void)init;
}

// Mantiene vivos los bytes UTF-8 de una lista de rutas para un git_strarray.
class PathSpec
{
public:
    explicit PathSpec(const QStringList &paths)
    {
        for (const QString &p : paths)
            m_bytes.push_back(p.toUtf8());
        for (QByteArray &b : m_bytes)
            m_ptrs.push_back(b.data());
        m_array.strings = m_ptrs.data();
        m_array.count = m_ptrs.size();
    }
    git_strarray *get() { return &m_array; }

private:
    std::vector<QByteArray> m_bytes;
    std::vector<char *> m_ptrs;
    git_strarray m_array{};
};

int collectDiffLine(const git_diff_delta *, const git_diff_hunk *, const git_diff_line *line, void *payload)
{
    auto *out = static_cast<QByteArray *>(payload);
    switch (line->origin) {
    case GIT_DIFF_LINE_CONTEXT:
    case GIT_DIFF_LINE_ADDITION:
    case GIT_DIFF_LINE_DELETION:
        out->append(line->origin);
        break;
    case GIT_DIFF_LINE_CONTEXT_EOFNL:
    case GIT_DIFF_LINE_ADD_EOFNL:
    case GIT_DIFF_LINE_DEL_EOFNL:
        out->append("\\ No newline at end of file\n");
        return 0;
    default:
        break;
    }
    out->append(line->content, static_cast<qsizetype>(line->content_len));
    return 0;
}

QString diffToText(git_diff *diff)
{
    QByteArray out;
    git_diff_print(diff, GIT_DIFF_FORMAT_PATCH, collectDiffLine, &out);
    return QString::fromUtf8(out);
}

// --- Estado con el git del sistema (repositorios con Git LFS) ----------------
// libgit2 no conoce el filtro "lfs": en repositorios con Git LFS su estado no
// coincide con el de la consola (archivos modificados que no aparecen, o al
// revés tras prepararlos). En esos repositorios se pregunta al git del sistema.

bool usesGitLfs(const QString &workdir)
{
    if (workdir.isEmpty())
        return false;
    QFile f(QDir(workdir).filePath(QStringLiteral(".gitattributes")));
    if (!f.open(QIODevice::ReadOnly))
        return false;
    return f.readAll().contains("filter=lfs");
}

bool runGitCapture(const QString &workdir, const QStringList &args, QByteArray *out,
                   QString *error, int timeoutMs = 300'000)
{
    const QString git = GitRepository::gitExecutable();
    if (git.isEmpty()) {
        if (error)
            *error = gtr("No se encontró git en el PATH");
        return false;
    }
    QProcess p;
    p.setWorkingDirectory(workdir);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    p.setProcessEnvironment(env);
#ifdef Q_OS_WIN
    p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) {
        a->flags |= 0x08000000; // CREATE_NO_WINDOW
    });
#endif
    p.start(git, args);
    if (!p.waitForStarted(15'000)) {
        if (error)
            *error = gtr("No se pudo ejecutar git");
        return false;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(2'000);
        if (error)
            *error = gtr("git no terminó a tiempo");
        return false;
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        if (error) {
            const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
            *error = err.isEmpty() ? gtr("git falló (código %1)").arg(p.exitCode()) : err;
        }
        return false;
    }
    if (out)
        *out = p.readAllStandardOutput();
    return true;
}

// Rutas en lotes para no pasar del límite de la línea de comandos de Windows
bool runGitOnPaths(const QString &workdir, const QStringList &prefix, const QStringList &paths,
                   QString *error)
{
    QStringList chunk;
    int length = 0;
    auto flush = [&]() {
        if (chunk.isEmpty())
            return true;
        QStringList args = prefix;
        args << QStringLiteral("--") << chunk;
        chunk.clear();
        length = 0;
        return runGitCapture(workdir, args, nullptr, error);
    };
    for (const QString &path : paths) {
        if (length + path.size() > 20'000 && !flush())
            return false;
        chunk << path;
        length += path.size() + 3;
    }
    return flush();
}

QChar porcelainCode(char c)
{
    if (c == 'C')
        return QLatin1Char('A');
    return QLatin1Char(c);
}

// git status --porcelain=v2 -z → listas preparadas / sin preparar
bool cliStatus(const QString &workdir, QList<GitRepository::StatusEntry> *staged,
               QList<GitRepository::StatusEntry> *unstaged, bool ignoreSubmodules, QString *error)
{
    BATCODE_PROFILE("git.status_cli", workdir);
    // Sin --no-optional-locks: git guarda en el índice la fecha y el tamaño de lo que ya
    // comprobó y la próxima vez no vuelve a leer los binarios. Los estados en segundo plano
    // (submódulos, worktrees) no escriben, para no chocar con la vista principal.
    QStringList args;
    if (ignoreSubmodules)
        args << QStringLiteral("--no-optional-locks");
    args << QStringLiteral("status") << QStringLiteral("--porcelain=v2") << QStringLiteral("-z")
         << QStringLiteral("--untracked-files=all");
    if (ignoreSubmodules)
        args << QStringLiteral("--ignore-submodules=all");
    QByteArray out;
    if (!runGitCapture(workdir, args, &out, error))
        return false;

    const QList<QByteArray> records = out.split('\0');
    for (int i = 0; i < records.size(); ++i) {
        const QByteArray &r = records.at(i);
        if (r.size() < 3)
            continue;
        // El campo número n (desde 0) empieza tras n espacios; la ruta es el último y puede tener espacios
        auto fieldFrom = [&r](int n) -> QByteArray {
            int pos = 0;
            for (int k = 0; k < n; ++k) {
                pos = r.indexOf(' ', pos);
                if (pos < 0)
                    return {};
                ++pos;
            }
            return r.mid(pos);
        };
        const char kind = r.at(0);
        if (kind == '?') {
            unstaged->append({QString::fromUtf8(r.mid(2)), QLatin1Char('?')});
        } else if (kind == '1' || kind == '2') {
            const char x = r.at(2);
            const char y = r.size() > 3 ? r.at(3) : '.';
            const QString path = QString::fromUtf8(fieldFrom(kind == '1' ? 8 : 9));
            QString oldPath;
            if (kind == '2' && i + 1 < records.size())
                oldPath = QString::fromUtf8(records.at(++i));   // ruta original del renombrado
            if (path.isEmpty())
                continue;
            if (x != '.')
                staged->append({path, porcelainCode(x), oldPath});
            if (y != '.')
                unstaged->append({path, porcelainCode(y), QString()});
        } else if (kind == 'u') {
            const QString path = QString::fromUtf8(fieldFrom(10));
            if (!path.isEmpty())
                unstaged->append({path, QLatin1Char('U')});
        }
    }
    auto byPath = [](const GitRepository::StatusEntry &a, const GitRepository::StatusEntry &b) {
        return a.path.compare(b.path, Qt::CaseInsensitive) < 0;
    };
    std::sort(staged->begin(), staged->end(), byPath);
    std::sort(unstaged->begin(), unstaged->end(), byPath);
    return true;
}

QChar deltaCode(git_delta_t status)
{
    switch (status) {
    case GIT_DELTA_ADDED: return QLatin1Char('A');
    case GIT_DELTA_DELETED: return QLatin1Char('D');
    case GIT_DELTA_RENAMED: return QLatin1Char('R');
    case GIT_DELTA_TYPECHANGE: return QLatin1Char('T');
    case GIT_DELTA_UNTRACKED: return QLatin1Char('?');
    case GIT_DELTA_CONFLICTED: return QLatin1Char('U');
    default: return QLatin1Char('M');
    }
}

} // namespace

GitRepository::GitRepository()
{
    ensureLibGit2();
}

GitRepository::~GitRepository()
{
    close();
}

bool GitRepository::check(int result, const char *what) const
{
    if (result >= 0)
        return true;
    const git_error *err = git_error_last();
    m_lastError = QStringLiteral("%1: %2").arg(QString::fromUtf8(what),
                                               err && err->message ? QString::fromUtf8(err->message)
                                                                   : QStringLiteral("error %1").arg(result));
    return false;
}

bool GitRepository::freshIndex(git_index **out) const
{
    *out = nullptr;
    if (!check(git_repository_index(out, m_repo), "index"))
        return false;
    // libgit2 conserva el índice en memoria: sin esto no se ven git add / commit externos
    if (!check(git_index_read(*out, 0), "index")) {
        git_index_free(*out);
        *out = nullptr;
        return false;
    }
    return true;
}

void GitRepository::reloadIndex() const
{
    git_index *index = nullptr;
    if (freshIndex(&index))
        git_index_free(index);
}

QString GitRepository::gitDir() const
{
    return m_repo ? QDir::cleanPath(QString::fromUtf8(git_repository_path(m_repo))) : QString();
}

QString GitRepository::commonDir() const
{
    return m_repo ? QDir::cleanPath(QString::fromUtf8(git_repository_commondir(m_repo))) : QString();
}

QString GitRepository::gitExecutable()
{
    QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
#ifdef Q_OS_WIN
    if (git.isEmpty()) {
        const QStringList candidates = {
            QStringLiteral("C:/Program Files/Git/cmd/git.exe"),
            QStringLiteral("C:/Program Files (x86)/Git/cmd/git.exe"),
            QDir::homePath() + QStringLiteral("/AppData/Local/Programs/Git/cmd/git.exe"),
            QDir::homePath() + QStringLiteral("/scoop/shims/git.exe"),
        };
        for (const QString &c : candidates)
            if (QFileInfo::exists(c))
                return c;
    }
#endif
    return git;
}

QProcess *GitRepository::exportVersion(const QString &workdir, const QString &rev, const QString &path,
                                      const QString &destFile, QObject *parent)
{
    const QString git = gitExecutable();
    if (git.isEmpty())
        return nullptr;
    auto *p = new QProcess(parent);
    p->setWorkingDirectory(workdir);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    p->setProcessEnvironment(env);
#ifdef Q_OS_WIN
    p->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) {
        a->flags |= 0x08000000; // CREATE_NO_WINDOW
    });
#endif
    p->setStandardOutputFile(destFile);
    QObject::connect(p, &QProcess::finished, p, &QObject::deleteLater);
    QObject::connect(p, &QProcess::errorOccurred, p, [p](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            p->deleteLater();
    });
    // "<rev>:<ruta>" o ":<ruta>" (índice); --filters aplica smudge (LFS) y finales de línea
    p->start(git, {QStringLiteral("cat-file"), QStringLiteral("--filters"), rev + QLatin1Char(':') + path});
    return p;
}

bool GitRepository::init(const QString &path, QString *error)
{
    git_repository *repo = nullptr;
    const QByteArray p = QDir::cleanPath(path).toUtf8();
    if (git_repository_init(&repo, p.constData(), 0) < 0) {
        if (error) {
            const git_error *e = git_error_last();
            *error = e && e->message ? QString::fromUtf8(e->message) : gtr("No se pudo crear el repositorio");
        }
        return false;
    }
    git_repository_free(repo);
    return true;
}

GitRepository::WorkState GitRepository::workState(const QString &path)
{
    WorkState state;
    const QString root = QDir::cleanPath(path);
    if (!QFileInfo::exists(QDir(root).filePath(QStringLiteral(".git"))))
        return state;
    GitRepository repo;
    if (!repo.open(root) || repo.m_workdir != root)
        return state;
    state.initialized = true;

    git_reference *raw = nullptr;
    if (git_repository_head(&raw, repo.m_repo) == 0) {
        ReferencePtr head(raw);
        if (const git_oid *oid = git_reference_target(head.get())) {
            char buf[9] = {};
            git_oid_tostr(buf, sizeof(buf), oid);
            state.shortId = QString::fromLatin1(buf);
        }
        if (git_repository_head_detached(repo.m_repo) != 1)
            state.branch = QString::fromUtf8(git_reference_shorthand(head.get()));
    } else {
        state.branch = repo.branchName();
    }

    if (usesGitLfs(repo.m_workdir)) {
        QList<StatusEntry> staged, unstaged;
        if (cliStatus(repo.m_workdir, &staged, &unstaged, true, nullptr)) {
            QSet<QString> paths;
            for (const StatusEntry &e : staged)
                paths.insert(e.path);
            for (const StatusEntry &e : unstaged)
                paths.insert(e.path);
            state.changes = int(paths.size());
            return state;
        }
    }

    git_status_options opts = GIT_STATUS_OPTIONS_INIT;
    opts.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    opts.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_EXCLUDE_SUBMODULES;
    git_status_list *listRaw = nullptr;
    if (git_status_list_new(&listRaw, repo.m_repo, &opts) == 0) {
        StatusListPtr list(listRaw);
        const size_t count = git_status_list_entrycount(list.get());
        for (size_t i = 0; i < count; ++i) {
            const git_status_entry *e = git_status_byindex(list.get(), i);
            if (e && e->status != GIT_STATUS_CURRENT && !(e->status & GIT_STATUS_IGNORED))
                ++state.changes;
        }
    }
    return state;
}

bool GitRepository::open(const QString &path)
{
    close();
    git_repository *repo = nullptr;
    const QByteArray p = QDir::cleanPath(path).toUtf8();
    if (git_repository_open_ext(&repo, p.constData(), 0, nullptr) < 0) {
        m_lastError = gtr("No es un repositorio Git");
        return false;
    }
    if (git_repository_is_bare(repo)) {
        git_repository_free(repo);
        m_lastError = gtr("Los repositorios 'bare' no están soportados");
        return false;
    }
    m_repo = repo;
    m_workdir = QDir::cleanPath(QString::fromUtf8(git_repository_workdir(repo)));
    return true;
}

void GitRepository::close()
{
    if (m_repo) {
        git_repository_free(m_repo);
        m_repo = nullptr;
    }
    m_workdir.clear();
}

QString GitRepository::branchName() const
{
    if (!m_repo)
        return QString();
    git_reference *raw = nullptr;
    const int rc = git_repository_head(&raw, m_repo);
    ReferencePtr head(raw);
    if (rc == GIT_EUNBORNBRANCH || rc == GIT_ENOTFOUND) {
        // Repositorio recién creado: HEAD apunta a una rama sin commits
        git_reference *symRaw = nullptr;
        if (git_reference_lookup(&symRaw, m_repo, "HEAD") == 0) {
            ReferencePtr sym(symRaw);
            QString target = QString::fromUtf8(git_reference_symbolic_target(sym.get()));
            target.remove(QStringLiteral("refs/heads/"));
            return target;
        }
        return gtr("(sin commits)");
    }
    if (rc < 0)
        return QString();
    if (git_repository_head_detached(m_repo) == 1) {
        char buf[GIT_OID_HEXSZ + 1] = {};
        git_oid_tostr(buf, 8, git_reference_target(head.get()));
        return gtr("HEAD desacoplado (%1)").arg(QString::fromLatin1(buf));
    }
    return QString::fromUtf8(git_reference_shorthand(head.get()));
}

GitRepository::Status GitRepository::status() const
{
    Status result;
    if (!m_repo)
        return result;

    if (usesGitLfs(m_workdir)) {
        Status cli;
        if (cliStatus(m_workdir, &cli.staged, &cli.unstaged, false, &m_lastError))
            return cli;
    }

    git_status_options opts = GIT_STATUS_OPTIONS_INIT;
    opts.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    // Sin detección de renombrados: con miles de archivos movidos cuesta segundos
    opts.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS
        | GIT_STATUS_OPT_SORT_CASE_INSENSITIVELY;

    git_status_list *raw = nullptr;
    if (!check(git_status_list_new(&raw, m_repo, &opts), "status"))
        return result;
    StatusListPtr list(raw);

    const size_t count = git_status_list_entrycount(list.get());
    for (size_t i = 0; i < count; ++i) {
        const git_status_entry *e = git_status_byindex(list.get(), i);
        if (!e || e->status == GIT_STATUS_CURRENT || (e->status & GIT_STATUS_IGNORED))
            continue;

        if (e->status & GIT_STATUS_CONFLICTED) {
            const git_diff_delta *d = e->index_to_workdir ? e->index_to_workdir : e->head_to_index;
            if (d)
                result.unstaged.append({QString::fromUtf8(d->new_file.path), QLatin1Char('U')});
            continue;
        }
        if (e->head_to_index) {
            result.staged.append({QString::fromUtf8(e->head_to_index->new_file.path),
                                  deltaCode(e->head_to_index->status)});
        }
        if (e->index_to_workdir) {
            result.unstaged.append({QString::fromUtf8(e->index_to_workdir->new_file.path),
                                    deltaCode(e->index_to_workdir->status)});
        }
    }
    return result;
}

QString GitRepository::diff(const QString &path, bool staged) const
{
    if (!m_repo)
        return QString();

    PathSpec spec({path});
    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    opts.pathspec = *spec.get();
    opts.flags = GIT_DIFF_DISABLE_PATHSPEC_MATCH;
    opts.context_lines = 3;

    git_diff *raw = nullptr;
    if (staged) {
        // HEAD → índice (HEAD puede no existir en un repositorio sin commits)
        TreePtr headTree;
        git_object *obj = nullptr;
        if (git_revparse_single(&obj, m_repo, "HEAD^{tree}") == 0)
            headTree.reset(reinterpret_cast<git_tree *>(obj));
        git_index *idxRaw = nullptr;
        if (!freshIndex(&idxRaw))
            return m_lastError;
        IndexPtr index(idxRaw);
        if (!check(git_diff_tree_to_index(&raw, m_repo, headTree.get(), index.get(), &opts), "diff"))
            return m_lastError;
    } else {
        opts.flags |= GIT_DIFF_INCLUDE_UNTRACKED | GIT_DIFF_SHOW_UNTRACKED_CONTENT
            | GIT_DIFF_RECURSE_UNTRACKED_DIRS;
        if (!check(git_diff_index_to_workdir(&raw, m_repo, nullptr, &opts), "diff"))
            return m_lastError;
    }
    DiffPtr diff(raw);
    const QString text = diffToText(diff.get());
    return text.isEmpty() ? gtr("(sin diferencias de texto: archivo binario o solo cambio de modo)")
                          : text;
}

QString GitRepository::commitDiff(const QString &commitId) const
{
    if (!m_repo)
        return QString();
    git_oid oid;
    const QByteArray idBytes = commitId.toLatin1();
    if (!check(git_oid_fromstr(&oid, idBytes.constData()), "oid"))
        return m_lastError;
    git_commit *cRaw = nullptr;
    if (!check(git_commit_lookup(&cRaw, m_repo, &oid), "commit"))
        return m_lastError;
    CommitPtr commit(cRaw);

    git_tree *tRaw = nullptr;
    if (!check(git_commit_tree(&tRaw, commit.get()), "tree"))
        return m_lastError;
    TreePtr tree(tRaw);

    TreePtr parentTree;
    if (git_commit_parentcount(commit.get()) > 0) {
        git_commit *pRaw = nullptr;
        if (git_commit_parent(&pRaw, commit.get(), 0) == 0) {
            CommitPtr parent(pRaw);
            git_tree *ptRaw = nullptr;
            if (git_commit_tree(&ptRaw, parent.get()) == 0)
                parentTree.reset(ptRaw);
        }
    }

    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    git_diff *dRaw = nullptr;
    if (!check(git_diff_tree_to_tree(&dRaw, m_repo, parentTree.get(), tree.get(), &opts), "diff"))
        return m_lastError;
    DiffPtr diff(dRaw);

    const git_signature *author = git_commit_author(commit.get());
    QString header = QStringLiteral("commit %1\nAuthor: %2 <%3>\nDate:   %4\n\n")
                         .arg(commitId,
                              QString::fromUtf8(author->name),
                              QString::fromUtf8(author->email),
                              QDateTime::fromSecsSinceEpoch(author->when.time).toString(Qt::ISODate));
    const QString message = QString::fromUtf8(git_commit_message(commit.get()));
    for (const QString &line : message.split(QLatin1Char('\n')))
        header += QStringLiteral("    ") + line + QLatin1Char('\n');
    return header + QLatin1Char('\n') + diffToText(diff.get());
}

QList<GitRepository::CommitInfo> GitRepository::log(int maxCount, bool allRefs, const QSet<QString> &hiddenRefs) const
{
    BATCODE_PROFILE("git.historial");
    QList<CommitInfo> result;
    if (!m_repo)
        return result;
    git_revwalk *wRaw = nullptr;
    if (!check(git_revwalk_new(&wRaw, m_repo), "revwalk"))
        return result;
    RevwalkPtr walk(wRaw);
    git_revwalk_sorting(walk.get(), GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);
    const bool hasHead = git_revwalk_push_head(walk.get()) == 0;
    bool any = hasHead;
    if (allRefs && hiddenRefs.isEmpty()) {
        for (const char *glob : {"refs/heads/*", "refs/remotes/*", "refs/tags/*"})
            if (git_revwalk_push_glob(walk.get(), glob) == 0)
                any = true;
    } else if (allRefs) {
        // Una a una: git_revwalk_hide quitaría también los antecesores compartidos con ramas visibles
        const std::pair<const char *, const char *> spaces[] = {
            {"refs/heads/*", "heads:"}, {"refs/remotes/*", "remotes:"}, {"refs/tags/*", "tags:"}};
        for (const auto &[glob, prefix] : spaces) {
            git_reference_iterator *it = nullptr;
            if (git_reference_iterator_glob_new(&it, m_repo, glob) != 0)
                continue;
            git_reference *ref = nullptr;
            while (git_reference_next(&ref, it) == 0) {
                ReferencePtr holder(ref);
                if (git_reference_type(ref) == GIT_REFERENCE_SYMBOLIC)
                    continue; // p. ej. origin/HEAD
                const QString key = QLatin1String(prefix) + QString::fromUtf8(git_reference_shorthand(ref));
                if (!hiddenRefs.contains(key) && git_revwalk_push_ref(walk.get(), git_reference_name(ref)) == 0)
                    any = true;
            }
            git_reference_iterator_free(it);
        }
    }
    if (!any)
        return result; // sin commits todavía

    git_oid oid;
    while (result.size() < maxCount && git_revwalk_next(&oid, walk.get()) == 0) {
        git_commit *cRaw = nullptr;
        if (git_commit_lookup(&cRaw, m_repo, &oid) < 0)
            continue;
        CommitPtr commit(cRaw);
        char full[GIT_OID_HEXSZ + 1] = {};
        git_oid_tostr(full, sizeof(full), &oid);
        CommitInfo info;
        info.id = QString::fromLatin1(full);
        info.shortId = info.id.left(7);
        info.summary = QString::fromUtf8(git_commit_summary(commit.get()));
        const git_signature *author = git_commit_author(commit.get());
        info.author = QString::fromUtf8(author->name);
        info.time = QDateTime::fromSecsSinceEpoch(author->when.time);
        info.parentCount = int(git_commit_parentcount(commit.get()));
        for (unsigned i = 0; i < unsigned(info.parentCount); ++i) {
            git_oid_tostr(full, sizeof(full), git_commit_parent_id(commit.get(), i));
            info.parents << QString::fromLatin1(full);
        }
        result << info;
    }
    return result;
}

// ---------------------------------------------------------------------------
// Ubicaciones: ramas, remotos, tags, stashes, submódulos, worktrees
// ---------------------------------------------------------------------------
namespace {

QString oidToString(const git_oid *oid)
{
    char buf[GIT_OID_HEXSZ + 1] = {};
    git_oid_tostr(buf, sizeof(buf), oid);
    return QString::fromLatin1(buf);
}

QString refTargetCommit(git_reference *ref)
{
    git_object *obj = nullptr;
    if (git_reference_peel(&obj, ref, GIT_OBJECT_COMMIT) != 0)
        return QString();
    ObjectPtr holder(obj);
    return oidToString(git_object_id(obj));
}

struct TagCollector {
    git_repository *repo;
    QList<GitRepository::RefInfo> *tags;
};

int collectTag(const char *name, git_oid *, void *payload)
{
    auto *c = static_cast<TagCollector *>(payload);
    git_object *obj = nullptr;
    const QByteArray spec = QByteArray(name) + "^{commit}";
    GitRepository::RefInfo info;
    info.name = QString::fromUtf8(name).remove(QStringLiteral("refs/tags/"));
    if (git_revparse_single(&obj, c->repo, spec.constData()) == 0) {
        info.target = oidToString(git_object_id(obj));
        git_object_free(obj);
    }
    c->tags->append(info);
    return 0;
}

int collectStash(size_t index, const char *message, const git_oid *id, void *payload)
{
    auto *list = static_cast<QList<GitRepository::RefInfo> *>(payload);
    GitRepository::RefInfo info;
    info.name = QStringLiteral("stash@{%1}").arg(index);
    info.detail = QString::fromUtf8(message);
    info.target = oidToString(id);
    list->append(info);
    return 0;
}

int collectSubmodule(git_submodule *sm, const char *name, void *payload)
{
    const char *path = git_submodule_path(sm);
    static_cast<QStringList *>(payload)->append(QString::fromUtf8(path ? path : name));
    return 0;
}

// Convierte un git_diff en una lista de cambios por archivo con estadísticas y parche.
// Binarios conocidos por la extensión: no se genera su parche (libgit2 leería el archivo
// entero, a veces cientos de MB, solo para descubrir que es binario)
bool isKnownBinaryPath(const char *path)
{
    static const QSet<QByteArray> suffixes = {
        "uasset", "umap", "ubulk", "uexp", "upk", "pak", "utoc", "ucas", "png", "jpg", "jpeg", "bmp", "gif",
        "tga", "dds", "exr", "hdr", "psd", "psb", "tif", "tiff", "webp", "ico", "icns", "fbx", "blend", "max",
        "ma", "mb", "abc", "glb", "3ds", "mp4", "mkv", "mov", "avi", "wmv", "webm", "flv", "m4v", "mp3", "wav",
        "ogg", "opus", "flac", "m4a", "aac", "wma", "aif", "aiff", "bank", "pdf", "zip", "7z", "rar", "gz",
        "tgz", "bz2", "xz", "exe", "dll", "lib", "pdb", "so", "a", "dylib", "obj", "o", "ttf", "otf", "woff",
        "woff2", "bin", "dat", "db", "sqlite", "jar", "class", "pyc", "iso", "msi", "spv",
    };
    const char *dot = std::strrchr(path, '.');
    const char *slash = std::strrchr(path, '/');
    if (!dot || (slash && dot < slash))
        return false;
    return suffixes.contains(QByteArray(dot + 1).toLower());
}

// Archivos con filter=lfs en .gitattributes: en el repositorio solo hay un puntero
bool isLfsPath(git_repository *repo, const char *path)
{
    if (!repo)
        return false;
    const char *value = nullptr;
    if (git_attr_get(&value, repo, GIT_ATTR_CHECK_FILE_THEN_INDEX, path, "filter") != 0 || !value)
        return false;
    return GIT_ATTR_IS_TRUE(value) ? false : std::strcmp(value, "lfs") == 0;
}

QList<GitRepository::FileChange> diffToChanges(git_diff *diff, git_repository *repo = nullptr)
{
    BATCODE_PROFILE("git.diff_a_cambios");
    constexpr int kMaxFiles = 500;
    constexpr int kMaxPatchLines = 4000;
    // Por encima de tantos añadidos + borrados, comparar contenidos cuesta segundos
    // (como Git, que se salta la detección completa): solo renombrados exactos
    constexpr int kMaxSimilarityCandidates = 400;

    int candidates = 0;
    for (size_t i = 0, n = git_diff_num_deltas(diff); i < n; ++i) {
        const git_delta_t s = git_diff_get_delta(diff, i)->status;
        if (s == GIT_DELTA_ADDED || s == GIT_DELTA_DELETED || s == GIT_DELTA_UNTRACKED)
            ++candidates;
    }
    git_diff_find_options findOpts = GIT_DIFF_FIND_OPTIONS_INIT;
    findOpts.flags = GIT_DIFF_FIND_RENAMES;
    if (candidates > kMaxSimilarityCandidates)
        findOpts.flags |= GIT_DIFF_FIND_EXACT_MATCH_ONLY;
    git_diff_find_similar(diff, &findOpts);

    QList<GitRepository::FileChange> result;
    const size_t count = git_diff_num_deltas(diff);
    for (size_t i = 0; i < count; ++i) {
        const git_diff_delta *delta = git_diff_get_delta(diff, i);
        GitRepository::FileChange fc;
        fc.path = QString::fromUtf8(delta->new_file.path);
        fc.oldPath = QString::fromUtf8(delta->old_file.path);
        fc.code = deltaCode(delta->status);
        fc.binary = delta->flags & GIT_DIFF_FLAG_BINARY;

        const char *pathForType = delta->new_file.path ? delta->new_file.path : delta->old_file.path;
        if (pathForType && (isKnownBinaryPath(pathForType) || isLfsPath(repo, pathForType))) {
            fc.binary = true;   // sin parche: se compara con los visores
        } else if (int(i) < kMaxFiles) {
            git_patch *patch = nullptr;
            if (git_patch_from_diff(&patch, diff, i) == 0 && patch) {
                size_t ctx = 0, add = 0, del = 0;
                git_patch_line_stats(&ctx, &add, &del, patch);
                fc.additions = int(add);
                fc.deletions = int(del);
                fc.binary = fc.binary || (git_patch_get_delta(patch)->flags & GIT_DIFF_FLAG_BINARY);
                QByteArray text;
                git_patch_print(patch, collectDiffLine, &text);
                git_patch_free(patch);

                // Solo a partir del primer bloque "@@"; la cabecera la muestra la interfaz
                QString s = QString::fromUtf8(text);
                if (!s.startsWith(QLatin1String("@@"))) {
                    const int hunk = s.indexOf(QLatin1String("\n@@"));
                    s = hunk >= 0 ? s.mid(hunk + 1) : QString();
                }
                QStringList lines = s.split(QLatin1Char('\n'));
                if (lines.size() > kMaxPatchLines) {
                    lines = lines.mid(0, kMaxPatchLines);
                    fc.truncated = true;
                }
                fc.patch = lines.join(QLatin1Char('\n'));
                if (fc.patch.endsWith(QLatin1Char('\n')))
                    fc.patch.chop(1);
            }
        } else {
            fc.truncated = true;
        }
        result << fc;
    }
    return result;
}

} // namespace

QString GitRepository::displayName() const
{
    return QFileInfo(m_workdir).fileName();
}

QString GitRepository::headCommitId() const
{
    return resolveCommit(QStringLiteral("HEAD"));
}

QString GitRepository::resolveCommit(const QString &revspec) const
{
    if (!m_repo)
        return QString();
    git_object *obj = nullptr;
    const QByteArray spec = (revspec + QStringLiteral("^{commit}")).toUtf8();
    if (git_revparse_single(&obj, m_repo, spec.constData()) != 0)
        return QString();
    ObjectPtr holder(obj);
    return oidToString(git_object_id(obj));
}

QString GitRepository::signatureText() const
{
    if (!m_repo)
        return QString();
    git_signature *raw = nullptr;
    if (git_signature_default(&raw, m_repo) != 0)
        return QString();
    SignaturePtr sig(raw);
    return QStringLiteral("%1 <%2>").arg(QString::fromUtf8(sig->name), QString::fromUtf8(sig->email));
}

GitRepository::Locations GitRepository::locations() const
{
    Locations loc;
    if (!m_repo)
        return loc;

    // Ramas locales y remotas
    for (git_branch_t type : {GIT_BRANCH_LOCAL, GIT_BRANCH_REMOTE}) {
        git_branch_iterator *it = nullptr;
        if (git_branch_iterator_new(&it, m_repo, type) != 0)
            continue;
        git_reference *ref = nullptr;
        git_branch_t got;
        while (git_branch_next(&ref, &got, it) == 0) {
            ReferencePtr holder(ref);
            if (git_reference_type(ref) == GIT_REFERENCE_SYMBOLIC)
                continue; // p. ej. origin/HEAD
            const char *name = nullptr;
            git_branch_name(&name, ref);
            RefInfo info;
            info.name = QString::fromUtf8(name);
            info.target = refTargetCommit(ref);
            if (type == GIT_BRANCH_LOCAL) {
                info.isHead = git_branch_is_head(ref) == 1;
                git_reference *upRaw = nullptr;
                info.hasRemote = git_branch_upstream(&upRaw, ref) == 0;
                ReferencePtr upstream(upRaw);
                loc.branches << info;
            } else {
                const int slash = info.name.indexOf(QLatin1Char('/'));
                const QString remote = slash > 0 ? info.name.left(slash) : info.name;
                loc.remotes[remote] << info;
            }
        }
        git_branch_iterator_free(it);
    }
    // Remotos sin ramas descargadas
    git_strarray remotes = {nullptr, 0};
    if (git_remote_list(&remotes, m_repo) == 0) {
        for (size_t i = 0; i < remotes.count; ++i) {
            const QString r = QString::fromUtf8(remotes.strings[i]);
            if (!loc.remotes.contains(r))
                loc.remotes.insert(r, {});
        }
        git_strarray_dispose(&remotes);
    }
    // Ramas sin upstream configurado: basta con que exista "<remoto>/<rama>"
    for (RefInfo &b : loc.branches) {
        for (auto r = loc.remotes.cbegin(); r != loc.remotes.cend() && !b.hasRemote; ++r) {
            const QString remoteName = r.key() + QLatin1Char('/') + b.name;
            b.hasRemote = std::any_of(r.value().cbegin(), r.value().cend(),
                                      [&](const RefInfo &rb) { return rb.name == remoteName; });
        }
    }

    TagCollector tc{m_repo, &loc.tags};
    git_tag_foreach(m_repo, collectTag, &tc);
    git_stash_foreach(m_repo, collectStash, &loc.stashes);
    git_submodule_foreach(m_repo, collectSubmodule, &loc.submodules);

    const QString here = QDir::cleanPath(m_workdir);
    QString mainPath = here;
    if (git_repository_is_worktree(m_repo)) {
        const QFileInfo cd(QDir::cleanPath(QString::fromUtf8(git_repository_commondir(m_repo))));
        mainPath = cd.fileName() == QLatin1String(".git") ? cd.dir().absolutePath() : cd.absoluteFilePath();
    }
    mainPath = QDir::cleanPath(mainPath);

    auto branchForWorktree = [&](const QString &adminName, bool isMain) -> QString {
        if (isMain && here != mainPath) {
            GitRepository main;
            if (main.open(mainPath))
                return main.branchName();
        }
        git_reference *raw = nullptr;
        const int rc = isMain ? git_repository_head(&raw, m_repo)
                                : git_repository_head_for_worktree(&raw, m_repo, adminName.toUtf8().constData());
        if (rc == GIT_EUNBORNBRANCH || rc == GIT_ENOTFOUND) {
            git_reference *symRaw = nullptr;
            if (git_reference_lookup(&symRaw, m_repo, "HEAD") == 0) {
                ReferencePtr sym(symRaw);
                QString target = QString::fromUtf8(git_reference_symbolic_target(sym.get()));
                target.remove(QStringLiteral("refs/heads/"));
                return target;
            }
            return gtr("(sin commits)");
        }
        if (rc != 0)
            return QString();
        ReferencePtr head(raw);
        if (isMain)
            return branchName();
        if (git_repository_head_detached_for_worktree(m_repo, adminName.toUtf8().constData()) == 1) {
            char buf[GIT_OID_HEXSZ + 1] = {};
            git_oid_tostr(buf, 8, git_reference_target(head.get()));
            return gtr("HEAD desacoplado (%1)").arg(QString::fromLatin1(buf));
        }
        return QString::fromUtf8(git_reference_shorthand(head.get()));
    };

    GitRepository::Locations::WorktreeInfo mainWt;
    mainWt.isMain = true;
    mainWt.path = mainPath;
    mainWt.branch = branchForWorktree(QString(), true);
    mainWt.isCurrent = here == mainPath;
    loc.worktrees << mainWt;

    git_strarray wts = {nullptr, 0};
    if (git_worktree_list(&wts, m_repo) == 0) {
        for (size_t i = 0; i < wts.count; ++i) {
            const QString name = QString::fromUtf8(wts.strings[i]);
            GitRepository::Locations::WorktreeInfo info;
            info.name = name;
            info.isMain = false;
            git_worktree *wt = nullptr;
            if (git_worktree_lookup(&wt, m_repo, name.toUtf8().constData()) == 0) {
                WorktreePtr holder(wt);
                info.path = QDir::cleanPath(QString::fromUtf8(git_worktree_path(wt)));
                info.valid = git_worktree_validate(wt) == 0;
                git_buf reason = GIT_BUF_INIT;
                const int locked = git_worktree_is_locked(&reason, wt);
                info.locked = locked > 0;
                if (locked > 0 && reason.ptr)
                    info.lockReason = QString::fromUtf8(reason.ptr);
                git_buf_dispose(&reason);
                git_worktree_prune_options popts = GIT_WORKTREE_PRUNE_OPTIONS_INIT;
                info.prunable = git_worktree_is_prunable(wt, &popts) > 0;
            }
            info.branch = branchForWorktree(name, false);
            info.isCurrent = here == info.path;
            loc.worktrees << info;
        }
        git_strarray_dispose(&wts);
    }
    std::sort(loc.worktrees.begin() + 1, loc.worktrees.end(),
              [](const auto &a, const auto &b) { return a.path.compare(b.path, Qt::CaseInsensitive) < 0; });
    return loc;
}

QHash<QString, QStringList> GitRepository::refLabels() const
{
    BATCODE_PROFILE("git.etiquetas_refs");
    QHash<QString, QStringList> labels;
    const Locations loc = locations();
    for (const RefInfo &b : loc.branches)
        if (!b.target.isEmpty())
            labels[b.target] << b.name;
    for (auto it = loc.remotes.cbegin(); it != loc.remotes.cend(); ++it)
        for (const RefInfo &b : it.value())
            if (!b.target.isEmpty())
                labels[b.target] << b.name;
    for (const RefInfo &t : loc.tags)
        if (!t.target.isEmpty())
            labels[t.target] << QStringLiteral("tag:") + t.name;
    if (m_repo && git_repository_head_detached(m_repo) == 1) {
        const QString head = headCommitId();
        if (!head.isEmpty())
            labels[head].prepend(QStringLiteral("HEAD"));
    }
    return labels;
}

GitRepository::CommitDetails GitRepository::commitDetails(const QString &commitId) const
{
    CommitDetails d;
    if (!m_repo)
        return d;
    git_oid oid;
    const QByteArray idBytes = commitId.toLatin1();
    if (git_oid_fromstr(&oid, idBytes.constData()) != 0)
        return d;
    git_commit *raw = nullptr;
    if (git_commit_lookup(&raw, m_repo, &oid) != 0)
        return d;
    CommitPtr commit(raw);
    d.id = commitId;
    d.summary = QString::fromUtf8(git_commit_summary(commit.get()));
    const char *body = git_commit_body(commit.get());
    d.body = body ? QString::fromUtf8(body).trimmed() : QString();
    const git_signature *a = git_commit_author(commit.get());
    d.authorName = QString::fromUtf8(a->name);
    d.authorEmail = QString::fromUtf8(a->email);
    d.authorTime = QDateTime::fromSecsSinceEpoch(a->when.time);
    const git_signature *c = git_commit_committer(commit.get());
    d.committerName = QString::fromUtf8(c->name);
    d.commitTime = QDateTime::fromSecsSinceEpoch(c->when.time);
    for (unsigned i = 0; i < git_commit_parentcount(commit.get()); ++i)
        d.parents << oidToString(git_commit_parent_id(commit.get(), i));
    return d;
}

QList<GitRepository::FileChange> GitRepository::commitChanges(const QString &commitId) const
{
    BATCODE_PROFILE("git.cambios_commit");
    if (!m_repo)
        return {};
    git_oid oid;
    const QByteArray idBytes = commitId.toLatin1();
    if (!check(git_oid_fromstr(&oid, idBytes.constData()), "oid"))
        return {};
    git_commit *cRaw = nullptr;
    if (!check(git_commit_lookup(&cRaw, m_repo, &oid), "commit"))
        return {};
    CommitPtr commit(cRaw);
    git_tree *tRaw = nullptr;
    if (!check(git_commit_tree(&tRaw, commit.get()), "tree"))
        return {};
    TreePtr tree(tRaw);

    TreePtr parentTree;
    if (git_commit_parentcount(commit.get()) > 0) {
        git_commit *pRaw = nullptr;
        if (git_commit_parent(&pRaw, commit.get(), 0) == 0) {
            CommitPtr parent(pRaw);
            git_tree *ptRaw = nullptr;
            if (git_commit_tree(&ptRaw, parent.get()) == 0)
                parentTree.reset(ptRaw);
        }
    }
    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    git_diff *dRaw = nullptr;
    if (!check(git_diff_tree_to_tree(&dRaw, m_repo, parentTree.get(), tree.get(), &opts), "diff"))
        return {};
    DiffPtr diff(dRaw);
    return diffToChanges(diff.get(), m_repo);
}

QList<GitRepository::FileChange> GitRepository::workingChanges(bool staged) const
{
    if (!m_repo)
        return {};
    BATCODE_PROFILE(staged ? "git.cambios_preparados" : "git.cambios_sin_preparar", m_workdir);
    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    git_diff *raw = nullptr;

    // Con Git LFS la lista la decide el git del sistema (aplica el filtro). Se pregunta primero
    // y libgit2 solo mira esos archivos, en lugar de recorrer (y releer) todo el árbol.
    if (!staged && usesGitLfs(m_workdir)) {
        QList<StatusEntry> cliStaged, cliUnstaged;
        if (cliStatus(m_workdir, &cliStaged, &cliUnstaged, false, &m_lastError)) {
            if (cliUnstaged.isEmpty())
                return {};
            QStringList paths;
            paths.reserve(cliUnstaged.size());
            for (const StatusEntry &e : std::as_const(cliUnstaged))
                paths << e.path;
            PathSpec spec(paths);
            opts.flags = GIT_DIFF_INCLUDE_UNTRACKED | GIT_DIFF_SHOW_UNTRACKED_CONTENT
                | GIT_DIFF_RECURSE_UNTRACKED_DIRS | GIT_DIFF_DISABLE_PATHSPEC_MATCH;
            opts.pathspec = *spec.get();
            QList<FileChange> changes;
            {
                BATCODE_PROFILE("git.diff_disco_lfs");
                if (git_diff_index_to_workdir(&raw, m_repo, nullptr, &opts) == 0) {
                    DiffPtr diff(raw);
                    changes = diffToChanges(diff.get(), m_repo);
                }
            }
            QHash<QString, int> byPath;
            for (int i = 0; i < changes.size(); ++i)
                byPath.insert(changes.at(i).path, i);
            QList<FileChange> merged;
            merged.reserve(cliUnstaged.size());
            for (const StatusEntry &e : std::as_const(cliUnstaged)) {
                const auto it = byPath.constFind(e.path);
                if (it != byPath.constEnd()) {
                    merged.append(changes.at(*it));
                    if (e.code == QLatin1Char('U') || e.code == QLatin1Char('D'))
                        merged.last().code = e.code;
                } else {
                    FileChange c;
                    c.path = e.path;
                    c.code = e.code;
                    c.binary = true;   // contenido gestionado por LFS
                    merged.append(c);
                }
            }
            return merged;
        }
    }

    if (staged) {
        TreePtr headTree;
        git_object *obj = nullptr;
        if (git_revparse_single(&obj, m_repo, "HEAD^{tree}") == 0)
            headTree.reset(reinterpret_cast<git_tree *>(obj));
        git_index *idxRaw = nullptr;
        if (!freshIndex(&idxRaw))
            return {};
        IndexPtr index(idxRaw);
        if (!check(git_diff_tree_to_index(&raw, m_repo, headTree.get(), index.get(), &opts), "diff"))
            return {};
    } else {
        // UPDATE_INDEX: guarda en el índice lo comprobado y la próxima vez no se relee
        opts.flags = GIT_DIFF_INCLUDE_UNTRACKED | GIT_DIFF_SHOW_UNTRACKED_CONTENT
            | GIT_DIFF_RECURSE_UNTRACKED_DIRS | GIT_DIFF_UPDATE_INDEX;
        if (!check(git_diff_index_to_workdir(&raw, m_repo, nullptr, &opts), "diff"))
            return {};
    }
    DiffPtr diff(raw);
    return diffToChanges(diff.get(), m_repo);
}

QRecursiveMutex *GitRepository::repositoryLock(const QString &workdir)
{
    static QMutex registryMutex;
    static QHash<QString, QRecursiveMutex *> registry;   // uno por repositorio, vive hasta el final
    const QMutexLocker lock(&registryMutex);
    const QString key = QDir::cleanPath(workdir).toLower();
    QRecursiveMutex *&mutex = registry[key];
    if (!mutex)
        mutex = new QRecursiveMutex;
    return mutex;
}

bool GitRepository::loadWorkingState(QList<FileChange> *staged, QList<FileChange> *unstaged) const
{
    staged->clear();
    unstaged->clear();
    if (!m_repo)
        return false;
    BATCODE_PROFILE("git.cargar_estado", m_workdir);
    const QMutexLocker lock(repositoryLock(m_workdir));

    // Un solo "git status" (usa la caché de árboles del índice y aplica LFS) dice qué cambió;
    // libgit2 solo calcula los parches de esos archivos, sin recorrer todo el árbol
    QList<StatusEntry> cliStaged, cliUnstaged;
    if (gitExecutable().isEmpty() || !cliStatus(m_workdir, &cliStaged, &cliUnstaged, false, &m_lastError)) {
        *staged = workingChanges(true);
        *unstaged = workingChanges(false);
        return true;
    }

    auto merge = [](const QList<StatusEntry> &entries, QList<FileChange> details, bool useCliCode) {
        QHash<QString, int> byPath;
        for (int i = 0; i < details.size(); ++i)
            byPath.insert(details.at(i).path, i);
        QList<FileChange> merged;
        merged.reserve(entries.size());
        for (const StatusEntry &e : entries) {
            const auto it = byPath.constFind(e.path);
            if (it != byPath.constEnd()) {
                merged.append(details.at(*it));
                if (useCliCode || e.code == QLatin1Char('U'))
                    merged.last().code = e.code;
            } else {
                FileChange c;
                c.path = e.path;
                c.oldPath = e.oldPath;
                c.code = e.code;
                c.binary = true;   // sin detalle (p. ej. contenido gestionado por LFS)
                merged.append(c);
            }
        }
        return merged;
    };

    if (!cliStaged.isEmpty()) {
        BATCODE_PROFILE("git.parches_preparados");
        QStringList paths;
        for (const StatusEntry &e : std::as_const(cliStaged)) {
            paths << e.path;
            if (!e.oldPath.isEmpty())
                paths << e.oldPath;   // para que libgit2 vea el renombrado
        }
        PathSpec spec(paths);
        git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
        opts.flags = GIT_DIFF_DISABLE_PATHSPEC_MATCH;
        opts.pathspec = *spec.get();
        TreePtr headTree;
        git_object *obj = nullptr;
        if (git_revparse_single(&obj, m_repo, "HEAD^{tree}") == 0)
            headTree.reset(reinterpret_cast<git_tree *>(obj));
        QList<FileChange> details;
        git_index *idxRaw = nullptr;
        if (freshIndex(&idxRaw)) {
            IndexPtr index(idxRaw);
            git_diff *raw = nullptr;
            if (git_diff_tree_to_index(&raw, m_repo, headTree.get(), index.get(), &opts) == 0) {
                DiffPtr diff(raw);
                details = diffToChanges(diff.get(), m_repo);
            }
        }
        *staged = merge(cliStaged, details, false);
    }

    if (!cliUnstaged.isEmpty()) {
        BATCODE_PROFILE("git.parches_sin_preparar");
        QStringList paths;
        for (const StatusEntry &e : std::as_const(cliUnstaged))
            paths << e.path;
        PathSpec spec(paths);
        git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
        opts.flags = GIT_DIFF_INCLUDE_UNTRACKED | GIT_DIFF_SHOW_UNTRACKED_CONTENT
            | GIT_DIFF_RECURSE_UNTRACKED_DIRS | GIT_DIFF_DISABLE_PATHSPEC_MATCH;
        opts.pathspec = *spec.get();
        QList<FileChange> details;
        git_diff *raw = nullptr;
        if (git_diff_index_to_workdir(&raw, m_repo, nullptr, &opts) == 0) {
            DiffPtr diff(raw);
            details = diffToChanges(diff.get(), m_repo);
        }
        *unstaged = merge(cliUnstaged, details, false);
    }
    return true;
}

QString GitRepository::stagedSignature() const
{
    // Lo preparado (HEAD → índice) sin parches ni renombrados: comparar árbol e índice no lee
    // ningún archivo del disco, así que vale para decidir si hace falta recargar
    if (!m_repo)
        return {};
    BATCODE_PROFILE("git.firma_preparados");
    TreePtr headTree;
    git_object *obj = nullptr;
    if (git_revparse_single(&obj, m_repo, "HEAD^{tree}") == 0)
        headTree.reset(reinterpret_cast<git_tree *>(obj));
    git_index *idxRaw = nullptr;
    if (!freshIndex(&idxRaw))
        return {};
    IndexPtr index(idxRaw);
    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    git_diff *raw = nullptr;
    if (git_diff_tree_to_index(&raw, m_repo, headTree.get(), index.get(), &opts) != 0)
        return {};
    DiffPtr diff(raw);
    QString signature;
    for (size_t i = 0, n = git_diff_num_deltas(diff.get()); i < n; ++i) {
        const git_diff_delta *d = git_diff_get_delta(diff.get(), i);
        signature += QString(deltaCode(d->status)) + QString::fromUtf8(d->new_file.path) + QLatin1Char(':')
            + QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(d->new_file.id.id), 8).toHex())
            + QLatin1Char('\n');
    }
    return signature;
}

bool GitRepository::checkoutBranch(const QString &branchName)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    if (!m_repo)
        return false;
    git_reference *raw = nullptr;
    const QByteArray name = branchName.toUtf8();
    if (!check(git_branch_lookup(&raw, m_repo, name.constData(), GIT_BRANCH_LOCAL), "rama"))
        return false;
    ReferencePtr ref(raw);
    git_object *target = nullptr;
    if (!check(git_reference_peel(&target, ref.get(), GIT_OBJECT_COMMIT), "rama"))
        return false;
    ObjectPtr holder(target);

    reloadIndex();
    git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
    opts.checkout_strategy = GIT_CHECKOUT_SAFE;
    if (!check(git_checkout_tree(m_repo, target, &opts), "checkout"))
        return false;
    return check(git_repository_set_head(m_repo, git_reference_name(ref.get())), "HEAD");
}

bool GitRepository::stage(const QString &path)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    return stagePaths({path});
}

bool GitRepository::stagePaths(const QStringList &paths)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    BATCODE_PROFILE("git.preparar");
    if (!m_repo || paths.isEmpty())
        return false;
    // Con Git LFS hay que pasar por el filtro "clean" (guarda el puntero, no el binario)
    if (usesGitLfs(m_workdir) && !gitExecutable().isEmpty()) {
        const bool ok = runGitOnPaths(m_workdir,
                                      {QStringLiteral("--literal-pathspecs"), QStringLiteral("add"),
                                       QStringLiteral("-A")},
                                      paths, &m_lastError);
        reloadIndex();
        return ok;
    }
    git_index *raw = nullptr;
    if (!freshIndex(&raw))
        return false;
    IndexPtr index(raw);
    bool ok = true;   // un archivo que falla no impide preparar los demás
    for (const QString &path : paths) {
        const QByteArray p = path.toUtf8();
        const bool exists = QFileInfo::exists(m_workdir + QLatin1Char('/') + path);
        const int rc = exists ? git_index_add_bypath(index.get(), p.constData())
                              : git_index_remove_bypath(index.get(), p.constData());
        ok = check(rc, "stage") && ok;
    }
    return check(git_index_write(index.get()), "index write") && ok;
}

bool GitRepository::stageAll()
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    QStringList paths;
    for (const StatusEntry &e : status().unstaged)
        paths << e.path;
    return paths.isEmpty() || stagePaths(paths);
}

bool GitRepository::unstagePaths(const QStringList &paths)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    if (!m_repo || paths.isEmpty())
        return false;
    PathSpec spec(paths);
    ObjectPtr head;
    git_object *obj = nullptr;
    if (git_revparse_single(&obj, m_repo, "HEAD") == 0)
        head.reset(obj);
    reloadIndex();
    // Con target == nullptr (sin commits) libgit2 elimina las entradas del índice
    return check(git_reset_default(m_repo, head.get(), spec.get()), "unstage");
}

bool GitRepository::unstage(const QString &path)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    return unstagePaths({path});
}

bool GitRepository::unstageAll()
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    QStringList paths;
    for (const StatusEntry &e : status().staged)
        paths << e.path;
    return paths.isEmpty() || unstagePaths(paths);
}

bool GitRepository::discard(const QString &path)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    if (!m_repo)
        return false;
    // Con Git LFS, git checkout aplica el filtro "smudge" (escribe el binario, no el puntero)
    if (usesGitLfs(m_workdir) && !gitExecutable().isEmpty()) {
        QString error;
        if (runGitOnPaths(m_workdir, {QStringLiteral("--literal-pathspecs"), QStringLiteral("checkout")},
                          {path}, &error)) {
            reloadIndex();
            return true;
        }
    }
    PathSpec spec({path});
    git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
    opts.checkout_strategy = GIT_CHECKOUT_FORCE | GIT_CHECKOUT_DISABLE_PATHSPEC_MATCH;
    opts.paths = *spec.get();
    reloadIndex();
    return check(git_checkout_index(m_repo, nullptr, &opts), "discard");
}

QStringList GitRepository::splitPatchHunks(const QString &patch)
{
    QStringList hunks;
    QString current;
    for (const QString &line : patch.split(QLatin1Char('\n'))) {
        if (line.startsWith(QLatin1String("@@")) && !current.trimmed().isEmpty()) {
            hunks << current.trimmed();
            current.clear();
        }
        current += line;
        current += QLatin1Char('\n');
    }
    if (!current.trimmed().isEmpty())
        hunks << current.trimmed();
    return hunks;
}

namespace {

QString pathForDiff(const QString &path)
{
    return QString(path).replace(QLatin1Char('\\'), QLatin1Char('/'));
}

QString unifiedHunkPatch(const GitRepository::FileChange &c, const QString &hunk)
{
    const QString oldP = (c.code == QLatin1Char('A') || c.code == QLatin1Char('?'))
                             ? QStringLiteral("/dev/null")
                             : pathForDiff(c.oldPath.isEmpty() ? c.path : c.oldPath);
    const QString newP =
        c.code == QLatin1Char('D') ? QStringLiteral("/dev/null") : pathForDiff(c.path);
    return QStringLiteral("diff --git a/%1 b/%2\n--- a/%3\n+++ b/%4\n%5\n")
        .arg(oldP, newP, oldP, newP, hunk);
}

} // namespace

bool GitRepository::applyHunk(const FileChange &file, const QString &hunk, bool toIndex, bool reverse)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    if (!m_repo || hunk.trimmed().isEmpty())
        return false;
    const QString git = gitExecutable();
    if (git.isEmpty()) {
        m_lastError = gtr("No se encontró git en el PATH");
        return false;
    }
    if (toIndex && !reverse && (file.code == QLatin1Char('?') || file.code == QLatin1Char('A'))) {
        QProcess intent;
        intent.setWorkingDirectory(m_workdir);
        intent.start(git, {QStringLiteral("add"), QStringLiteral("-N"), file.path});
        intent.waitForFinished(30'000);
    }
    const QByteArray patch = unifiedHunkPatch(file, hunk).toUtf8();
    QTemporaryFile tmp;
    tmp.setAutoRemove(true);
    if (!tmp.open()) {
        m_lastError = gtr("No se pudo crear un archivo temporal");
        return false;
    }
    tmp.write(patch);
    tmp.close();

    QProcess p;
    p.setWorkingDirectory(m_workdir);
    QStringList args{QStringLiteral("apply"), QStringLiteral("--whitespace=nowarn")};
    if (toIndex)
        args << QStringLiteral("--cached");
    if (reverse)
        args << QStringLiteral("--reverse");
    args << tmp.fileName();
    p.start(git, args);
    if (!p.waitForFinished(120'000)) {
        m_lastError = gtr("git apply no terminó a tiempo");
        return false;
    }
    if (p.exitCode() != 0) {
        const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        m_lastError = err.isEmpty() ? gtr("git apply falló (código %1)").arg(p.exitCode()) : err;
        return false;
    }
    return true;
}

bool GitRepository::resolveConflicts(const QStringList &paths, bool theirs)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    if (!m_repo || paths.isEmpty())
        return false;
    if (gitExecutable().isEmpty()) {
        m_lastError = gtr("No se encontró git en el PATH");
        return false;
    }
    const QString lit = QStringLiteral("--literal-pathspecs");
    // Etapas del índice en conflicto: 1 base, 2 ours, 3 theirs
    const char wanted = theirs ? '3' : '2';
    QStringList toCheckout, toRemove;
    for (const QString &path : paths) {
        QByteArray out;
        if (!runGitCapture(m_workdir, {lit, QStringLiteral("ls-files"), QStringLiteral("-u"),
                                       QStringLiteral("--"), path},
                           &out, &m_lastError))
            return false;
        bool hasVersion = false;
        for (const QByteArray &line : out.split('\n')) {
            // "<modo> <sha> <etapa>\t<ruta>"
            const int tab = line.indexOf('\t');
            if (tab >= 2 && line.at(tab - 1) == wanted && line.at(tab - 2) == ' ')
                hasVersion = true;
        }
        if (hasVersion)
            toCheckout << path;
        else
            toRemove << path;
    }
    bool ok = true;
    if (!toCheckout.isEmpty()) {
        ok = runGitOnPaths(m_workdir, {lit, QStringLiteral("checkout"),
                                       theirs ? QStringLiteral("--theirs") : QStringLiteral("--ours")},
                           toCheckout, &m_lastError)
            && runGitOnPaths(m_workdir, {lit, QStringLiteral("add")}, toCheckout, &m_lastError);
    }
    if (ok && !toRemove.isEmpty())
        ok = runGitOnPaths(m_workdir, {lit, QStringLiteral("rm"), QStringLiteral("-f"), QStringLiteral("-q")},
                           toRemove, &m_lastError);
    reloadIndex();
    return ok;
}

bool GitRepository::restartMerge(const QStringList &paths)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    if (!m_repo || paths.isEmpty())
        return false;
    const bool ok = runGitOnPaths(m_workdir, {QStringLiteral("--literal-pathspecs"), QStringLiteral("checkout"),
                                              QStringLiteral("-m")},
                                  paths, &m_lastError);
    reloadIndex();
    return ok;
}

bool GitRepository::markUnresolved(const QStringList &paths)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    if (!m_repo || paths.isEmpty())
        return false;
    const bool ok = runGitOnPaths(m_workdir, {QStringLiteral("update-index"), QStringLiteral("--unresolve")},
                                  paths, &m_lastError);
    reloadIndex();
    return ok;
}

bool GitRepository::isMerging() const
{
    return m_repo && QFileInfo::exists(QDir(gitDir()).filePath(QStringLiteral("MERGE_HEAD")));
}

QString GitRepository::configValue(const QString &key) const
{
    QByteArray out;
    if (!m_repo || !runGitCapture(m_workdir, {QStringLiteral("config"), QStringLiteral("--get"), key}, &out, nullptr,
                                  15'000))
        return {};
    return QString::fromUtf8(out).trimmed();
}

bool GitRepository::discardAll()
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    if (!m_repo)
        return false;
    if (usesGitLfs(m_workdir) && !gitExecutable().isEmpty()) {
        const bool ok = runGitCapture(m_workdir, {QStringLiteral("reset"), QStringLiteral("--hard"),
                                                  QStringLiteral("HEAD")}, nullptr, &m_lastError);
        reloadIndex();
        return ok;
    }
    git_object *raw = nullptr;
    if (!check(git_revparse_single(&raw, m_repo, "HEAD^{commit}"), "HEAD"))
        return false;
    ObjectPtr head(raw);
    git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
    opts.checkout_strategy = GIT_CHECKOUT_FORCE;
    reloadIndex();
    return check(git_reset(m_repo, head.get(), GIT_RESET_HARD, &opts), "reset");
}

bool GitRepository::commit(const QString &message, QString *newCommitId)
{
    const QMutexLocker writeLock(repositoryLock(m_workdir));   // no a la vez que una carga en segundo plano
    BATCODE_PROFILE("git.commit");
    if (!m_repo)
        return false;
    if (message.trimmed().isEmpty()) {
        m_lastError = gtr("El mensaje del commit está vacío");
        return false;
    }

    git_signature *sigRaw = nullptr;
    if (git_signature_default(&sigRaw, m_repo) < 0) {
        m_lastError = gtr(
            "Configura tu identidad de Git:\n"
            "  git config --global user.name \"Tu Nombre\"\n"
            "  git config --global user.email \"tu@correo\"");
        return false;
    }
    SignaturePtr sig(sigRaw);

    git_index *idxRaw = nullptr;
    if (!freshIndex(&idxRaw))
        return false;
    IndexPtr index(idxRaw);

    git_oid treeId;
    if (!check(git_index_write_tree(&treeId, index.get()), "write tree"))
        return false;
    git_tree *tRaw = nullptr;
    if (!check(git_tree_lookup(&tRaw, m_repo, &treeId), "tree"))
        return false;
    TreePtr tree(tRaw);

    CommitPtr parent;
    git_object *obj = nullptr;
    if (git_revparse_single(&obj, m_repo, "HEAD^{commit}") == 0)
        parent.reset(reinterpret_cast<git_commit *>(obj));

    if (parent) {
        const git_oid *parentTree = git_commit_tree_id(parent.get());
        if (git_oid_equal(parentTree, &treeId)) {
            m_lastError = gtr("No hay cambios preparados para el commit");
            return false;
        }
    }

    QByteArray msg = message.trimmed().toUtf8();
    msg.append('\n');

    git_oid commitId;
    const int rc = parent
        ? git_commit_create_v(&commitId, m_repo, "HEAD", sig.get(), sig.get(), nullptr,
                              msg.constData(), tree.get(), 1, parent.get())
        : git_commit_create_v(&commitId, m_repo, "HEAD", sig.get(), sig.get(), nullptr,
                              msg.constData(), tree.get(), 0);
    if (!check(rc, "commit"))
        return false;

    if (newCommitId) {
        char buf[GIT_OID_HEXSZ + 1] = {};
        git_oid_tostr(buf, sizeof(buf), &commitId);
        *newCommitId = QString::fromLatin1(buf);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Historial de un archivo y blame
// ---------------------------------------------------------------------------
namespace {

// SHA del contenido de `path` en el árbol del commit (vacío si no existe)
QString blobIdAt(git_commit *commit, const QByteArray &path)
{
    git_tree *tree = nullptr;
    if (git_commit_tree(&tree, commit) != 0)
        return QString();
    TreePtr treeHolder(tree);
    git_tree_entry *entry = nullptr;
    if (git_tree_entry_bypath(&entry, tree, path.constData()) != 0)
        return QString();
    const QString id = oidToString(git_tree_entry_id(entry));
    git_tree_entry_free(entry);
    return id;
}

} // namespace

QList<GitRepository::CommitInfo> GitRepository::fileHistory(const QString &path, int maxCount) const
{
    constexpr int kMaxScanned = 20000;
    QList<CommitInfo> result;
    if (!m_repo)
        return result;
    git_revwalk *wRaw = nullptr;
    if (!check(git_revwalk_new(&wRaw, m_repo), "revwalk"))
        return result;
    RevwalkPtr walk(wRaw);
    git_revwalk_sorting(walk.get(), GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);
    if (git_revwalk_push_head(walk.get()) != 0)
        return result;

    const QByteArray p = path.toUtf8();
    git_oid oid;
    int scanned = 0;
    while (result.size() < maxCount && scanned++ < kMaxScanned && git_revwalk_next(&oid, walk.get()) == 0) {
        git_commit *cRaw = nullptr;
        if (git_commit_lookup(&cRaw, m_repo, &oid) != 0)
            continue;
        CommitPtr commit(cRaw);
        const QString mine = blobIdAt(commit.get(), p);

        // Como "git log -- <ruta>": el commit cuenta si el archivo difiere de todos sus padres
        const unsigned parents = git_commit_parentcount(commit.get());
        bool changed = parents == 0 ? !mine.isEmpty() : true;
        for (unsigned i = 0; i < parents && changed; ++i) {
            git_commit *pRaw = nullptr;
            if (git_commit_parent(&pRaw, commit.get(), i) != 0)
                continue;
            CommitPtr parent(pRaw);
            if (blobIdAt(parent.get(), p) == mine)
                changed = false;
        }
        if (!changed)
            continue;

        CommitInfo info;
        info.id = oidToString(&oid);
        info.shortId = info.id.left(7);
        info.summary = QString::fromUtf8(git_commit_summary(commit.get()));
        const git_signature *author = git_commit_author(commit.get());
        info.author = QString::fromUtf8(author->name);
        info.time = QDateTime::fromSecsSinceEpoch(author->when.time);
        info.parentCount = int(parents);
        result << info;
    }
    return result;
}

QList<GitRepository::BlameLine> GitRepository::blame(const QString &path) const
{
    QList<BlameLine> result;
    if (!m_repo)
        return result;

    git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
    git_blame *base = nullptr;
    const QByteArray p = path.toUtf8();
    if (!check(git_blame_file(&base, m_repo, p.constData(), &opts), "blame"))
        return result;

    // Contenido actual del archivo, para incluir las líneas aún no confirmadas
    QFile file(m_workdir + QLatin1Char('/') + path);
    QByteArray data;
    if (file.open(QIODevice::ReadOnly))
        data = file.readAll();

    git_blame *current = nullptr;
    git_blame *use = base;
    if (!data.isNull() && git_blame_buffer(&current, base, data.constData(), size_t(data.size())) == 0)
        use = current;

    // Autor y fecha por commit (la firma del bloque puede faltar con git_blame_buffer)
    QHash<QString, QPair<QString, QDateTime>> authors;
    auto authorOf = [this, &authors](const git_oid *oid) {
        const QString id = oidToString(oid);
        if (!authors.contains(id)) {
            QPair<QString, QDateTime> info;
            git_commit *c = nullptr;
            if (git_commit_lookup(&c, m_repo, oid) == 0) {
                const git_signature *a = git_commit_author(c);
                info = {QString::fromUtf8(a->name), QDateTime::fromSecsSinceEpoch(a->when.time)};
                git_commit_free(c);
            }
            authors.insert(id, info);
        }
        return authors.value(id);
    };

    QList<QByteArray> lines = data.split('\n');
    if (!lines.isEmpty() && lines.last().isEmpty())
        lines.removeLast();
    for (int i = 0; i < lines.size(); ++i) {
        BlameLine line;
        QByteArray text = lines.at(i);
        if (text.endsWith('\r'))
            text.chop(1);
        line.text = QString::fromUtf8(text);
        if (const git_blame_hunk *hunk = git_blame_get_hunk_byline(use, size_t(i) + 1)) {
            if (!git_oid_is_zero(&hunk->final_commit_id)) {
                line.commitId = oidToString(&hunk->final_commit_id);
                const auto info = authorOf(&hunk->final_commit_id);
                line.author = info.first;
                line.time = info.second;
            }
        }
        result << line;
    }
    if (current)
        git_blame_free(current);
    git_blame_free(base);
    return result;
}

// ---------------------------------------------------------------------------
// Rama remota (upstream), adelantos/atrasos y remotos
// ---------------------------------------------------------------------------
bool GitRepository::isHeadDetached() const
{
    return m_repo && git_repository_head_detached(m_repo) == 1;
}

QString GitRepository::upstreamName() const
{
    if (!m_repo || isHeadDetached())
        return QString();
    git_reference *headRaw = nullptr;
    if (git_repository_head(&headRaw, m_repo) != 0)
        return QString();
    ReferencePtr head(headRaw);
    git_reference *upRaw = nullptr;
    if (git_branch_upstream(&upRaw, head.get()) != 0)
        return QString();
    ReferencePtr upstream(upRaw);
    const char *name = nullptr;
    if (git_branch_name(&name, upstream.get()) != 0 || !name)
        return QString();
    return QString::fromUtf8(name);
}

bool GitRepository::aheadBehind(int *ahead, int *behind) const
{
    *ahead = *behind = 0;
    if (!m_repo || isHeadDetached())
        return false;
    git_reference *headRaw = nullptr;
    if (git_repository_head(&headRaw, m_repo) != 0)
        return false;
    ReferencePtr head(headRaw);
    git_reference *upRaw = nullptr;
    if (git_branch_upstream(&upRaw, head.get()) != 0)
        return false;
    ReferencePtr upstream(upRaw);
    const git_oid *local = git_reference_target(head.get());
    const git_oid *remote = git_reference_target(upstream.get());
    if (!local || !remote)
        return false;
    size_t a = 0, b = 0;
    if (git_graph_ahead_behind(&a, &b, m_repo, local, remote) != 0)
        return false;
    *ahead = int(a);
    *behind = int(b);
    return true;
}

QString GitRepository::upstreamCommitId() const
{
    const QString upstream = upstreamName();
    return upstream.isEmpty() ? QString() : resolveCommit(QStringLiteral("refs/remotes/") + upstream);
}

bool GitRepository::isAncestor(const QString &ancestor, const QString &descendant) const
{
    if (!m_repo || ancestor.isEmpty() || descendant.isEmpty())
        return false;
    if (ancestor == descendant)
        return true;
    git_oid a, d;
    if (git_oid_fromstr(&a, ancestor.toLatin1().constData()) != 0
        || git_oid_fromstr(&d, descendant.toLatin1().constData()) != 0)
        return false;
    return git_graph_descendant_of(m_repo, &d, &a) == 1;
}

QStringList GitRepository::firstParentChain(const QString &commitId) const
{
    QStringList chain;
    QString current = headCommitId();
    while (!current.isEmpty()) {
        git_oid oid;
        if (git_oid_fromstr(&oid, current.toLatin1().constData()) != 0)
            return {};
        git_commit *raw = nullptr;
        if (git_commit_lookup(&raw, m_repo, &oid) != 0)
            return {};
        CommitPtr commit(raw);
        if (git_commit_parentcount(raw) > 1)
            return {};
        chain << current;
        if (current == commitId)
            return chain;
        current = git_commit_parentcount(raw) == 1 ? oidToString(git_commit_parent_id(raw, 0)) : QString();
    }
    return {};
}

QStringList GitRepository::remoteNames() const
{
    QStringList names;
    if (!m_repo)
        return names;
    git_strarray remotes = {nullptr, 0};
    if (git_remote_list(&remotes, m_repo) == 0) {
        for (size_t i = 0; i < remotes.count; ++i)
            names << QString::fromUtf8(remotes.strings[i]);
        git_strarray_dispose(&remotes);
    }
    return names;
}

bool GitRepository::isIgnored(const QString &absolutePath, bool isDirectory) const
{
    if (!m_repo)
        return false;
    QString rel = QDir(m_workdir).relativeFilePath(absolutePath);
    if (rel.isEmpty() || rel.startsWith(QLatin1String("..")))
        return false;
    if (isDirectory)
        rel += QLatin1Char('/');
    int ignored = 0;
    const QByteArray p = rel.toUtf8();
    if (git_ignore_path_is_ignored(&ignored, m_repo, p.constData()) != 0)
        return false;
    return ignored == 1;
}
