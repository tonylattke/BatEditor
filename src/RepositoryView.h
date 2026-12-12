#pragma once

#include "GitRepository.h"

#include <QHash>
#include <QSet>
#include <QPointer>
#include <QWidget>

#include <atomic>
#include <memory>
#include <optional>

class FileDiffWidget;
class LazyFileSlot;
class QFileSystemWatcher;
class QTimer;
class QLabel;
class QListWidget;
class QProcess;
class QListWidgetItem;
class QPlainTextEdit;
class QScrollArea;
class QSplitter;
class QTabWidget;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

// Un repositorio abierto en el modo Git. Tres secciones:
//   1) Ubicaciones: ramas, remotos, etiquetas, stashes, submódulos, worktrees
//   2) Commits / Archivos del commit seleccionado (o de los cambios actuales)
//   3) Detalle: mensaje, autor, padres y diff de cada archivo (o el formulario de commit)
class RepositoryView : public QWidget
{
    Q_OBJECT
public:
    explicit RepositoryView(QWidget *parent = nullptr);

    bool open(const QString &path, QString *error = nullptr);
    QString path() const { return m_repo.workdir(); }
    QString title() const { return m_repo.displayName(); }
    GitRepository &repository() { return m_repo; }

    // --- Operaciones remotas (usan el programa git instalado) ---
    bool isBusy() const { return m_process != nullptr; }
    // extraEnv se aplica después de las variables por defecto (GIT_EDITOR, etc.)
    void runGit(const QStringList &args, const QString &title = QString(),
                const QHash<QString, QString> &extraEnv = {});

    // Panel de logs a la derecha del detalle: comandos git y acciones de esta vista
    void setLogVisible(bool visible);
    void appendLog(const QString &text);

public Q_SLOTS:
    void reload();            // cambios actuales; ramas e historial solo si cambiaron las refs
    void forceFullReload();   // todo (F5, botón Actualizar)
    void pull();               // usa la opción de pull elegida por última vez
    void push();
    void fetch();
    void showPullOptions();
    void showPushOptions();
    void showMergePalette();
    void showCommandPalette();
    void createBranch();       // pide un nombre, crea la rama en HEAD y cambia a ella
    void changeRemoteUrl();    // git remote set-url origin y --push origin con la misma URL

Q_SIGNALS:
    void openFileRequested(const QString &absolutePath);
    void openFolderRequested(const QString &absolutePath);
    void openTerminalRequested(const QString &absolutePath);   // "Abrir en terminal"
    void openRepositoryRequested(const QString &absolutePath);   // p. ej. un submódulo, en otra pestaña
    void statusMessage(const QString &message);
    void commandFinished(bool ok, const QString &output);
    void logCloseRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    // Un archivo seleccionado en la pestaña "Archivos"
    struct FileRef {
        QString path;      // relativo al repositorio
        QString section;   // "staged", "unstaged", "untracked" o "commit"
        QChar code;
    };

    QList<FileRef> selectedFiles() const;
    void selectFileForMenu(const QString &key);
    void showFileMenu(const QPoint &globalPos);
    void resolveConflicts(const QStringList &paths, bool theirs);
    void launchMergeTool(const QStringList &paths);
    void toggleStageSelected();
    void stageFiles(const QList<FileRef> &files, bool stage);
    void discardFiles(const QList<FileRef> &files);
    void deleteFiles(const QList<FileRef> &files);
    // Secciones de cambios (modificados / sin seguimiento / preparados): plegar y menú
    void toggleSection(const QString &id);
    void setAllSectionsCollapsed(bool collapsed);
    void showSectionMenu(const QString &id, const QPoint &globalPos);
    // Pestaña Archivos agrupada por carpetas (filas de carpeta plegables; clic derecho = sus archivos)
    void groupFileList();
    void applyFolderCollapse();
    void toggleFolder(QListWidgetItem *folderRow);
    void showFolderMenu(QListWidgetItem *folderRow, const QPoint &globalPos);
    void setGroupByFolder(bool group);
    void savePatch(bool staged);
    void savePatchFromGit(const QStringList &args, const QString &suggestedName);
    // Menú contextual de la lista de commits
    void showCommitMenu(const QPoint &pos);
    void showWorkingMenu(const QPoint &globalPos);   // fila de cambios sin confirmar
    void stageAllChanges();
    void discardAllChanges();
    void stageHunk(const GitRepository::FileChange &file, int index);
    void discardUnstagedHunk(const GitRepository::FileChange &file, int index);
    void unstageHunk(const GitRepository::FileChange &file, int index);
    void discardStagedHunk(const GitRepository::FileChange &file, int index);
    void checkoutCommit(const QString &sha);
    void createBranchAt(const QString &sha);
    void createTagAt(const QString &sha);
    void resetTo(const QString &sha, const QString &mode);
    void editCommitMessage(const QString &sha);
    // op: reword, squash, up, down o drop (ver RebaseHelper)
    void rewriteHistory(const QString &op, const QString &sha, const QString &message = QString());
    void showFileHistory(const QString &path);
    void showBlame(const QString &path);
    void openContainingFolder(const QString &path);
    QWidget *backHeader(const QString &title, QWidget *parent);
    QString absolutePath(const QString &path) const;

    QWidget *buildRemoteButtons(QWidget *parent);
    void updateRemoteButtons();
    void showMergeOptions(const QString &branch);
    void showSwitchPalette();
    void finishCommand(bool ok);
    void pushSetUpstream(const QString &branch);   // git push --set-upstream <origin> <rama>
    void runGitChain(QList<QStringList> commands);
    void optimizeRepository();
    // Qué hacer con los submódulos después de cambiar de rama
    enum class SubmoduleSwitch {
        None,            // no tocarlos (sin submódulos, o rama nueva desde la actual)
        FollowBranch,    // cambiar a la rama del mismo nombre los que la tengan
        RecordedCommit,  // dejarlos en el commit que registra la rama (git submodule update)
    };
    // Pregunta qué hacer con los submódulos (si hay alguno inicializado); nullopt si se cancela.
    // Sin submódulos, muestra `question` como confirmación simple si confirmWithoutSubmodules.
    std::optional<SubmoduleSwitch> askSubmoduleSwitch(const QString &branch, const QString &question,
                                                      bool confirmWithoutSubmodules);
    void applySubmoduleSwitch(SubmoduleSwitch mode, const QString &branch);
    void switchBranchWithGit(const QStringList &args, const QString &title, const QString &branch,
                             SubmoduleSwitch mode);
    QStringList initializedSubmodules() const;   // rutas absolutas
    QList<QStringList> submoduleSwitchCommands(const QString &branch) const;
    void switchSubmodulesTo(const QString &branch);
    void runNextSubmoduleSwitch();
    void showCommandOutput();
    QStringList mergeableBranches(QStringList *descriptions) const;

    void buildUi();
    // Recarga sola cuando git cambia el repositorio desde fuera (terminal, otro editor…)
    void watchRepository();
    void onRepositoryChanged();
    QString repositoryStateKey() const;
    QString refsStateKey() const;
    void updateWorkingItem();
    void loadWorkingChanges();   // rellena m_stagedChanges y m_unstagedChanges
    void reloadLocations();
    // Calcula en segundo plano la rama y los cambios de cada submódulo y worktree
    void refreshLocationStates();
    void applyLocationState(QTreeWidgetItem *item, const GitRepository::WorkState &state);
    // Ojo de Ubicaciones: oculta ramas, remotos y etiquetas (y los commits que solo ellos alcanzan)
    QStringList visibilityKeys(const QTreeWidgetItem *item) const;   // la del elemento y sus descendientes
    bool isItemHidden(const QTreeWidgetItem *item) const;
    void updateHiddenRoles();
    void toggleRefVisibility(QTreeWidgetItem *item);
    QString hiddenRefsSettingsKey() const;
    void loadHiddenRefs();
    void saveHiddenRefs() const;
    void reloadCommits(bool refreshDetail = true);
    void showSelection();
    void showWorkingDirectory();
    void showCommit(const QString &commitId);
    void selectCommit(const QString &commitId);
    void onLocationClicked(QTreeWidgetItem *item);
    void onLocationDoubleClicked(QTreeWidgetItem *item);
    void showLocationMenu(const QPoint &pos);
    void checkout(const QString &branch);
    void checkoutRemoteBranch(const QString &remoteBranch, const QString &remote);
    void openSubmodule(const QString &path);
    void showWorktreeGroupMenu(const QPoint &pos);
    GitRepository::Locations::WorktreeInfo worktreeFromItem(QTreeWidgetItem *item) const;
    void openWorktreePath(const QString &path);
    void addWorktree();
    void removeWorktree(const GitRepository::Locations::WorktreeInfo &wt, bool force);
    void lockWorktree(const GitRepository::Locations::WorktreeInfo &wt);
    void unlockWorktree(const GitRepository::Locations::WorktreeInfo &wt);
    void pruneWorktrees();
    void repairWorktree(const QString &path);
    void openWorktreeTerminal(const QString &path);
    void renameBranch(const QString &branch);
    void deleteBranch(const QString &branch, const QString &target);
    void deleteRemoteBranch(const QString &remoteBranch, const QString &remote);   // git push <remote> --delete
    void scrollToFile(const QString &key);
    void queueMaterializeSlots();
    void materializeVisibleSlots();   // crea los diffs de los huecos cerca de la zona visible
    // header: parte fija sobre el detalle (no se desplaza con el scroll), p. ej. el commit
    void setDetailWidget(QWidget *content, QWidget *header = nullptr);
    void report(bool ok, const QString &action);
    void doCommit();

    GitRepository m_repo;
    // Carga en segundo plano: un GitRepository propio (con sus cachés calientes) en el hilo
    std::shared_ptr<GitRepository> m_loaderRepo = std::make_shared<GitRepository>();
    bool m_loading = false;          // hay una carga en curso
    bool m_reloadAgain = false;      // se pidió otra mientras tanto
    int m_commitLimit = 200;         // commits cargados en el historial (crece al hacer scroll)
    bool m_historyComplete = false;  // ya están todos
    bool m_loadingMoreCommits = false;
    QString m_workingContentKey;     // lo último que se dibujó en "cambios actuales"
    void startLoad();
    void finishLoad(QList<GitRepository::FileChange> staged, QList<GitRepository::FileChange> unstaged);
    QString workingContentKey() const;
    QString indexStamp() const;   // fecha y tamaño de .git/index
    QString m_indexStamp;         // el de después de la última carga

    QWidget *m_sidebar = nullptr;
    QLabel *m_branchLabel = nullptr;
    QTreeWidget *m_locations = nullptr;
    QTabWidget *m_middleTabs = nullptr;
    QListWidget *m_commits = nullptr;
    QListWidget *m_files = nullptr;
    QScrollArea *m_detail = nullptr;
    QWidget *m_detailPane = nullptr;     // cabecera fija + m_detail
    QWidget *m_detailHeader = nullptr;
    QSplitter *m_splitter = nullptr;
    // Proporciones por defecto al mostrarse por primera vez con su ancho real
    void applyDefaultSplitterSizes();
    bool m_defaultSizesApplied = false;
    QWidget *m_logPanel = nullptr;
    QPlainTextEdit *m_logView = nullptr;
    int m_logOutputStart = 0;            // en m_commandOutput: lo que ya se pasó al log
    int m_lastExitCode = 0;
    void flushCommandLog();

    bool m_workingSelected = true;       // "cambios actuales" seleccionado
    QString m_selectedCommit;            // si no, el commit mostrado
    QString m_commitDraft;               // mensaje de commit en edición
    bool m_filesAreWorking = false;      // la pestaña "Archivos" muestra los cambios actuales
    bool m_reloadPending = false;        // reload() pedido mientras la vista estaba oculta
    QFileSystemWatcher *m_gitWatcher = nullptr;
    QTimer *m_gitWatchTimer = nullptr;
    QString m_stateKey;                  // HEAD, ramas y preparados de la última recarga
    QString m_refsKey;                   // ramas, etiquetas y stashes con los que se cargó el historial
    bool m_fullReloadNeeded = true;
    QList<GitRepository::FileChange> m_stagedChanges;     // de la última recarga
    QList<GitRepository::FileChange> m_unstagedChanges;   // incluye los sin seguimiento ('?')
    QHash<QString, QPointer<LazyFileSlot>> m_fileSlots;   // clave de archivo -> su hueco en el detalle
    QList<QPointer<LazyFileSlot>> m_lazySlots;            // huecos aún sin diff
    QHash<QString, QPointer<FileDiffWidget>> m_reusableDiffs;   // diffs de la vista anterior, para reutilizar
    bool m_materializeQueued = false;
    QSet<QString> m_collapsedSections;   // ids de las secciones plegadas
    bool m_groupByFolder = true;         // pestaña Archivos agrupada por carpetas
    QSet<QString> m_collapsedFolders;    // "sección|carpeta" plegadas en la pestaña Archivos
    QHash<QString, QList<FileRef>> m_sectionFiles;  // archivos de cada sección mostrada
    // Descarta resultados de recargas anteriores; los hilos de fondo también lo leen
    std::shared_ptr<std::atomic<int>> m_locationStateGeneration = std::make_shared<std::atomic<int>>(0);
    QHash<QString, GitRepository::WorkState> m_locationStates;   // ruta absoluta -> último estado
    QSet<QString> m_hiddenRefs;   // claves de GitRepository::log() ocultas; se guardan por repositorio

    // Operaciones remotas
    QProcess *m_process = nullptr;
    QString m_runningTitle;
    QString m_commandOutput;
    int m_runCounter = 0;
    QString m_pushRetryBranch;   // push en curso: si falla por no tener upstream, se reintenta con --set-upstream
    // Al terminar el cambio de rama en curso: qué hacer con los submódulos y con qué rama
    SubmoduleSwitch m_pendingSubmoduleSwitch = SubmoduleSwitch::None;
    QString m_pendingSubmoduleBranch;
    QList<QStringList> m_submoduleQueue;      // "git -C <submódulo> switch …" pendientes
    bool m_submoduleQueueActive = false;
    QString m_submoduleQueueBranch;
    int m_submoduleQueueTotal = 0;
    QStringList m_submoduleFailures;
    QWidget *m_outputBar = nullptr;
    QLabel *m_outputLabel = nullptr;
    QToolButton *m_outputDetails = nullptr;
    QToolButton *m_pullButton = nullptr;
    QToolButton *m_pullMenuButton = nullptr;
    QToolButton *m_pushButton = nullptr;
    QToolButton *m_pushMenuButton = nullptr;
    QToolButton *m_fetchButton = nullptr;
    QToolButton *m_mergeButton = nullptr;
    QToolButton *m_moreButton = nullptr;
};
