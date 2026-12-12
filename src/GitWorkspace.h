#pragma once

#include <QStringList>
#include <QWidget>

class QStackedWidget;
class QTabWidget;
class RepositoryHome;
class RepositoryView;

// Modo Git: un repositorio por pestaña.
class GitWorkspace : public QWidget
{
    Q_OBJECT
public:
    explicit GitWorkspace(QWidget *parent = nullptr);

    // Abre (o activa) el repositorio que contiene `path`. Devuelve false si no es un repositorio.
    bool openRepository(const QString &path, bool activate = true, QString *error = nullptr);
    bool hasRepositoryFor(const QString &path) const;
    QStringList repositoryPaths() const;
    QString currentRepositoryPath() const;
    void setCurrentRepository(const QString &path);
    void closeCurrent();
    void reopenLastClosed();
    void switchRepository(int step);   // Ctrl+Tab / Ctrl+Shift+Tab: pestaña siguiente / anterior (circular)
    RepositoryView *currentView() const;
    void setLogVisible(bool visible);   // en todas las pestañas, también en las que se abran después
    bool isLogVisible() const { return m_logVisible; }

public Q_SLOTS:
    // full: también ramas e historial aunque no hayan cambiado (F5, botón Actualizar)
    void refreshCurrent(bool full = false);
    void refreshRepositoryContaining(const QString &filePath);
    void promptOpenRepository();
    void showHome();   // abrir, crear o clonar un repositorio

Q_SIGNALS:
    void openFileRequested(const QString &absolutePath);
    void openFolderRequested(const QString &absolutePath);
    void openTerminalRequested(const QString &absolutePath);
    void statusMessage(const QString &message);
    void repositoriesChanged();
    void logCloseRequested();

private:
    RepositoryView *viewAt(int index) const;
    int indexOfPath(const QString &workdir) const;

    QStackedWidget *m_stack;
    RepositoryHome *m_home;
    QTabWidget *m_tabs;
    QStringList m_closedRepositoryPaths;
    bool m_logVisible = false;
};
