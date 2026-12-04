#pragma once

#include "ClaudeCli.h"
#include "ClaudeSession.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QWidget>

#include <functional>

class McpEditorHost;
class QFrame;
class QLabel;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QTabBar;
class QTimer;
class QToolButton;
class QVBoxLayout;
class ChatMarkdown;
class ChatToolRow;

// Una conversación del panel de chat: mensajes, herramientas, permisos y la caja de
// entrada con modo (Ask/Agent/Plan), modelo y esfuerzo
class ChatView : public QWidget
{
    Q_OBJECT
public:
    struct Environment {
        McpEditorHost *host = nullptr;
        QString projectRoot;
        QString storageDir;
        std::function<ClaudeSession::Options()> baseOptions;   // cwd, prompt y servidores MCP actuales
    };

    ChatView(const Environment &env, const QJsonObject &record, QWidget *parent = nullptr);
    ~ChatView() override;

    QString id() const { return m_id; }
    QString title() const { return m_title; }
    void setTitle(const QString &title);
    bool isBusy() const;
    bool isEmpty() const { return m_items.isEmpty(); }
    QJsonObject record() const;
    void save() const;
    void stop();
    void focusInput();
    void setModelList(const QJsonArray &models);
    void refreshContextChip();
    void applyOptionsChange();   // servidores MCP o carpeta cambiaron

Q_SIGNALS:
    void titleChanged();
    void busyChanged(bool busy);
    void filesChanged(const QStringList &paths);
    void turnCompleted();
    void modelsReceived(const QJsonArray &models);
    void mcpStatusChanged(const QJsonArray &servers);
    void accountProblem(const QString &message);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void buildUi();
    void sendCurrent();
    // Archivos e imágenes adjuntos al próximo mensaje
    void addAttachment(const QString &path);
    void addAttachments(const QStringList &paths);
    void removeAttachment(const QString &path);
    void clearAttachments();
    void rebuildAttachmentBar();
    void chooseAttachments();
    bool pasteImageFromClipboard();
    QString attachmentsDir() const;
    QString contextBlock(QString *chip) const;
    ClaudeSession::Options sessionOptions() const;
    void updateModeButton();
    void updateModelButton();
    QMenu *buildModelMenu();
    void setMode(ClaudeSession::Mode mode);

    // Construcción de la conversación
    void addItem(const QJsonObject &item, bool persist = true);
    QWidget *createItemWidget(const QJsonObject &item);
    void appendWidget(QWidget *w);
    void scrollToBottomSoon(bool force = false);
    void finalizeLive();
    void finalizeText();
    void finalizeThinking();
    void onTextDelta(const QString &text);
    void onThinkingDelta(const QString &text);
    void onAssistantMessage(const QJsonObject &message);
    void onToolResult(const QString &id, const QString &text, bool isError);
    void onPermission(const QString &requestId, const QString &tool, const QJsonObject &input, const QString &toolUseId);
    void onTurnFinished(const QJsonObject &result);
    void onFailed(const QString &message);
    void showPermissionCard(const QString &requestId, const QString &tool, const QJsonObject &input);
    void showPlanCard(const QString &requestId, const QJsonObject &input);
    void showQuestionCard(const QString &requestId, const QJsonObject &input);
    void showDenialsCard(const QJsonArray &denials);
    void removeCard(const QString &requestId);
    bool isAlwaysAllowed(const QString &tool, const QJsonObject &input) const;
    static QString allowRule(const QString &tool, const QJsonObject &input);
    QString relativePath(const QString &path) const;

    Environment m_env;
    ClaudeSession *m_session;
    QString m_id;
    QString m_title;
    bool m_customTitle = false;
    QDateTime m_created;
    QJsonArray m_items;
    QStringList m_alwaysAllow;   // reglas "Permitir siempre en este chat"
    ClaudeSession::Mode m_mode = ClaudeSession::Mode::Agent;
    QString m_model;
    QString m_effort;
    QString m_activeModel;       // el que informa la CLI al arrancar (system/init)
    QJsonArray m_models;
    bool m_autoContext = true;
    bool m_autoApprove = false;          // modo automático: todo permiso se concede sin preguntar

    QScrollArea *m_scroll = nullptr;
    QWidget *m_list = nullptr;
    QVBoxLayout *m_listLayout = nullptr;
    QLabel *m_emptyHint = nullptr;
    QPlainTextEdit *m_input = nullptr;
    QToolButton *m_modeButton = nullptr;
    QToolButton *m_modelButton = nullptr;
    QToolButton *m_contextButton = nullptr;
    class QCheckBox *m_autoCheck = nullptr;
    QToolButton *m_attachButton = nullptr;
    QToolButton *m_fileButton = nullptr;     // 📎 adjuntar archivos o imágenes
    QWidget *m_attachBar = nullptr;          // adjuntos pendientes (con ✕ para quitarlos)
    QStringList m_attachments;               // rutas absolutas
    QToolButton *m_sendButton = nullptr;
    QLabel *m_contextChip = nullptr;
    QLabel *m_busyLabel = nullptr;
    QTimer *m_busyTimer = nullptr;
    int m_busyTick = 0;

    // Respuesta en curso
    ChatMarkdown *m_liveText = nullptr;
    QString m_liveBuffer;
    ChatToolRow *m_liveThinking = nullptr;
    QString m_thinkingBuffer;
    QTimer *m_renderTimer = nullptr;
    QHash<QString, ChatToolRow *> m_toolRows;     // tool_use_id -> fila
    QHash<QString, int> m_toolItems;              // tool_use_id -> índice en m_items
    QHash<QString, QJsonObject> m_toolInputs;
    QHash<QString, QPointer<QWidget>> m_cards;    // request_id -> tarjeta de permiso
    QStringList m_editedFiles;
    qint64 m_turnStart = 0;
};

// Panel lateral de chats con Claude: pestañas de conversación, historial del proyecto,
// cuenta de Claude Code y servidores MCP (BatCode, .mcp.json del proyecto, Unreal)
class ChatPanel : public QWidget
{
    Q_OBJECT
public:
    ChatPanel(McpEditorHost *host, QWidget *parent = nullptr);
    ~ChatPanel() override;

    void setProject(const QString &root);
    QString project() const { return m_root; }
    void setMcpHostKey(const QString &key) { m_hostKey = key; }
    void focusInput();
    void shutdown();   // guarda los chats y termina los procesos de claude
    bool hasBusyChats() const;
    void refreshContext();   // el archivo activo o la selección cambiaron

Q_SIGNALS:
    void terminalCommandRequested(const QString &directory, const QString &command);
    void filesChanged(const QStringList &paths);
    void turnCompleted();
    void openFolderRequested();
    void closeRequested();

protected:
    void showEvent(QShowEvent *event) override;

private:
    QString storageDir() const;
    QString workingDirectory() const;
    QString systemPrompt() const;
    QStringList mcpConfigFiles() const;
    ClaudeSession::Options baseOptions() const;
    ChatView *currentView() const;
    ChatView *viewAt(int index) const;
    ChatView *newChat(const QJsonObject &record = QJsonObject(), bool activate = true);
    void openRecord(const QString &id);
    void closeChat(int index, bool deleteRecord = false);
    void renameChat(int index);
    void saveIndex() const;
    void updateTabTitle(ChatView *view);
    void showHistoryMenu();
    void showMoreMenu();
    void showMcpClientDialog();
    void setUnrealUrl();
    void checkAccount(bool pollUntilLoggedIn = false);
    void updateBanner();
    void updateMcpChips(const QJsonArray &servers);
    void login();
    void install();

    McpEditorHost *m_host;
    QString m_root;
    QString m_hostKey;
    QTabBar *m_tabBar = nullptr;
    QStackedWidget *m_stack = nullptr;
    QWidget *m_chips = nullptr;
    QFrame *m_banner = nullptr;
    QLabel *m_bannerText = nullptr;
    QPushButton *m_bannerAction = nullptr;
    QPushButton *m_bannerCheck = nullptr;
    ClaudeCli::Status m_status;
    bool m_statusKnown = false;
    bool m_checking = false;
    int m_pollLeft = 0;
    QTimer *m_pollTimer = nullptr;
    QJsonArray m_models;
    QJsonArray m_mcpServers;
};
