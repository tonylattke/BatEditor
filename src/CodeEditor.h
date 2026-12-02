#pragma once

#include "CodeFolding.h"

#include <QHash>
#include <QList>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QTextCursor>

#include <functional>

class LineNumberArea;
class QListWidget;
class QTimer;
class Minimap;

// Editor de código con:
//  - números de línea y resaltado de la línea actual
//  - cursores múltiples (Ctrl+clic, Ctrl+D, Ctrl+Shift+L, Ctrl+Alt+↑/↓)
//  - autoindentación, sangría por bloques y comentar/descomentar
//  - búsqueda y reemplazo (texto o expresión regular)
class CodeEditor : public QPlainTextEdit
{
    Q_OBJECT
public:
    explicit CodeEditor(QWidget *parent = nullptr);

    // --- Configuración ---
    void setIndentWidth(int spaces);
    int indentWidth() const { return m_indentWidth; }
    void setLineCommentToken(const QString &token) { m_lineComment = token; }
    // Cierre automático: `pairs` son parejas apertura/cierre seguidas ("()[]{}\"\"''"),
    // closeTags cierra etiquetas HTML/XML al escribir '>'
    void setAutoPairs(const QString &pairs, bool closeTags);
    void setAutoCloseEnabled(bool enabled) { m_autoClose = enabled; }

    // --- Autocompletado de palabras ---
    // Fuente externa (índice del proyecto): palabras que empiezan por el prefijo
    using CompletionSource = std::function<QStringList(const QString &prefix)>;
    void setCompletionSource(CompletionSource source) { m_completionSource = std::move(source); }
    void setCompletionKeywords(const QStringList &keywords) { m_completionKeywords = keywords; }
    void setWordCompletionEnabled(bool enabled);
    bool isCompletionVisible() const;
    QStringList completionItems() const;    // lo que muestra la lista (para pruebas)
    int completionIndex() const;
    void hideCompletion();
    bool autoCloseEnabled() const { return m_autoClose; }
    void setShowLineNumbers(bool show);
    void setShowMinimap(bool show);                 // miniatura del archivo a la derecha
    bool showMinimap() const { return m_showMinimap; }
    Minimap *minimap() const { return m_minimap; }
    void setPersistentHighlights(const QList<QTextCursor> &ranges);  // resaltados fijos (p. ej. resultados)

    // --- Cursores múltiples ---
    int cursorCount() const { return m_extraCursors.size() + 1; }
    QList<QTextCursor> allCursors() const;          // ordenados por posición
    void clearExtraCursors();
    void addNextOccurrence();                       // Ctrl+D
    void selectAllOccurrencesOfSelection();         // Alt+F3
    void splitSelectionIntoLines();                 // Ctrl+Shift+L
    void addCursorAbove();                          // Ctrl+Alt+↑
    void addCursorBelow();                          // Ctrl+Alt+↓

    // --- Edición ---
    void copyAll();
    void cutAll();
    void pasteAll();
    void toggleLineComment();                       // Ctrl+/
    void duplicateLines();                          // Ctrl+Shift+D
    void moveLines(bool up);                        // Ctrl+Shift+↑/↓
    void indentSelection(bool unindent);
    void goToLine(int line);

    // --- Plegado de bloques entre (), [] y {} que ocupan varias líneas ---
    void setFoldSyntax(const FoldSyntax &syntax);
    bool isFoldable(int blockNumber) const;
    bool isFolded(int blockNumber) const;
    void fold(int blockNumber);
    void unfold(int blockNumber);
    void toggleFold(int blockNumber);
    void foldAtCursor();                            // Ctrl+Shift+[
    void unfoldAtCursor();                          // Ctrl+Shift+]

    // --- Búsqueda ---
    struct SearchOptions {
        bool regex = false;
        bool caseSensitive = false;
        bool wholeWord = false;
    };
    void setSearch(const QString &pattern, const SearchOptions &options);
    void clearSearch();
    int searchMatchCount() const { return m_searchMatches.size(); }
    int currentSearchIndex() const;
    bool searchIsValid() const { return m_searchRegex.isValid(); }
    bool findNext(bool backward = false);
    bool replaceCurrent(const QString &replacement);
    int replaceAll(const QString &replacement);
    bool selectAllMatches();

    // --- Usado por LineNumberArea ---
    int lineNumberAreaWidth() const;
    void lineNumberAreaPaintEvent(QPaintEvent *event);
    void lineNumberAreaMousePress(const QPoint &pos);
    void lineNumberAreaMouseMove(const QPoint &pos);

Q_SIGNALS:
    void cursorsChanged();
    // Ctrl + rueda del ratón: +1 / -1 punto (la ventana cambia la fuente de todas las pestañas)
    void fontSizeStepRequested(int delta);

protected:
    bool event(QEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void focusOutEvent(QFocusEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void changeEvent(QEvent *e) override;

private:
    using CursorOp = std::function<void(QTextCursor &)>;

    bool isEditorCommand(QKeyEvent *e) const;
    bool handleEditorCommand(QKeyEvent *e);
    void handleKeyPress(QKeyEvent *e);
    bool handleCompletionKey(QKeyEvent *e);
    void updateCompletion();
    void acceptCompletion();
    QString completionPrefix() const;
    QStringList documentWords() const;
    bool handleMultiCursorKey(QKeyEvent *e);

    void applyToAllCursors(const CursorOp &op);
    void setCursors(const QTextCursor &main, const QList<QTextCursor> &extras);
    void normalizeCursors();
    QList<int> selectedBlockNumbers() const;

    void insertNewline(QTextCursor &c) const;
    // Escribe `text` aplicando el cierre automático (parejas, saltar el cierre, envolver la selección)
    void typeText(QTextCursor &c, const QString &text) const;
    QChar closerFor(QChar opener) const;
    bool isCloser(QChar ch) const;
    void closeHtmlTag(QTextCursor &c) const;
    void smartBackspace(QTextCursor &c, bool word) const;
    QString indentUnit() const { return QString(m_indentWidth, QLatin1Char(' ')); }

    void updateLineNumberAreaWidth();
    void updateLineNumberArea(const QRect &rect, int dy);
    void updateExtraSelections();
    void recomputeSearchMatches();

    void recomputeFoldRanges();
    void applyFolds();                              // visibilidad de los bloques según m_foldedAnchors
    void revealBlock(int blockNumber);              // despliega los pliegues que ocultan ese bloque
    int innermostFoldAt(int blockNumber) const;     // apertura del rango más interior que contiene la línea
    int blockAtGutterY(int y) const;
    QHash<int, int> m_foldRanges;                   // apertura -> cierre (solo rangos con líneas interiores)
    QList<QTextCursor> m_foldedAnchors;             // inicio de las líneas plegadas (siguen las ediciones)
    QHash<int, QRect> m_foldMarkerRects;            // marcador "⋯" de cada línea plegada, en el viewport
    FoldSyntax m_foldSyntax;
    QTimer *m_foldTimer = nullptr;
    int m_foldHoverBlock = -1;

    LineNumberArea *m_lineNumberArea = nullptr;
    Minimap *m_minimap = nullptr;
    bool m_showMinimap = false;
    void updateMinimapGeometry();
    QList<QTextCursor> m_extraCursors;
    int m_indentWidth = 4;
    bool m_showLineNumbers = true;
    QString m_lineComment = QStringLiteral("//");

    QRegularExpression m_searchRegex;
    bool m_searchActive = false;
    bool m_searchCaseSensitive = false;
    QList<QTextCursor> m_searchMatches;
    QList<QTextCursor> m_persistentHighlights;
    QString m_autoPairs = QStringLiteral("()[]{}\"\"''");
    bool m_autoCloseTags = false;
    bool m_autoClose = true;

    QListWidget *m_completion = nullptr;
    CompletionSource m_completionSource;
    QStringList m_completionKeywords;
    bool m_wordCompletion = true;
    mutable int m_docWordsRevision = -1;
    mutable QStringList m_docWords;       // palabras del propio documento (caché por revisión)
    int m_zoomWheelDelta = 0;   // giro acumulado de Ctrl+rueda (touchpads envían pasos pequeños)
};
