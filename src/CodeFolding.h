#pragma once

#include <QHash>
#include <QString>
#include <QStringList>

class QTextDocument;

// Qué hay que saltarse al buscar parejas (), [] y {} para que las que van dentro
// de cadenas o comentarios no cuenten. Vacío = texto plano: cuenta todo.
struct FoldSyntax {
    QStringList lineComments;     // "//", "#"...
    QString blockCommentStart;    // "/*"
    QString blockCommentEnd;      // "*/"
    QString stringDelimiters;     // "\"'"
};

namespace CodeFolding {

// Rangos plegables: número de bloque de la apertura -> número de bloque del cierre
// (siempre posterior). Si una línea abre varios, se queda el que cierra más lejos.
QHash<int, int> computeFoldRanges(const QTextDocument *doc, const FoldSyntax &syntax);

} // namespace CodeFolding
