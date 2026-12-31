#include "Journal.h"

#include "Cp1251.h"

#include <QDir>
#include <QtEndian>

#include <array>
#include <cstring>
#include <new>

namespace {

constexpr quint32 kDtMask = 0x554973;
constexpr qsizetype kFixedSize = 13; // dt, flags, character, comment length

// Appends whole records and returns the number of bytes consumed.
qsizetype decodeRecords(QByteArrayView bytes, KeyRecords &recs)
{
    qsizetype pos = 0;
    while (bytes.size() - pos >= kFixedSize) {
        const auto *p = reinterpret_cast<const uchar *>(bytes.data() + pos);
        const int n = p[12];
        if (bytes.size() - pos < kFixedSize + n)
            break;
        KeyRecord r;
        r.dtUs = qFromLittleEndian<quint32>(p) ^ kDtMask;
        r.flags = qFromLittleEndian<quint32>(p + 4);
        r.ch = char16_t(qFromLittleEndian<quint32>(p + 8));
        if (n != 0)
            r.comment = Cp1251::decode(QByteArray::fromRawData(bytes.data() + pos + kFixedSize, n));
        recs.append(std::move(r));
        pos += kFixedSize + n;
    }
    return pos;
}

} // namespace

namespace Journal {

QString fileName(const QDate &date)
{
    return QStringLiteral("%1_%2.tsj").arg(date.year()).arg(date.month());
}

bool isJournal(const QString &path)
{
    return path.endsWith(QLatin1String(".tsj"), Qt::CaseInsensitive);
}

QByteArray encode(const KeyRecord &r)
{
    const QByteArray comment = Cp1251::encode(r.comment).left(255);
    QByteArray out(kFixedSize, Qt::Uninitialized);
    uchar *p = reinterpret_cast<uchar *>(out.data());
    qToLittleEndian<quint32>(r.dtUs ^ kDtMask, p);
    qToLittleEndian<quint32>(r.flags, p + 4);
    qToLittleEndian<quint32>(r.ch, p + 8);
    p[12] = uchar(comment.size());
    return out + comment;
}

KeyRecords decode(const QByteArray &bytes)
{
    KeyRecords recs;
    decodeRecords(bytes, recs);
    return recs;
}

bool read(const QString &path, KeyRecords &recs)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    try {
        KeyRecords loaded;
        std::array<char, 64 * 1024> bytes;
        qsizetype tail = 0;
        for (;;) {
            const qint64 n = f.read(bytes.data() + tail, qsizetype(bytes.size()) - tail);
            if (n < 0 || f.error() != QFileDevice::NoError)
                return false;
            if (n == 0)
                break;
            const qsizetype size = tail + qsizetype(n);
            const qsizetype used = decodeRecords(QByteArrayView(bytes.data(), size), loaded);
            tail = size - used;
            if (tail > 0)
                std::memmove(bytes.data(), bytes.data() + used, size_t(tail));
        }
        recs = std::move(loaded);
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

} // namespace Journal

QString JournalWriter::path(const QDate &date) const
{
    return QDir(m_dir).filePath(Journal::fileName(date));
}

bool JournalWriter::append(const KeyRecord &r, const QDate &date)
{
    const QString file = path(date);
    if (m_file.fileName() != file || !m_file.isOpen()) {
        m_file.close();
        m_file.setFileName(file);
        if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append))
            return false;
    }
    const QByteArray bytes = Journal::encode(r);
    return m_file.write(bytes) == bytes.size() && m_file.flush();
}
