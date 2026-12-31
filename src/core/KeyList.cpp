#include "KeyList.h"

#include "Ext80.h"
#include "KeyName.h"
#include "NumberFormat.h"

#include <algorithm>

namespace KeyList {

float scrollForPosition(const TextModel &m, int selStart)
{
    if (m.klav.isEmpty())
        return 0.0f;
    const int k = m.klavAt(selStart);
    // The original checks size < k only, and reads one record past the end for k == size.
    const qint64 t = k < m.klav.size() ? m.klav[k].tDraw : m.klav.last().tDraw;
    return float(kExtMilli * (t - 100));
}

template<class Row, class Format>
static QVector<Row> collect(const QVector<KlavRecord> &klav, double fromUs, double toUs, int limit,
                            KeyPlatform keyNames, Format format)
{
    QVector<Row> out;
    if (limit < 0 && fromUs < 0 && toUs == std::numeric_limits<double>::infinity())
        out.reserve(klav.size() / 2);
    int pressRow[256];
    qint64 pressT[256] = {};
    std::fill(std::begin(pressRow), std::end(pressRow), -1);
    qint64 prev = 0;
    // Drawing times do not decrease: the window starts at the first record not before fromUs.
    const auto first = std::lower_bound(klav.begin(), klav.end(), fromUs,
                                        [](const KlavRecord &r, double v) { return double(r.tDraw) < v; });
    for (auto it = first; it != klav.end(); ++it) {
        const KlavRecord &r = *it;
        const double t = double(r.tDraw);
        if (t > toUs)
            break;
        const quint8 scan = r.flags & KeyRecord::ScanMask; // indexed by scan code, not VK
        if (!r.down) {
            if (pressRow[scan] >= 0) {
                out[pressRow[scan]].duration = format(double(kExtMilli * (r.t - pressT[scan])));
                pressRow[scan] = -1;
            }
            continue;
        }
        pressRow[scan] = out.size();
        pressT[scan] = r.t;
        Row row;
        const float pause = float(kExtMilli * (r.t - prev));
        if (!out.isEmpty() && pause <= 59000.0f)
            row.pause = format(double(pause));
        row.key = keyDisplayName(r.flags, r.ch, keyNames);
        if (row.key == QLatin1String("\r"))
            row.key = QStringLiteral("[Enter]");
        out.append(std::move(row));
        if (limit >= 0 && out.size() >= limit)
            break;
        prev = r.t;
    }
    return out;
}

QVector<KeyListRow> rows(const QVector<KlavRecord> &klav, const QLocale &loc, double fromUs, double toUs, int limit,
                         int digits, KeyPlatform keyNames)
{
    const QString point = loc.decimalPoint();
    return collect<KeyListRow>(klav, fromUs, toUs, limit, keyNames,
                               [&](double ms) { return formatFixed(ms, digits, point); });
}

QVector<Press> presses(const QVector<KlavRecord> &klav, KeyPlatform keyNames)
{
    constexpr double all = std::numeric_limits<double>::infinity();
    return collect<Press>(klav, -all, all, -1, keyNames, [](double ms) { return ms; });
}

} // namespace KeyList
