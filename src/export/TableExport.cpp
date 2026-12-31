#include "TableExport.h"

#include "xlsxcellrange.h"
#include "xlsxchart.h"
#include "xlsxdocument.h"
#include "xlsxrichstring.h"
#include "xlsxworksheet.h"

#include <QHash>
#include <QLocale>
#include <QSaveFile>

#include <cmath>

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
        const double value = v.toDouble();
        // Key timings and speeds are already rounded to at most three decimals.
        // Only use the fast path when it represents this exact double.
        if (point.size() == 1 && std::abs(value) < 1e8) {
            const qint64 n = qRound64(value * 1000);
            if (double(n) / 1000 == value) {
                char16_t digits[16];
                char16_t *const end = std::end(digits);
                char16_t *p = end;
                qint64 x = std::abs(n);
                if (x % 1000) {
                    if (x % 10)
                        *--p = char16_t(u'0' + x % 10);
                    if (x % 100)
                        *--p = char16_t(u'0' + x / 10 % 10);
                    *--p = char16_t(u'0' + x / 100 % 10);
                    *--p = point[0].unicode();
                }
                x /= 1000;
                do {
                    *--p = char16_t(u'0' + x % 10);
                    x /= 10;
                } while (x);
                if (n < 0)
                    *--p = u'-';
                return QString::fromUtf16(p, end - p);
            }
        }
        QString s = QString::number(value, 'f', 6);
        if (s.contains(QLatin1Char('.'))) {
            while (s.endsWith(QLatin1Char('0')))
                s.chop(1);
            if (s.endsWith(QLatin1Char('.')))
                s.chop(1);
        }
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
    constexpr int batch = 32 * 1024;
    line.reserve(batch);
    auto writeRow = [&](const auto &row) {
        if (cancelled(cancel))
            return false;
        for (qsizetype i = 0; i < row.size(); ++i) {
            if (i > 0)
                line += separator;
            line += csvCell(row[i], point, separator);
        }
        line += QLatin1String("\r\n");
        if (line.size() < batch)
            return true;
        const bool ok = append(line.toUtf8());
        line.resize(0);
        return ok;
    };
    if (!writeRow(table.header))
        return false;
    for (const QVariantList &row : table.rows)
        if (!writeRow(row))
            return false;
    return line.isEmpty() || append(line.toUtf8());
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
    QXlsx::Worksheet *sheet = doc.currentWorksheet();
    // Key names recur throughout a recording. Share QXlsx's formatted text across these cells.
    QHash<QString, QXlsx::RichString> names;
    QXlsx::Format bold;
    bold.setFontBold(true);
    for (int c = 0; c < table.header.size(); ++c)
        if (!sheet->writeString(1, c + 1, QXlsx::RichString(table.header[c]), bold))
            return false;
    for (int r = 0; r < table.rows.size(); ++r) {
        if (cancelled(cancel))
            return false;
        const QVariantList &row = table.rows[r];
        for (int c = 0; c < row.size(); ++c) {
            const QVariant &value = row[c];
            if (!value.isValid())
                continue;
            if (value.typeId() == QMetaType::QString) {
                const QString text = value.toString();
                if (chart && c == 0) {
                    auto it = names.constFind(text);
                    if (it == names.cend())
                        it = names.insert(text, QXlsx::RichString(text));
                    if (!sheet->writeString(r + 2, c + 1, *it))
                        return false;
                } else if (!sheet->writeString(r + 2, c + 1, QXlsx::RichString(text))) {
                    return false;
                }
            } else if (!sheet->writeNumeric(r + 2, c + 1, value.toDouble())) {
                return false;
            }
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
