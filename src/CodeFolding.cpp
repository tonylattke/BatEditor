#include "CodeFolding.h"

#include <QTextBlock>
#include <QTextDocument>

#include <vector>

namespace CodeFolding {

namespace {

struct Opener {
    QChar closer;
    int block;
};

constexpr int kMaxCharacters = 20 * 1024 * 1024;

bool startsWithAt(const QString &text, int pos, const QString &token)
{
    return !token.isEmpty() && QStringView(text).mid(pos).startsWith(token);
}

} // namespace

QHash<int, int> computeFoldRanges(const QTextDocument *doc, const FoldSyntax &syntax)
{
    QHash<int, int> ranges;
    if (!doc || doc->characterCount() > kMaxCharacters)
        return ranges;

    std::vector<Opener> stack;
    bool inBlockComment = false;

    for (QTextBlock block = doc->firstBlock(); block.isValid(); block = block.next()) {
        const QString text = block.text();
        const int blockNumber = block.blockNumber();
        const int n = text.size();
        int i = 0;
        while (i < n) {
            if (inBlockComment) {
                const int end = text.indexOf(syntax.blockCommentEnd, i);
                if (end < 0) {
                    i = n;
                    break;
                }
                inBlockComment = false;
                i = end + syntax.blockCommentEnd.size();
                continue;
            }
            if (startsWithAt(text, i, syntax.blockCommentStart) && !syntax.blockCommentEnd.isEmpty()) {
                inBlockComment = true;
                i += syntax.blockCommentStart.size();
                continue;
            }
            bool lineComment = false;
            for (const QString &token : syntax.lineComments) {
                if (startsWithAt(text, i, token)) {
                    lineComment = true;
                    break;
                }
            }
            if (lineComment)
                break;

            const QChar ch = text.at(i);
            if (syntax.stringDelimiters.contains(ch)) {
                // Las cadenas no pasan de una línea: si no se cierra, acaba en el final de la línea
                ++i;
                while (i < n && text.at(i) != ch)
                    i += text.at(i) == QLatin1Char('\\') ? 2 : 1;
                ++i;
                continue;
            }
            if (ch == QLatin1Char('(') || ch == QLatin1Char('[') || ch == QLatin1Char('{')) {
                const QChar closer = ch == QLatin1Char('(') ? QLatin1Char(')')
                                   : ch == QLatin1Char('[') ? QLatin1Char(']')
                                                            : QLatin1Char('}');
                stack.push_back({closer, blockNumber});
            } else if (ch == QLatin1Char(')') || ch == QLatin1Char(']') || ch == QLatin1Char('}')) {
                // Cierre desemparejado: se busca su apertura más cercana; si no hay, se ignora
                for (int k = int(stack.size()) - 1; k >= 0; --k) {
                    if (stack[size_t(k)].closer != ch)
                        continue;
                    const int open = stack[size_t(k)].block;
                    stack.resize(size_t(k));
                    if (blockNumber > open) {
                        auto it = ranges.find(open);
                        if (it == ranges.end())
                            ranges.insert(open, blockNumber);
                        else if (*it < blockNumber)
                            *it = blockNumber;
                    }
                    break;
                }
            }
            ++i;
        }
    }
    return ranges;
}

} // namespace CodeFolding
