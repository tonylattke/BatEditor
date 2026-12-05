#include "EditorTab.h"

#include "CodeEditor.h"
#include "DiffHighlighter.h"
#include "FindBar.h"
#include "LanguageDefinitions.h"
#include "FileViewer.h"
#include "ImageViewer.h"
#include "SyntaxHighlighter.h"
#include "Theme.h"

#include <QAbstractTableModel>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLineEdit>
#include <QScrollBar>
#include <QMouseEvent>
#include <QStackedWidget>
#include <QTableView>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextFrame>
#include <QTextTable>
#include <QTimer>
#include <QToolButton>
#include <QFileInfo>
#include <QSaveFile>
#include <QStringDecoder>
#include <QUrl>
#include <QVBoxLayout>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

EditorTab::EditorTab(Kind kind, QWidget *parent)
    : QWidget(parent)
    , m_kind(kind)
    , m_editor(new CodeEditor(this))
    , m_findBar(new FindBar(m_editor, this))
{
    m_pages = new QStackedWidget(this);
    m_pages->addWidget(m_editor);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_pages, 1);
    layout->addWidget(m_findBar);

    if (m_kind == Kind::Diff) {
        m_editor->setReadOnly(true);
        m_editor->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        m_highlighter = new DiffHighlighter(m_editor->document());
    } else if (m_kind == Kind::FindResults) {
        m_editor->setReadOnly(true);
        m_editor->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        m_highlighter = new FindInFiles::ResultsHighlighter(m_editor->document());
        m_editor->viewport()->installEventFilter(this);
        m_editor->installEventFilter(this);
    } else {
        m_highlighter = new SyntaxHighlighter(m_editor->document());
        connect(m_editor->document(), &QTextDocument::modificationChanged, this, &EditorTab::titleChanged);

        m_previewButton = new QToolButton(this);
        m_previewButton->setObjectName(QStringLiteral("previewToggle"));
        m_previewButton->setCursor(Qt::PointingHandCursor);
        m_previewButton->hide();
        connect(m_previewButton, &QToolButton::clicked, this, [this] { setPreviewing(!m_previewing); });
        m_previewTimer = new QTimer(this);
        m_previewTimer->setSingleShot(true);
        m_previewTimer->setInterval(300);
        connect(m_previewTimer, &QTimer::timeout, this, &EditorTab::refreshPreview);
        connect(m_editor->document(), &QTextDocument::contentsChanged, this, [this] {
            if (m_previewing)
                m_previewTimer->start();
        });
        m_editor->viewport()->installEventFilter(this);
    }
}

// ---------------------------------------------------------------------------
// Vista previa: JSON / XML formateado, Markdown renderizado
// ---------------------------------------------------------------------------
namespace {

// Formatea JSON conservando el orden de las claves y los comentarios (JSONC);
// QJsonDocument ordenaría las claves y perdería los comentarios.
QString prettyJson(const QString &text, int indentWidth)
{
    const QString unit(indentWidth, QLatin1Char(' '));
    QString out;
    out.reserve(text.size() * 2);
    int depth = 0;
    bool lineStart = true;
    auto newline = [&] {
        out += QLatin1Char('\n');
        out += unit.repeated(depth);
        lineStart = true;
    };
    auto put = [&](QStringView token) {
        out += token;
        lineStart = false;
    };
    const int len = int(text.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = text.at(i);
        if (ch.isSpace())
            continue;
        if (ch == QLatin1Char('"')) {
            int j = i + 1;
            while (j < len && text.at(j) != QLatin1Char('"'))
                j += text.at(j) == QLatin1Char('\\') ? 2 : 1;
            j = qMin(j, len - 1);
            put(QStringView(text).mid(i, j - i + 1));
            i = j;
        } else if (ch == QLatin1Char('/') && i + 1 < len && text.at(i + 1) == QLatin1Char('/')) {
            int j = text.indexOf(QLatin1Char('\n'), i);
            if (j < 0)
                j = len;
            if (!lineStart)
                out += QLatin1Char(' ');
            put(QStringView(text).mid(i, j - i).trimmed());
            newline();
            i = j - 1;
        } else if (ch == QLatin1Char('/') && i + 1 < len && text.at(i + 1) == QLatin1Char('*')) {
            int j = text.indexOf(QLatin1String("*/"), i + 2);
            j = j < 0 ? len : j + 2;
            put(QStringView(text).mid(i, j - i));
            i = j - 1;
        } else if (ch == QLatin1Char('{') || ch == QLatin1Char('[')) {
            // Vacíos en la misma línea: {} y []
            int k = i + 1;
            while (k < len && text.at(k).isSpace())
                ++k;
            const QChar close = ch == QLatin1Char('{') ? QLatin1Char('}') : QLatin1Char(']');
            if (k < len && text.at(k) == close) {
                put(QString(ch) + close);
                i = k;
                continue;
            }
            put(QStringView(&ch, 1));
            ++depth;
            newline();
        } else if (ch == QLatin1Char('}') || ch == QLatin1Char(']')) {
            depth = qMax(0, depth - 1);
            while (out.endsWith(QLatin1Char(' ')))
                out.chop(1);
            if (!lineStart || !out.endsWith(QLatin1Char('\n')))
                newline();
            else
                out += unit.repeated(depth);
            put(QStringView(&ch, 1));
        } else if (ch == QLatin1Char(',')) {
            put(u",");
            newline();
        } else if (ch == QLatin1Char(':')) {
            put(u": ");
        } else {
            int j = i;
            while (j < len && !text.at(j).isSpace() && !QStringView(u"{}[],:\"/").contains(text.at(j)))
                ++j;
            put(QStringView(text).mid(i, qMax(1, j - i)));
            i = qMax(i, j - 1);
        }
    }
    // Las líneas que quedaron solo con sangría (tras un comentario final, por ejemplo)
    QStringList lines = out.split(QLatin1Char('\n'));
    for (QString &line : lines)
        if (line.trimmed().isEmpty())
            line.clear();
    lines.removeAll(QString());
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

// "línea 3, columna 5" para el desplazamiento `offset` de `text`
QString lineAndColumn(const QString &text, int offset)
{
    const QStringView before = QStringView(text).left(offset);
    const int line = int(before.count(QLatin1Char('\n'))) + 1;
    const int column = offset - int(before.lastIndexOf(QLatin1Char('\n')));
    return QCoreApplication::translate("EditorTab", "línea %1, columna %2").arg(line).arg(column);
}

// Quita los extremos del texto solo cuando son sangría (contienen un salto de línea):
// en contenido mixto, "Hola <b>mundo</b>" necesita conservar el espacio.
QString trimLayoutWhitespace(const QString &s)
{
    int begin = 0;
    while (begin < s.size() && s.at(begin).isSpace())
        ++begin;
    int end = int(s.size());
    while (end > begin && s.at(end - 1).isSpace())
        --end;
    if (!QStringView(s).left(begin).contains(QLatin1Char('\n')))
        begin = 0;
    if (!QStringView(s).mid(end).contains(QLatin1Char('\n')))
        end = int(s.size());
    return s.mid(begin, end - begin);
}

// Formatea XML conservando el orden de los atributos, los prefijos y las declaraciones xmlns,
// los comentarios y el CDATA. Si el XML no es válido devuelve una cadena vacía y rellena
// `errorWhere` ("línea 3, columna 5") y `errorMessage`.
QString prettyXml(const QString &text, int indentWidth, QString *errorWhere, QString *errorMessage)
{
    QXmlStreamReader reader(text);
    reader.setNamespaceProcessing(false);
    QString out;
    QXmlStreamWriter writer(&out);
    writer.setAutoFormatting(true);
    writer.setAutoFormattingIndent(indentWidth);
    while (!reader.atEnd()) {
        switch (reader.readNext()) {
        case QXmlStreamReader::StartDocument:
            // Se copia tal cual: al escribir en un QString, QXmlStreamWriter omitiría el encoding
            if (!reader.documentVersion().isEmpty()) {
                const qsizetype end = text.indexOf(QLatin1String("?>"));
                out += QStringView(text).left(end + 2).trimmed();
            }
            break;
        case QXmlStreamReader::StartElement:
            writer.writeStartElement(reader.qualifiedName().toString());
            for (const QXmlStreamAttribute &attribute : reader.attributes())
                writer.writeAttribute(attribute.qualifiedName().toString(), attribute.value().toString());
            break;
        case QXmlStreamReader::EndElement:
            writer.writeEndElement();
            break;
        case QXmlStreamReader::Characters:
            if (reader.isCDATA())
                writer.writeCDATA(reader.text().toString());
            else if (!reader.isWhitespace())
                writer.writeCharacters(trimLayoutWhitespace(reader.text().toString()));
            break;
        case QXmlStreamReader::Comment:
            writer.writeComment(reader.text().toString());
            break;
        case QXmlStreamReader::ProcessingInstruction:
            writer.writeProcessingInstruction(reader.processingInstructionTarget().toString(),
                                              reader.processingInstructionData().toString());
            break;
        case QXmlStreamReader::DTD:
            writer.writeDTD(reader.text().toString());
            break;
        case QXmlStreamReader::EntityReference:
            writer.writeEntityReference(reader.name().toString());
            break;
        default:
            break;
        }
    }
    if (reader.hasError()) {
        *errorWhere = lineAndColumn(text, int(reader.characterOffset()));
        *errorMessage = reader.errorString();
        return QString();
    }
    return out.trimmed() + QLatin1Char('\n');
}

// Filas de un CSV (RFC 4180): los campos entre comillas pueden llevar el separador, saltos de
// línea y comillas dobladas (""). Con `collapse` varios separadores seguidos cuentan como uno y se
// ignoran los de los extremos de la línea (columnas alineadas con espacios). Sin separador, cada
// línea es una sola columna. Las líneas vacías no generan filas.
QList<QStringList> parseCsv(const QString &text, const QString &separator, bool collapse)
{
    QList<QStringList> rows;
    QStringList row;
    QString field;
    bool quoted = false;     // el campo actual empezó con comillas
    bool inQuotes = false;
    const QStringView view(text);
    const int len = int(text.size());
    const int sepLen = int(separator.size());
    auto atSeparator = [&](int i) { return sepLen > 0 && view.mid(i).startsWith(separator); };
    auto endField = [&] {
        if (!collapse || quoted || !field.isEmpty())
            row << field;
        field.clear();
        quoted = false;
    };
    auto endRow = [&] {
        endField();
        if (!(row.isEmpty() || (row.size() == 1 && row.first().isEmpty())))
            rows << row;
        row.clear();
    };
    for (int i = 0; i < len; ++i) {
        const QChar ch = text.at(i);
        if (inQuotes) {
            if (ch != QLatin1Char('"'))
                field += ch;
            else if (i + 1 < len && text.at(i + 1) == QLatin1Char('"'))
                field += text.at(++i);
            else
                inQuotes = false;
        } else if (ch == QLatin1Char('"') && field.isEmpty() && !quoted) {
            inQuotes = quoted = true;
        } else if (atSeparator(i)) {
            endField();
            i += sepLen - 1;
        } else if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) {
            if (ch == QLatin1Char('\r') && i + 1 < len && text.at(i + 1) == QLatin1Char('\n'))
                ++i;
            endRow();
        } else {
            field += ch;
        }
    }
    endRow();
    return rows;
}

// Separador más probable de un CSV según su primera línea: ';' o ',' (por defecto ',')
QString guessCsvSeparator(const QString &firstLine)
{
    return firstLine.count(QLatin1Char(';')) > firstLine.count(QLatin1Char(',')) ? QStringLiteral(";")
                                                                                 : QStringLiteral(",");
}

} // namespace

// Modelo de solo lectura para la vista previa CSV: la primera fila es el encabezado
class CsvModel : public QAbstractTableModel
{
public:
    using QAbstractTableModel::QAbstractTableModel;

    void setRows(QList<QStringList> rows)
    {
        beginResetModel();
        m_header = rows.isEmpty() ? QStringList() : rows.takeFirst();
        m_rows = std::move(rows);
        m_columns = int(m_header.size());
        for (const QStringList &row : std::as_const(m_rows))
            m_columns = qMax(m_columns, int(row.size()));
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(m_rows.size()); }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : m_columns; }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || (role != Qt::DisplayRole && role != Qt::ToolTipRole))
            return {};
        return m_rows.at(index.row()).value(index.column());
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Vertical)
            return section + 1;
        const QString name = m_header.value(section);
        return name.isEmpty() ? QString::number(section + 1) : name;
    }

private:
    QStringList m_header;
    QList<QStringList> m_rows;
    int m_columns = 0;
};

EditorTab::PreviewKind EditorTab::previewKind() const
{
    if (m_kind != Kind::File)
        return PreviewKind::None;
    if (QFileInfo(m_path).suffix().compare(QLatin1String("svg"), Qt::CaseInsensitive) == 0)
        return PreviewKind::Svg;
    const QString name = languageName();
    if (name == QLatin1String("JSON"))
        return PreviewKind::Json;
    if (name == QLatin1String("Markdown"))
        return PreviewKind::Markdown;
    if (name == QLatin1String("HTML / XML")) {
        static const QStringList xmlSuffixes = QStringLiteral(
            "xml svg xaml ui qrc xsd xsl xslt plist csproj vcxproj props targets resx").split(QLatin1Char(' '));
        if (xmlSuffixes.contains(QFileInfo(m_path).suffix().toLower())
            || m_editor->document()->firstBlock().text().trimmed().startsWith(QLatin1String("<?xml")))
            return PreviewKind::Xml;
    }
    const QString suffix = QFileInfo(m_path).suffix().toLower();
    if (suffix == QLatin1String("csv") || suffix == QLatin1String("tsv"))
        return PreviewKind::Csv;
    return PreviewKind::None;
}

void EditorTab::updatePreviewButton()
{
    if (!m_previewButton)
        return;
    const PreviewKind kind = previewKind();
    if (kind == PreviewKind::None && m_previewing)
        setPreviewing(false);
    m_previewButton->setVisible(kind != PreviewKind::None);
    if (kind == PreviewKind::Json || kind == PreviewKind::Xml) {
        m_previewButton->setText(m_previewing ? tr("Original") : tr("{ } Pretty"));
        m_previewButton->setToolTip(m_previewing ? tr("Volver al archivo tal como está")
                                    : kind == PreviewKind::Json
                                        ? tr("Ver el JSON formateado (no modifica el archivo)")
                                        : tr("Ver el XML formateado (no modifica el archivo)"));
    } else if (kind == PreviewKind::Markdown) {
        m_previewButton->setText(m_previewing ? tr("Código") : tr("Vista previa"));
        m_previewButton->setToolTip(m_previewing ? tr("Volver al texto Markdown")
                                                 : tr("Ver el Markdown renderizado"));
    } else if (kind == PreviewKind::Svg) {
        m_previewButton->setText(m_previewing ? tr("Código") : tr("Imagen"));
        m_previewButton->setToolTip(m_previewing ? tr("Volver al código SVG")
                                                 : tr("Ver el SVG como imagen (se actualiza al editar)"));
    } else if (kind == PreviewKind::Csv) {
        m_previewButton->setText(m_previewing ? tr("Original") : tr("Tabla"));
        m_previewButton->setToolTip(m_previewing ? tr("Volver al archivo tal como está")
                                                 : tr("Ver el CSV como tabla (no modifica el archivo)"));
    }
    if (m_csvOptions) {
        m_csvOptions->setVisible(m_previewing && kind == PreviewKind::Csv);
        m_csvOptions->adjustSize();
    }
    m_previewButton->adjustSize();
    positionPreviewButton();
}

void EditorTab::positionPreviewButton()
{
    if (!m_previewButton || m_previewButton->isHidden())
        return;
    QWidget *viewport = m_editor->viewport();
    const PreviewKind kind = previewKind();
    if (m_previewing && (kind == PreviewKind::Json || kind == PreviewKind::Xml) && m_formattedView)
        viewport = m_formattedView->viewport();
    else if (m_previewing && kind == PreviewKind::Markdown && m_markdownView)
        viewport = m_markdownView->viewport();
    else if (m_previewing && kind == PreviewKind::Csv && m_csvView)
        viewport = m_csvView->viewport();
    else if (m_previewing && kind == PreviewKind::Svg && m_svgView)
        viewport = m_svgView;
    const QPoint topRight = viewport->mapTo(this, viewport->rect().topRight());
    m_previewButton->move(topRight.x() - m_previewButton->width() - 10, topRight.y() + 8);
    m_previewButton->raise();
    if (m_csvOptions && m_csvOptions->isVisible()) {
        const QRect button = m_previewButton->geometry();
        m_csvOptions->move(button.left() - m_csvOptions->width() - 6,
                           button.center().y() - m_csvOptions->height() / 2);
        m_csvOptions->raise();
    }
}

void EditorTab::createCsvView()
{
    m_csvModel = new CsvModel(this);
    m_csvView = new QTableView(m_pages);
    m_csvView->setObjectName(QStringLiteral("csvTable"));
    m_csvView->setModel(m_csvModel);
    m_csvView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_csvView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_csvView->setFrameShape(QFrame::NoFrame);
    m_csvView->setWordWrap(false);
    m_csvView->horizontalHeader()->setHighlightSections(false);
    m_csvView->verticalHeader()->setHighlightSections(false);
    m_csvView->verticalHeader()->setDefaultAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_csvView->viewport()->installEventFilter(this);
    m_pages->addWidget(m_csvView);

    m_csvOptions = new QFrame(this);
    m_csvOptions->setObjectName(QStringLiteral("previewOptions"));
    auto *layout = new QHBoxLayout(m_csvOptions);
    layout->setContentsMargins(4, 2, 4, 2);
    layout->setSpacing(4);
    m_csvSeparator = new QComboBox(m_csvOptions);
    m_csvSeparator->setToolTip(tr("Separador"));
    m_csvSeparator->addItem(tr("Espacio"), QStringLiteral(" "));
    m_csvSeparator->addItem(tr("Coma"), QStringLiteral(","));
    m_csvSeparator->addItem(tr("Punto y coma"), QStringLiteral(";"));
    m_csvSeparator->addItem(tr("Personalizado"), QString());
    m_csvCustom = new QLineEdit(m_csvOptions);
    m_csvCustom->setPlaceholderText(tr("Separador"));
    m_csvCustom->setToolTip(tr("Separador"));
    m_csvCustom->setFixedWidth(m_csvCustom->fontMetrics().horizontalAdvance(QLatin1Char('M')) * 6);
    layout->addWidget(m_csvSeparator);
    layout->addWidget(m_csvCustom);

    // Valor inicial: tabulador en .tsv; en .csv, el que más aparece en la primera línea
    if (QFileInfo(m_path).suffix().compare(QLatin1String("tsv"), Qt::CaseInsensitive) == 0) {
        m_csvSeparator->setCurrentIndex(m_csvSeparator->count() - 1);
        m_csvCustom->setText(QStringLiteral("\\t"));
    } else {
        m_csvSeparator->setCurrentIndex(
            m_csvSeparator->findData(guessCsvSeparator(m_editor->document()->firstBlock().text())));
    }
    m_csvCustom->setVisible(m_csvSeparator->currentData().toString().isEmpty());

    connect(m_csvSeparator, &QComboBox::currentIndexChanged, this, [this] {
        const bool custom = m_csvSeparator->currentData().toString().isEmpty();
        m_csvCustom->setVisible(custom);
        m_csvOptions->adjustSize();
        positionPreviewButton();
        refreshPreview();
        if (custom)
            m_csvCustom->setFocus();
    });
    connect(m_csvCustom, &QLineEdit::textChanged, this, &EditorTab::refreshPreview);
}

QString EditorTab::csvSeparator() const
{
    const QString separator = m_csvSeparator->currentData().toString();
    if (!separator.isEmpty())
        return separator;
    QString custom = m_csvCustom->text();
    return custom.replace(QLatin1String("\\t"), QLatin1String("\t"));
}

void EditorTab::setPreviewing(bool previewing)
{
    const PreviewKind kind = previewKind();
    if (kind == PreviewKind::None)
        previewing = false;
    m_previewing = previewing;
    const bool formatted = kind == PreviewKind::Json || kind == PreviewKind::Xml;
    if (previewing && formatted && !m_formattedView) {
        m_formattedView = new CodeEditor(m_pages);
        m_formattedView->setReadOnly(true);
        m_formattedView->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        m_formattedHighlighter = new SyntaxHighlighter(m_formattedView->document());
        m_formattedView->viewport()->installEventFilter(this);
        m_pages->addWidget(m_formattedView);
    } else if (previewing && kind == PreviewKind::Markdown && !m_markdownView) {
        m_markdownView = new QTextBrowser(m_pages);
        m_markdownView->setOpenLinks(false);
        m_markdownView->setFrameShape(QFrame::NoFrame);
        connect(m_markdownView, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
            if (url.scheme().isEmpty() && url.path().isEmpty() && url.hasFragment())
                m_markdownView->scrollToAnchor(url.fragment());
            else
                QDesktopServices::openUrl(url.isRelative()
                                              ? QUrl::fromLocalFile(QFileInfo(m_path).dir().absoluteFilePath(url.path()))
                                              : url);
        });
        m_markdownView->viewport()->installEventFilter(this);
        m_pages->addWidget(m_markdownView);
    } else if (previewing && kind == PreviewKind::Csv && !m_csvView) {
        createCsvView();
    } else if (previewing && kind == PreviewKind::Svg && !m_svgView) {
        m_svgView = new ImageViewer(m_pages);
        m_pages->addWidget(m_svgView);
    }
    if (previewing) {
        if (formatted) {
            const QString langName = kind == PreviewKind::Json ? QStringLiteral("JSON") : QStringLiteral("HTML / XML");
            const LanguageDefinition &lang = Languages::byName(langName);
            m_formattedHighlighter->setLanguage(lang);
            m_formattedView->setFoldSyntax(foldSyntaxFor(lang));
        }
        refreshPreview();
        QWidget *view = formatted                     ? static_cast<QWidget *>(m_formattedView)
                        : kind == PreviewKind::Csv ? static_cast<QWidget *>(m_csvView)
                        : kind == PreviewKind::Svg ? static_cast<QWidget *>(m_svgView)
                                                   : static_cast<QWidget *>(m_markdownView);
        m_pages->setCurrentWidget(view);
        view->setFocus();
    } else {
        m_previewTimer->stop();
        m_pages->setCurrentWidget(m_editor);
        m_editor->setFocus();
    }
    updatePreviewButton();
}

void EditorTab::refreshPreview()
{
    if (!m_previewing)
        return;
    const QString text = m_editor->toPlainText();
    const PreviewKind kind = previewKind();
    if (kind == PreviewKind::Json && m_formattedView) {
        m_formattedView->setFont(m_editor->font());
        QString shown = prettyJson(text, m_editor->indentWidth());
        QJsonParseError error;
        QJsonDocument::fromJson(text.toUtf8(), &error);
        const bool hasComments = text.contains(QLatin1String("//")) || text.contains(QLatin1String("/*"));
        if (error.error != QJsonParseError::NoError && !hasComments && !text.trimmed().isEmpty()) {
            const int offset = int(QString::fromUtf8(text.toUtf8().left(error.offset)).size());
            shown.prepend(tr("// JSON no válido (%1): %2\n").arg(lineAndColumn(text, offset), error.errorString()));
        }
        const int scroll = m_formattedView->verticalScrollBar()->value();
        m_formattedView->setPlainText(shown);
        m_formattedView->verticalScrollBar()->setValue(scroll);
    } else if (kind == PreviewKind::Xml && m_formattedView) {
        m_formattedView->setFont(m_editor->font());
        QString where, message;
        QString shown = text.trimmed().isEmpty() ? QString()
                                                 : prettyXml(text, m_editor->indentWidth(), &where, &message);
        if (!message.isEmpty())
            shown = tr("<!-- XML no válido (%1): %2 -->\n").arg(where, message) + text;
        const int scroll = m_formattedView->verticalScrollBar()->value();
        m_formattedView->setPlainText(shown);
        m_formattedView->verticalScrollBar()->setValue(scroll);
    } else if (kind == PreviewKind::Svg && m_svgView) {
        m_svgView->loadData(text.toUtf8(), QStringLiteral("svg"), displayName(), nullptr);
    } else if (kind == PreviewKind::Csv && m_csvView) {
        const QString separator = csvSeparator();
        const int vScroll = m_csvView->verticalScrollBar()->value();
        const int hScroll = m_csvView->horizontalScrollBar()->value();
        m_csvView->setFont(m_editor->font());
        m_csvModel->setRows(parseCsv(text, separator, separator == QLatin1String(" ")));
        // Los anchos se recalculan solo si cambia la forma de la tabla, para no deshacer los
        // ajustes manuales mientras se edita
        const QString layoutKey = separator + QLatin1Char('|') + QString::number(m_csvModel->columnCount());
        if (layoutKey != m_csvLayoutKey) {
            m_csvLayoutKey = layoutKey;
            m_csvView->resizeColumnsToContents();
            for (int column = 0; column < m_csvModel->columnCount(); ++column)
                if (m_csvView->columnWidth(column) > 400)
                    m_csvView->setColumnWidth(column, 400);
        }
        m_csvView->verticalScrollBar()->setValue(vScroll);
        m_csvView->horizontalScrollBar()->setValue(hScroll);
    } else if (kind == PreviewKind::Markdown && m_markdownView) {
        const Theme::Colors &c = Theme::colors();
        const int scroll = m_markdownView->verticalScrollBar()->value();
        m_markdownView->setSearchPaths({QFileInfo(m_path).absolutePath()});
        QTextDocument *doc = m_markdownView->document();
        doc->setDocumentMargin(24);
        QFont font = Theme::uiFont();
        font.setPointSizeF(font.pointSizeF() + 1);
        doc->setDefaultFont(font);
        doc->setMarkdown(text);
        // Tablas con un solo borde fino y algo de aire en las celdas
        const QList<QTextFrame *> frames = doc->rootFrame()->findChildren<QTextFrame *>();
        for (QTextFrame *frame : frames) {
            if (auto *table = qobject_cast<QTextTable *>(frame)) {
                QTextTableFormat f = table->format();
                f.setBorderCollapse(true);
                f.setBorder(1);
                f.setBorderBrush(c.border);
                f.setCellSpacing(0);
                f.setCellPadding(6);
                table->setFormat(f);
            }
        }
        // Bloques e incisos de código con fondo, como en GitHub
        QTextCursor cursor(doc);
        for (QTextBlock block = doc->begin(); block.isValid(); block = block.next()) {
            if (block.blockFormat().hasProperty(QTextFormat::BlockCodeFence)
                || block.charFormat().fontFixedPitch()) {
                QTextBlockFormat f;
                f.setBackground(c.backgroundAlt);
                cursor.setPosition(block.position());
                cursor.mergeBlockFormat(f);
            }
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const QTextFragment fragment = it.fragment();
                if (!fragment.charFormat().fontFixedPitch())
                    continue;
                QTextCharFormat f;
                f.setBackground(c.panel);
                f.setForeground(c.string);
                f.setFont(Theme::editorFont(m_editor->font().pointSize()));
                cursor.setPosition(fragment.position());
                cursor.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
                cursor.mergeCharFormat(f);
            }
        }
        m_markdownView->verticalScrollBar()->setValue(scroll);
    }
}

void EditorTab::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    positionPreviewButton();
}

bool EditorTab::isModified() const
{
    return m_kind == Kind::File && m_editor->document()->isModified();
}

QString EditorTab::displayName() const
{
    if (m_kind == Kind::Diff)
        return m_diffTitle;
    if (m_kind == Kind::FindResults)
        return tr("Resultados de búsqueda");
    if (m_path.isEmpty())
        return m_untitledIndex > 1 ? tr("sin título %1").arg(m_untitledIndex) : tr("sin título");
    return QFileInfo(m_path).fileName();
}

QString EditorTab::languageName() const
{
    if (m_kind == Kind::Diff)
        return QStringLiteral("Diff");
    if (m_kind == Kind::FindResults)
        return tr("Resultados de búsqueda");
    if (auto *sh = qobject_cast<SyntaxHighlighter *>(m_highlighter))
        return sh->language().name;
    return QString();
}

void EditorTab::setFilePath(const QString &path)
{
    if (m_kind != Kind::File || path == m_path)
        return;
    m_path = path;
    applyLanguage();   // la extensión puede haber cambiado
    Q_EMIT titleChanged();
}

void EditorTab::setLanguageOverride(const QString &name)
{
    if (name == m_languageOverride)
        return;
    m_languageOverride = name;
    applyLanguage();
}

void EditorTab::applyLanguage()
{
    applyLanguage(m_editor->document()->firstBlock().text());
}

void EditorTab::applyLanguage(const QString &firstLine)
{
    if (auto *sh = qobject_cast<SyntaxHighlighter *>(m_highlighter)) {
        const LanguageDefinition &lang = m_languageOverride.isEmpty() ? Languages::forFile(m_path, firstLine)
                                                                      : Languages::byName(m_languageOverride);
        if (lang.name != sh->language().name)
            sh->setLanguage(lang);
        m_editor->setLineCommentToken(lang.lineComment.isEmpty() ? QStringLiteral("#") : lang.lineComment);
        m_editor->setAutoPairs(autoPairsFor(lang), lang.name == QLatin1String("HTML / XML"));
        m_editor->setFoldSyntax(foldSyntaxFor(lang));
        m_editor->setCompletionKeywords(lang.keywords + lang.types + lang.constants);
    }
    updatePreviewButton();
}

bool EditorTab::readText(const QString &path, QString *text, QByteArray *bytes, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    *bytes = file.readAll();

    // UTF-8 por defecto; si no es UTF-8 válido, se interpreta como Latin-1
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    *text = decoder.decode(*bytes);
    if (decoder.hasError())
        *text = QString::fromLatin1(*bytes);
    if (text->startsWith(QChar(0xFEFF)))
        text->remove(0, 1);
    return true;
}

void EditorTab::rememberDisk(const QByteArray &bytes)
{
    const QFileInfo info(m_path);
    m_diskHash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha1);
    m_diskSize = info.size();
    m_diskModified = info.lastModified();
}

bool EditorTab::isViewerFile(const QString &path)
{
    return FileViewer::kindFor(path) != FileViewer::Kind::None;
}

// Visores: el archivo puede pesar gigas (vídeo), así que no se lee entero para la huella;
// basta con el tamaño y la fecha
void EditorTab::rememberViewerDisk()
{
    const QFileInfo info(m_path);
    m_diskHash = QByteArrayLiteral("viewer");
    m_diskSize = info.size();
    m_diskModified = info.lastModified();
}

bool EditorTab::load(const QString &path, QString *error)
{
    const FileViewer::Kind viewerKind = m_kind == Kind::File ? FileViewer::kindFor(path) : FileViewer::Kind::None;
    if (viewerKind != FileViewer::Kind::None) {
        const QFileInfo info(path);
        if (!info.isFile() || !info.isReadable()) {
            if (error)
                *error = info.exists() ? tr("No se puede leer el archivo") : tr("El archivo no existe");
            return false;
        }
        m_path = info.absoluteFilePath();
        if (!m_viewer) {
            m_viewer = FileViewer::create(viewerKind, m_pages);
            m_pages->addWidget(m_viewer);
            m_editor->setReadOnly(true);
            setFocusProxy(m_viewer);
            connect(m_viewer, &FileViewer::summaryChanged, this, &EditorTab::viewerStatusChanged);
        }
        m_viewer->load(m_path, nullptr);   // los errores se muestran dentro del visor
        m_pages->setCurrentWidget(m_viewer);
        rememberViewerDisk();
        Q_EMIT titleChanged();
        return true;
    }

    QString text;
    QByteArray bytes;
    if (!readText(path, &text, &bytes, error))
        return false;

    m_crlf = text.contains(QLatin1String("\r\n"));
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));

    m_path = QFileInfo(path).absoluteFilePath();
    applyLanguage(text.left(text.indexOf(QLatin1Char('\n'))));
    m_editor->setPlainText(text);
    m_editor->document()->setModified(false);
    rememberDisk(bytes);
    Q_EMIT titleChanged();
    return true;
}

EditorTab::DiskState EditorTab::diskState() const
{
    if (m_kind != Kind::File || m_path.isEmpty() || m_diskHash.isEmpty())
        return DiskState::Unchanged;
    const QFileInfo info(m_path);
    if (!info.exists())
        return DiskState::Missing;
    if (info.size() == m_diskSize && info.lastModified() == m_diskModified)
        return DiskState::Unchanged;
    if (m_viewer)
        return DiskState::Changed;   // visores: sin hash (archivos enormes)
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly))
        return DiskState::Unchanged;   // sin permiso o bloqueado: se reintenta en el siguiente aviso
    return QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha1) == m_diskHash ? DiskState::Unchanged
                                                                                          : DiskState::Changed;
}

bool EditorTab::reloadFromDisk(QString *error)
{
    if (m_viewer) {
        m_viewer->load(m_path, nullptr);
        rememberViewerDisk();
        return true;
    }

    QString text;
    QByteArray bytes;
    if (!readText(m_path, &text, &bytes, error))
        return false;
    m_crlf = text.contains(QLatin1String("\r\n"));
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    rememberDisk(bytes);
    if (text == m_editor->toPlainText())
        return true;

    const QTextCursor old = m_editor->textCursor();
    const int line = old.blockNumber();
    const int column = old.positionInBlock();
    const int vscroll = m_editor->verticalScrollBar()->value();
    const int hscroll = m_editor->horizontalScrollBar()->value();

    // Un único paso de deshacer: Ctrl+Z vuelve a la versión anterior
    QTextCursor all(m_editor->document());
    all.beginEditBlock();
    all.select(QTextCursor::Document);
    all.insertText(text);
    all.endEditBlock();
    m_editor->document()->setModified(false);

    const QTextBlock block = m_editor->document()->findBlockByNumber(
        qMin(line, m_editor->document()->blockCount() - 1));
    QTextCursor c(block);
    c.setPosition(block.position() + qMin(column, block.length() - 1));
    m_editor->setTextCursor(c);
    m_editor->verticalScrollBar()->setValue(vscroll);
    m_editor->horizontalScrollBar()->setValue(hscroll);
    Q_EMIT titleChanged();
    return true;
}

bool EditorTab::save(QString *error)
{
    if (m_viewer)
        return true;   // el visor no modifica el archivo
    if (m_path.isEmpty()) {
        if (error)
            *error = tr("El archivo no tiene ruta");
        return false;
    }
    QString text = m_editor->toPlainText();
    if (m_crlf)
        text.replace(QLatin1Char('\n'), QLatin1String("\r\n"));

    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    const QByteArray bytes = text.toUtf8();
    file.write(bytes);
    if (!file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    m_editor->document()->setModified(false);
    rememberDisk(bytes);
    Q_EMIT titleChanged();
    return true;
}

bool EditorTab::saveAs(const QString &path, QString *error)
{
    if (m_viewer) {
        // Guardar como = copiar el archivo tal cual
        if (QFileInfo(path).absoluteFilePath() == m_path)
            return true;
        QFile::remove(path);
        if (!QFile::copy(m_path, path)) {
            if (error)
                *error = tr("No se pudo copiar el archivo");
            return false;
        }
        return load(path, error);
    }
    m_path = QFileInfo(path).absoluteFilePath();
    applyLanguage();
    const bool ok = save(error);
    Q_EMIT titleChanged();
    return ok;
}

void EditorTab::setDiff(const QString &title, const QString &diffText)
{
    m_diffTitle = title;
    m_editor->setPlainText(diffText);
    Q_EMIT titleChanged();
}

// ---------------------------------------------------------------------------
// Resultados de "Buscar en archivos"
// ---------------------------------------------------------------------------
void EditorTab::setFindResults(const FindInFiles::Document &document)
{
    m_results = document;
    m_editor->setPlainText(document.text);
    QList<QTextCursor> highlights;
    for (const auto &[block, column, length] : document.highlights) {
        const QTextBlock b = m_editor->document()->findBlockByNumber(block);
        if (!b.isValid())
            continue;
        QTextCursor c(b);
        c.setPosition(b.position() + column);
        c.setPosition(b.position() + column + length, QTextCursor::KeepAnchor);
        highlights << c;
    }
    m_editor->setPersistentHighlights(highlights);
    m_editor->moveCursor(QTextCursor::Start);
    Q_EMIT titleChanged();
}

QList<FindInFiles::Location> EditorTab::matchLocations() const
{
    QList<FindInFiles::Location> list;
    for (int block : m_results.matchBlocks)
        list << m_results.locations.value(block);
    return list;
}

int EditorTab::matchIndexAtCursor() const
{
    return int(m_results.matchBlocks.indexOf(m_editor->textCursor().blockNumber()));
}

void EditorTab::revealMatch(int index)
{
    if (index < 0 || index >= m_results.matchBlocks.size())
        return;
    const QTextBlock b = m_editor->document()->findBlockByNumber(m_results.matchBlocks.at(index));
    QTextCursor c(b);
    m_editor->setTextCursor(c);
    m_editor->centerCursor();
}

bool EditorTab::eventFilter(QObject *watched, QEvent *event)
{
    // El minimapa y la barra de desplazamiento cambian el ancho útil sin redimensionar la pestaña
    if (event->type() == QEvent::Resize && m_previewButton)
        positionPreviewButton();
    if (m_kind == Kind::FindResults) {
        int block = -1;
        if (watched == m_editor->viewport() && event->type() == QEvent::MouseButtonDblClick) {
            const auto *me = static_cast<QMouseEvent *>(event);
            block = m_editor->cursorForPosition(me->position().toPoint()).blockNumber();
        } else if (watched == m_editor && event->type() == QEvent::KeyPress) {
            const auto *ke = static_cast<QKeyEvent *>(event);
            if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
                block = m_editor->textCursor().blockNumber();
        }
        if (block >= 0) {
            const auto it = m_results.locations.constFind(block);
            if (it != m_results.locations.constEnd()) {
                Q_EMIT locationActivated(it.value());
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

// Parejas que se cierran solas según el lenguaje: paréntesis, corchetes y llaves
// siempre; comillas las del lenguaje (en texto y Markdown solo las dobles y `,
// para no molestar con los apóstrofos; en Rust la ' es de lifetimes)
QString EditorTab::autoPairsFor(const LanguageDefinition &lang)
{
    QString pairs = QStringLiteral("()[]{}");
    QString quotes = lang.stringDelimiters;
    if (lang.name == Languages::plainText().name || lang.name == QLatin1String("Markdown"))
        quotes = QStringLiteral("\"`");
    if (lang.name == QLatin1String("Rust"))
        quotes.remove(QLatin1Char('\''));
    for (const QChar q : quotes)
        if (!pairs.contains(q))
            pairs += QString(q) + q;
    return pairs;
}

// Las parejas (), [] y {} dentro de cadenas o comentarios no cuentan para el plegado.
// En texto plano no hay ni cadenas ni comentarios, así que cuenta todo.
FoldSyntax EditorTab::foldSyntaxFor(const LanguageDefinition &lang)
{
    FoldSyntax syntax;
    if (!lang.lineComment.isEmpty())
        syntax.lineComments << lang.lineComment;
    for (const QString &token : lang.extraLineComments) {
        if (!token.isEmpty() && !token.at(0).isLetter())   // "REM" de Batch solo cuenta al principio de la línea
            syntax.lineComments << token;
    }
    syntax.blockCommentStart = lang.blockCommentStart;
    syntax.blockCommentEnd = lang.blockCommentEnd;
    syntax.stringDelimiters = lang.stringDelimiters;
    if (lang.name == QLatin1String("Rust"))
        syntax.stringDelimiters.remove(QLatin1Char('\''));
    return syntax;
}
