#include "TableExport.h"

#include "xlsxcellrange.h"
#include "xlsxchart.h"
#include "xlsxdocument.h"
#include "xlsxworksheet.h"

#include <QLocale>
#include <QSaveFile>

namespace TableExport {

namespace {

bool isNumber(const QVariant &v)
{
    return v.typeId() == QMetaType::Double || v.typeId() == QMetaType::Float || v.typeId() == QMetaType::Int;
}

QString csvCell(const QVariant &v, const QString &point, QChar separator)
{
    if (!v.isValid())
        return {};
    if (v.typeId() == QMetaType::Int)
        return QString::number(v.toInt());
    if (isNumber(v)) {
        QString s = QString::number(v.toDouble(), 'f', 6);
        while (s.contains(QLatin1Char('.')) && (s.endsWith(QLatin1Char('0')) || s.endsWith(QLatin1Char('.'))))
            s.chop(1);
        return s.replace(QLatin1Char('.'), point);
    }
    QString s = v.toString();
    // Quoting CSV does not stop a spreadsheet from executing a cell as a formula.
    // Check past whitespace too: importers differ in what they trim before parsing.
    const QString trimmed = s.trimmed();
    if (!trimmed.isEmpty() && QStringLiteral("=+-@").contains(trimmed.front()))
        s.prepend(QLatin1Char('\''));
    if (s.contains(separator) || s.contains(QLatin1Char('"')) || s.contains(QLatin1Char('\n'))
        || s.contains(QLatin1Char('\r')) || s.startsWith(QLatin1Char(' ')) || s.endsWith(QLatin1Char(' ')))
        s = QLatin1Char('"') + s.replace(QLatin1Char('"'), QLatin1String("\"\"")) + QLatin1Char('"');
    return s;
}

bool cancelled(const std::atomic_bool *cancel)
{
    return cancel && cancel->load(std::memory_order_relaxed);
}

template <typename Append>
bool writeCsv(const Table &table, const QLocale &locale, const std::atomic_bool *cancel, Append append)
{
    if (cancelled(cancel) || !append(QByteArrayView("\xEF\xBB\xBF")))
        return false;
    const QString point = locale.decimalPoint(); // once: for the system locale it is a call to the OS
    const QChar separator = point == QLatin1String(",") ? QLatin1Char(';') : QLatin1Char(',');
    QString line;
    auto writeRow = [&](const auto &row) {
        if (cancelled(cancel))
            return false;
        line.resize(0);
        for (qsizetype i = 0; i < row.size(); ++i) {
            if (i > 0)
                line += separator;
            line += csvCell(row[i], point, separator);
        }
        line += QLatin1String("\r\n");
        return append(line.toUtf8());
    };
    if (!writeRow(table.header))
        return false;
    for (const QVariantList &row : table.rows)
        if (!writeRow(row))
            return false;
    return true;
}

// QXlsx closes its device. This keeps the save file open for commit and records short writes.
class WorkbookOutput final : public QIODevice
{
public:
    WorkbookOutput(QSaveFile &file, const std::atomic_bool *cancel) : m_file(file), m_cancel(cancel)
    {
        QIODevice::open(WriteOnly);
    }

    bool seek(qint64 pos) override
    {
        if (m_failed)
            return false;
        if (pos == QIODevice::pos())
            return true;
        m_failed = !(m_file.seek(pos) && QIODevice::seek(pos));
        return !m_failed;
    }

    bool ok() const { return !m_failed; }

protected:
    qint64 readData(char *, qint64) override { return -1; }

    qint64 writeData(const char *data, qint64 size) override
    {
        if (m_failed || cancelled(m_cancel)) {
            m_failed = true;
            return -1;
        }
        m_failed = m_file.write(data, size) != size;
        return m_failed ? -1 : size;
    }

private:
    QSaveFile &m_file;
    const std::atomic_bool *m_cancel;
    bool m_failed = false;
};

} // namespace

QByteArray toCsv(const Table &table, const QLocale &locale)
{
    QByteArray bytes;
    writeCsv(table, locale, nullptr, [&](QByteArrayView part) {
        bytes.append(part);
        return true;
    });
    return bytes;
}

bool write(const QString &path, const Table &table, bool chart, const QLocale &locale,
           const std::atomic_bool *cancel)
{
    if (cancelled(cancel))
        return false;
    QSaveFile file(path);
    if (path.endsWith(QLatin1String(".csv"), Qt::CaseInsensitive)) {
        auto append = [&](QByteArrayView part) { return file.write(part.data(), part.size()) == part.size(); };
        return file.open(QIODevice::WriteOnly) && writeCsv(table, locale, cancel, append)
               && !cancelled(cancel) && file.commit();
    }

    QXlsx::Document doc;
    QXlsx::Format bold;
    bold.setFontBold(true);
    for (int c = 0; c < table.header.size(); ++c)
        if (!doc.currentWorksheet()->writeString(1, c + 1, table.header[c], bold))
            return false;
    for (int r = 0; r < table.rows.size(); ++r) {
        if (cancelled(cancel))
            return false;
        const QVariantList &row = table.rows[r];
        for (int c = 0; c < row.size(); ++c) {
            const QVariant &value = row[c];
            if (!value.isValid())
                continue;
            const bool written = value.typeId() == QMetaType::QString
                ? doc.currentWorksheet()->writeString(r + 2, c + 1, value.toString())
                : doc.write(r + 2, c + 1, value);
            if (!written)
                return false;
        }
    }
    if (!table.header.isEmpty())
        doc.setColumnWidth(1, int(table.header.size()), 16.0);
    if (chart && !table.rows.isEmpty() && table.header.size() > 1) {
        const int columns = int(table.header.size()), rows = int(table.rows.size());
        QXlsx::Chart *graph = doc.insertChart(1, columns + 1, QSize(720, 360));
        if (!graph)
            return false;
        graph->setChartType(QXlsx::Chart::CT_LineChart);
        graph->setChartLegend(QXlsx::Chart::Right);
        for (int c = 2; c <= columns; ++c) {
            if (cancelled(cancel))
                return false;
            graph->addSeries(QXlsx::CellRange(1, c, rows + 1, c), nullptr, true);
        }
    }
    if (cancelled(cancel) || !file.open(QIODevice::WriteOnly))
        return false;
    WorkbookOutput output(file, cancel);
    return doc.saveAs(&output) && output.ok() && !cancelled(cancel) && file.commit();
}

} // namespace TableExport
