#include "TsfFile.h"

#include "Cp1251.h"
#include "Keyboard.h"
#include "TsfSignature.h"
#include "Z85.h"

#include <QCryptographicHash>
#include <QFile>
#include <QMap>
#include <QSaveFile>
#include <QStringTokenizer>

#include <algorithm>
#include <array>
#include <limits>
#include <new>
#include <optional>

namespace {

constexpr qsizetype kFileBufferSize = 64 * 1024;
constexpr qsizetype kWebcamLine = 65535; // characters of Z85 per line (a multiple of 5)

// TStringList accepts CR, LF and CRLF. Empty lines have no effect on the parser.
template <typename Visit>
bool readFileLines(QFile &f, Visit visit)
{
    std::array<char, kFileBufferSize> block;
    QByteArray partial;
    for (;;) {
        const qint64 size = f.read(block.data(), qsizetype(block.size()));
        if (size < 0 || f.error() != QFileDevice::NoError)
            return false;
        if (size == 0)
            break;
        const char *start = block.data();
        const char *const limit = start + size;
        while (start < limit) {
            const char *end = std::find_if(start, limit, [](char c) { return c == '\r' || c == '\n'; });
            if (end == limit) {
                partial.append(start, end - start);
                break;
            }
            if (partial.isEmpty()) {
                if (start != end && !visit(QByteArrayView(start, end - start)))
                    return true;
            } else {
                partial.append(start, end - start);
                if (!visit(QByteArrayView(partial)))
                    return true;
                partial.resize(0);
            }
            start = end + 1;
        }
    }
    if (!partial.isEmpty())
        visit(QByteArrayView(partial));
    return true;
}

// The header keys, read in one pass over the lines.
enum Key {
    TsfVersion, Autor, Comment, Date, FingerZonesName, Finger0, AttachedVideo = Finger0 + 8, VideoTimeShift, Signature, Platform,
    KeyCount
};

const std::array<QString, KeyCount> &keyNames()
{
    static const std::array<QString, KeyCount> names = [] {
        std::array<QString, KeyCount> n;
        n[TsfVersion] = QStringLiteral("tsfVersion");
        n[Autor] = QStringLiteral("autor");
        n[Comment] = QStringLiteral("comment");
        n[Date] = QStringLiteral("date");
        n[FingerZonesName] = QStringLiteral("FingerZonesName");
        for (int i = 0; i < 8; ++i)
            n[Finger0 + i] = QStringLiteral("Finger%1").arg(i);
        n[AttachedVideo] = QStringLiteral("AttachedVideo");
        n[VideoTimeShift] = QStringLiteral("VideoTimeShift");
        n[Signature] = QStringLiteral("signature");
        n[Platform] = QStringLiteral("Platform");
        return n;
    }();
    return names;
}

// TStrings::Values[name]: the first "name=value" line, name compared case-insensitively.
struct Header
{
    void readLine(QStringView l)
    {
        const std::array<QString, KeyCount> &names = keyNames();
        const qsizetype eq = l.indexOf(u'=');
        if (eq <= 0)
            return;
        for (int k = 0; k < KeyCount; ++k)
            if (!found[k] && eq == names[k].size() && l.left(eq).compare(names[k], Qt::CaseInsensitive) == 0) {
                found[k] = true;
                values[k] = l.mid(eq + 1).toString();
                return;
            }
    }

    std::array<QString, KeyCount> values;
    std::array<bool, KeyCount> found{};
};

constexpr auto kVersionKey = QByteArrayView("tsfVersion=");

// A hex digit as sscanf and QString::toUInt see it: QChar::isDigit() takes other scripts' digits too,
// which toUInt does not convert (they count as 0). -1: not a digit.
int hexDigit(QChar c)
{
    const char16_t u = c.unicode();
    if (u >= u'0' && u <= u'9')
        return u - u'0';
    if (u >= u'a' && u <= u'f')
        return u - u'a' + 10;
    if (u >= u'A' && u <= u'F')
        return u - u'A' + 10;
    if (c.isDigit())
        return int(QStringView(&c, 1).toUInt(nullptr, 16));
    return -1;
}

// sscanf(line, "%x %s", &a, buf) == 2
bool scanHexAndWord(QStringView l, quint32 &a, QStringView &word)
{
    qsizetype i = 0;
    const qsizetype n = l.size();
    while (i < n && l[i].isSpace()) ++i;
    if (i + 1 < n && l[i] == u'0' && (l[i + 1] == u'x' || l[i + 1] == u'X') && i + 2 < n && hexDigit(l[i + 2]) >= 0)
        i += 2;
    const qsizetype s = i;
    quint32 v = 0;
    for (int d; i < n && (d = hexDigit(l[i])) >= 0; ++i)
        v = v * 16 + quint32(d);
    if (i == s)
        return false;
    while (i < n && l[i].isSpace()) ++i;
    const qsizetype w = i;
    while (i < n && !l[i].isSpace()) ++i;
    if (i == w)
        return false;
    a = v;
    word = l.mid(w, i - w);
    return true;
}

// sscanf(line, "%d %d", &a, &b) == 2
bool scanTwoInts(QStringView l, qint64 &a, qint64 &b)
{
    qsizetype i = 0;
    const qsizetype n = l.size();
    auto readInt = [&](qint64 &out) {
        while (i < n && l[i].isSpace()) ++i;
        const qsizetype s = i;
        if (i < n && (l[i] == u'-' || l[i] == u'+')) ++i;
        const qsizetype d = i;
        while (i < n && l[i].isDigit()) ++i;
        if (i == d)
            return false;
        out = l.mid(s, i - s).toLongLong();
        return true;
    };
    return readInt(a) && readInt(b);
}

// TryStrToInt64("0x" + word)
bool parseHex64(QStringView word, quint64 &out)
{
    if (word.isEmpty() || word.size() > 16)
        return false;
    quint64 v = 0;
    bool ascii = true;
    for (QChar c : word) {
        const char16_t u = c.unicode();
        int d;
        if (u >= u'0' && u <= u'9')
            d = u - u'0';
        else if (u >= u'a' && u <= u'f')
            d = u - u'a' + 10;
        else if (u >= u'A' && u <= u'F')
            d = u - u'A' + 10;
        else if (c.isDigit())
            d = 0, ascii = false;
        else
            return false;
        v = v * 16 + quint64(d);
    }
    if (ascii) {
        out = v;
        return true;
    }
    bool ok = false; // digits of other scripts: as toULongLong takes them
    out = word.toULongLong(&ok, 16);
    return ok;
}

// The parts of a stamp's chunk not in the document (re/stamps.md, "Скрытые части"): "R<k>[:<z85>]", "U<k>", "H<z85>",
// "L<count>:<duration>:<hex>", "C<count>:<duration>:<z85>", "V<k>", "W<hex>".
std::optional<StampPart> parsePart(QStringView word)
{
    if (word.size() < 2)
        return std::nullopt;
    const QStringView rest = word.mid(1);
    StampPart p;
    bool ok = true;
    switch (word[0].unicode()) {
    case u'R': {
        const qsizetype colon = rest.indexOf(u':');
        p.kind = StampPart::Records;
        p.count = rest.left(colon).toInt(&ok);
        if (ok && colon >= 0) {
            const QStringView data = rest.sliced(colon + 1);
            if (data.size() != qint64(p.count) * 20)
                return std::nullopt;
            p.data = Z85::decode(data, &ok);
        }
        break;
    }
    case u'U': p.kind = StampPart::Unstamped; p.count = rest.toInt(&ok); break;
    case u'V': p.kind = StampPart::Packets; p.count = rest.toInt(&ok); break;
    case u'H': p.kind = StampPart::Hidden; p.data = Z85::decode(rest, &ok); break;
    case u'W': p.kind = StampPart::HiddenPacket; p.data = QByteArray::fromHex(rest.toLatin1()); ok = p.data.size() == 32; break;
    case u'L':
    case u'C': {
        // The first two colons only: Z85 has colons of its own.
        const qsizetype c1 = rest.indexOf(u':'), c2 = c1 < 0 ? -1 : rest.indexOf(u':', c1 + 1);
        bool okCount = false, okDuration = false;
        if (c2 < 0)
            return std::nullopt;
        const bool leaf = word[0] == u'L';
        p.kind = leaf ? StampPart::Leaf : StampPart::Commitments;
        p.count = rest.left(c1).toInt(&okCount);
        p.durationUs = rest.sliced(c1 + 1, c2 - c1 - 1).toULongLong(&okDuration);
        const QStringView data = rest.sliced(c2 + 1);
        if (!okCount || !okDuration || p.count < 0 || (!leaf && data.size() != qint64(p.count) * 40))
            return std::nullopt;
        p.data = leaf ? QByteArray::fromHex(data.toLatin1()) : Z85::decode(data, &ok);
        ok = ok && (!leaf || p.data.size() == 32);
        break;
    }
    default:
        return std::nullopt;
    }
    if (!ok || p.count < 0)
        return std::nullopt;
    return p;
}

QString partText(const StampPart &p)
{
    switch (p.kind) {
    case StampPart::Records:
        return QStringLiteral("R%1").arg(p.count) + (p.data.isEmpty() ? QString() : u':' + Z85::encode(p.data));
    case StampPart::Unstamped: return QStringLiteral("U%1").arg(p.count);
    case StampPart::Packets: return QStringLiteral("V%1").arg(p.count);
    case StampPart::Hidden: return QLatin1Char('H') + Z85::encode(p.data);
    case StampPart::HiddenPacket: return QLatin1Char('W') + QString::fromLatin1(p.data.toHex());
    case StampPart::Leaf:
        return QStringLiteral("L%1:%2:").arg(p.count).arg(p.durationUs) + QString::fromLatin1(p.data.toHex());
    case StampPart::Commitments:
        return QStringLiteral("C%1:%2:").arg(p.count).arg(p.durationUs) + Z85::encode(p.data);
    }
    return {};
}

// The time stamps (re/stamps.md): "Stamp<i>=<end> <delay ms> <flags> <token, base64>[ <media end> <key, z85, or ->]",
// "StampHidden<i>=<stamp> <previous imprint, hex, or -> <parts>" and "StampCert<i>=<certificate, base64>", in the
// order of i. Flags: 1 - voided, then the version of the chain - 1 (1.1.0 wrote 0 or 1: v1); from v2 on the media end
// follows, from v3 the key.
void readStamps(const QList<QStringView> &lines, TsfDocument &doc)
{
    QMap<int, Stamp> stamps;
    QMap<int, QByteArray> certs;
    QMap<int, QStringView> hidden;
    QMap<int, QByteArray> cosigns;
    static const QString stampKey = QStringLiteral("Stamp"), certKey = QStringLiteral("StampCert"),
                         hiddenKey = QStringLiteral("StampHidden"), cosignKey = QStringLiteral("StampCosign");
    for (QStringView l : lines) {
        if (!l.startsWith(stampKey))
            continue;
        const qsizetype eq = l.indexOf(u'=');
        if (eq < 0)
            continue;
        if (l.startsWith(hiddenKey)) {
            bool ok = false;
            const int index = l.mid(hiddenKey.size(), eq - hiddenKey.size()).toInt(&ok);
            if (ok)
                hidden.insert(index, l.mid(eq + 1));
            continue;
        }
        if (l.startsWith(cosignKey)) { // named by the i of its Stamp<i> line; 1.2.3 and before skip it
            bool ok = false;
            const int index = l.mid(cosignKey.size(), eq - cosignKey.size()).toInt(&ok);
            const QByteArray token = QByteArray::fromBase64(l.mid(eq + 1).trimmed().toLatin1());
            if (ok && !token.isEmpty())
                cosigns.insert(index, token);
            continue;
        }
        const bool cert = l.startsWith(certKey);
        bool ok = false;
        const int index = l.mid(cert ? certKey.size() : stampKey.size(), eq - (cert ? certKey.size() : stampKey.size())).toInt(&ok);
        if (!ok)
            continue;
        const QStringView value = l.mid(eq + 1);
        if (cert) {
            certs.insert(index, QByteArray::fromBase64(value.toLatin1()));
            continue;
        }
        const QList<QStringView> parts = value.split(u' ', Qt::SkipEmptyParts);
        if (parts.size() < 4 || parts.size() > 6)
            continue;
        Stamp s;
        bool okEnd = false, okDelay = false, okFlags = false, okMedia = true;
        s.end = parts[0].toInt(&okEnd);
        s.delayMs = parts[1].toUInt(&okDelay);
        const int flags = parts[2].toInt(&okFlags);
        s.voided = flags & 1;
        s.version = (flags >> 1) + 1;
        s.token = QByteArray::fromBase64(parts[3].toLatin1());
        if (s.version >= 2)
            s.mediaEnd = parts.size() >= 5 ? parts[4].toInt(&okMedia) : -1;
        if (s.version >= 3 && parts.size() == 6 && parts[5] != u"-")
            s.key = Z85::decode(parts[5], &okMedia);
        if (okEnd && okDelay && okFlags && okMedia && s.end >= 0 && s.mediaEnd >= 0 && !s.token.isEmpty())
            stamps.insert(index, s);
    }
    // The hidden parts of the stamps they name (the i of their Stamp<i> line).
    for (QStringView h : hidden) {
        const QList<QStringView> words = h.split(u' ', Qt::SkipEmptyParts);
        bool ok = false;
        const int which = words.size() >= 2 ? words[0].toInt(&ok) : 0;
        if (!ok || !stamps.contains(which))
            continue;
        Stamp &s = stamps[which];
        if (words[1] != u"-")
            s.previous = QByteArray::fromHex(words[1].toLatin1());
        for (qsizetype i = 2; i < words.size(); ++i)
            if (const std::optional<StampPart> p = parsePart(words[i]))
                s.parts.append(*p);
            else
                s.parts.append({StampPart::Leaf, -1, 0, {}}); // unreadable: the stamp will not check
    }
    for (auto it = cosigns.cbegin(); it != cosigns.cend(); ++it)
        if (stamps.contains(it.key()))
            stamps[it.key()].cosign = it.value();
    doc.stamps = stamps.values();
    doc.stampCertificates = certs.values();
}

// The webcam recording (re/webcam.md): "Webcam=1 <bytes> <SHA-256>" and "WebcamData<i>=<Z85>", in the order of i.
void readWebcam(const QList<QStringView> &lines, TsfDocument &doc)
{
    static const QString key = QStringLiteral("Webcam"), dataKey = QStringLiteral("WebcamData");
    QMap<int, QStringView> chunks;
    QStringView head;
    for (QStringView l : lines) {
        if (!l.startsWith(key))
            continue;
        const qsizetype eq = l.indexOf(u'=');
        if (eq < 0)
            continue;
        if (eq == key.size()) {
            head = l.mid(eq + 1);
        } else if (l.startsWith(dataKey)) {
            bool ok = false;
            const int index = l.mid(dataKey.size(), eq - dataKey.size()).toInt(&ok);
            if (ok)
                chunks.insert(index, l.mid(eq + 1));
        }
    }
    if (head.isEmpty())
        return;
    doc.webcamDamaged = true;
    std::array<QStringView, 3> parts;
    size_t fields = 0;
    for (QStringView part : qTokenize(head, u' ', Qt::SkipEmptyParts)) {
        if (fields == parts.size())
            return;
        parts[fields++] = part;
    }
    bool okSize = false;
    const qint64 size = fields == parts.size() && parts[0] == u"1" ? parts[1].toLongLong(&okSize) : -1;
    if (!okSize || size < 0 || size > std::numeric_limits<qsizetype>::max() || parts[2].size() != 64)
        return;
    QByteArray bytes;
    auto decode = [&](QStringView text) {
        bool ok = false;
        const QByteArray decoded = Z85::decode(text, &ok);
        if (ok)
            bytes.append(decoded.constData(), std::min(qsizetype(size) - bytes.size(), decoded.size()));
        return ok;
    };
    QString partial;
    for (QStringView text : chunks) {
        // Legacy readers concatenate the lines, so a group can straddle two chunks.
        if (!partial.isEmpty()) {
            const qsizetype n = std::min(text.size(), 5 - partial.size());
            partial += text.first(n);
            if (partial.size() < 5)
                continue;
            if (!decode(partial))
                return;
            partial.resize(0);
            text = text.sliced(n);
        }
        const qsizetype full = text.size() / 5 * 5;
        for (qsizetype i = 0; i < full;) {
            const qsizetype n = std::min(full - i, kWebcamLine);
            if (!decode(text.sliced(i, n)))
                return;
            i += n;
        }
        partial = text.sliced(full).toString();
    }
    if (!partial.isEmpty() || bytes.size() != size)
        return;
    if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() != parts[2].toLatin1())
        return;
    doc.webcam = bytes;
    doc.webcamDamaged = false;
}

bool readRecord(QStringView l, int version, KeyRecord &r)
{
    if (version == 0) {
        qint64 t, key;
        if (!scanTwoInts(l, t, key))
            return false;
        const quint32 k = quint32(key);
        r.dtUs = quint32(t);
        r.ch = Cp1251::toUnicode(k & 0xFF);
        r.flags = (k & 0xFFFFFF00u) | Keyboard::vkToScan((k >> 16) & 0xFF);
    } else {
        quint32 t;
        QStringView word;
        quint64 packed;
        if (!scanHexAndWord(l, t, word) || !parseHex64(word, packed))
            return false;
        r.dtUs = t;
        r.flags = quint32(packed);
        r.ch = char16_t(packed >> 32);
    }
    const qsizetype semi = l.indexOf(u';');
    if (semi >= 0)
        r.comment = l.mid(semi + 1).toString();
    return true;
}

class TsfReader
{
public:
    explicit TsfReader(int version) { m_doc.version = version; }

    // The usual data line is exactly eight hex digits, a space and twelve hex digits.
    // Leave comments, metadata and all other layouts to the general parser.
    bool readFixedRecord(QByteArrayView bytes)
    {
        if (m_doc.version != 1 || bytes.size() != 21 || bytes[8] != ' ')
            return false;
        static constexpr auto digits = [] {
            std::array<quint8, 256> values{};
            values.fill(0xff);
            for (int i = 0; i < 10; ++i)
                values['0' + i] = quint8(i);
            for (int i = 0; i < 6; ++i)
                values['A' + i] = values['a' + i] = quint8(10 + i);
            return values;
        }();
        auto parse = [](QByteArrayView hex, auto &value) {
            for (char c : hex) {
                const quint8 d = digits[quint8(c)];
                if (d == 0xff)
                    return false;
                value = (value << 4) | d;
            }
            return true;
        };
        KeyRecord record;
        quint64 packed = 0;
        if (!parse(bytes.first(8), record.dtUs) || !parse(bytes.last(12), packed))
            return false;
        record.flags = quint32(packed);
        record.ch = char16_t(packed >> 32);
        m_doc.records.append(std::move(record));
        return true;
    }

    void readLine(const QString &line)
    {
        const QStringView l(line);
        m_header.readLine(l);
        KeyRecord r;
        if (readRecord(l, m_doc.version, r))
            m_doc.records.append(std::move(r));
        if (l.startsWith(u"Stamp") || l.startsWith(u"Webcam"))
            m_extensions.append(line);
    }

    int headerVersion() const { return m_header.values[TsfVersion].toInt(); }

    TsfDocument finish(Tsf::ReadError *err)
    {
        if (err)
            *err = m_doc.version > Tsf::kCurrentVersion ? Tsf::ReadError::NewerVersion : Tsf::ReadError::None;
        const auto &header = m_header.values;
        m_doc.author = header[Autor];
        m_doc.comment = header[Comment];
        m_doc.date = header[Date];
        m_doc.fingerZonesName = header[FingerZonesName];
        if (!m_doc.fingerZonesName.isEmpty())
            for (int i = 0; i < 8; ++i)
                m_doc.fingers.append(header[Finger0 + i]);
        m_doc.platform = keyPlatformFromName(header[Platform]);
        m_doc.attachedVideo = header[AttachedVideo];
        if (!m_doc.attachedVideo.isEmpty())
            m_doc.videoTimeShiftMs = header[VideoTimeShift].toInt();

        const QList<QStringView> extensions(m_extensions.cbegin(), m_extensions.cend());
        readStamps(extensions, m_doc);
        readWebcam(extensions, m_doc);

        const QString &sig = header[Signature];
        m_doc.signed_ = !sig.isEmpty();
        m_doc.signatureValid = m_doc.signed_ && sig == TsfSignature::compute(m_doc);
        return std::move(m_doc);
    }

private:
    TsfDocument m_doc;
    Header m_header;
    QStringList m_extensions;
};

void decodeFileLine(QByteArrayView bytes, QString &line)
{
    line.resize(bytes.size());
    QChar *out = line.data();
    for (char c : bytes)
        *out++ = QChar(Cp1251::toUnicode(quint8(c)));
}

} // namespace

namespace Tsf {

QString dataLine(const KeyRecord &r)
{
    // "%08X %012X": dt, then the character over the flags.
    static constexpr char16_t kHex[] = u"0123456789ABCDEF";
    const quint64 packed = (quint64(r.ch) << 32) | (r.flags & ~quint32(KeyRecord::Transient));
    QString line(21, Qt::Uninitialized);
    char16_t *p = reinterpret_cast<char16_t *>(line.data());
    for (int i = 0; i < 8; ++i)
        p[i] = kHex[(r.dtUs >> (28 - 4 * i)) & 0xF];
    p[8] = u' ';
    for (int i = 0; i < 12; ++i)
        p[9 + i] = kHex[(packed >> (44 - 4 * i)) & 0xF];
    if (!r.comment.isEmpty()) {
        line += QStringLiteral("\t;") + r.comment;
        // A comment is the rest of its line (the title of a window may break lines): the file keeps it on one.
        for (qsizetype i = 21; i < line.size(); ++i)
            if (line[i] == u'\r' || line[i] == u'\n')
                line[i] = u' ';
    }
    return line;
}

TsfDocument parse(const QStringList &lines, ReadError *err)
{
    int version = 0;
    for (QStringView line : lines)
        if (line.startsWith(u"tsfVersion=", Qt::CaseInsensitive)) {
            version = line.sliced(kVersionKey.size()).toInt();
            break;
        }
    TsfReader reader(version);
    for (const QString &line : lines)
        reader.readLine(line);
    return reader.finish(err);
}

namespace {

template <typename Append>
bool writeLines(const TsfDocument &doc, bool sign, Append append)
{
    for (const KeyRecord &r : doc.records)
        if (!append(dataLine(r)))
            return false;
    if (!append(QStringLiteral("tsfVersion=%1").arg(kCurrentVersion)))
        return false;
    if (!doc.author.isEmpty() && !append(QStringLiteral("autor=") + doc.author))
        return false;
    if (!doc.comment.isEmpty()) {
        QString c = doc.comment;
        c.remove(u'\r');
        c.remove(u'\n');
        if (!append(QStringLiteral("comment=") + c))
            return false;
    }
    if (!doc.date.isEmpty() && !append(QStringLiteral("date=") + doc.date))
        return false;
    if (sign && !append(QStringLiteral("signature=") + TsfSignature::compute(doc)))
        return false;
    if (!doc.fingerZonesName.isEmpty()) {
        if (!append(QStringLiteral("FingerZonesName=") + doc.fingerZonesName))
            return false;
        for (int i = 0; i < 8; ++i)
            if (!append(QStringLiteral("Finger%1=%2").arg(i).arg(doc.fingers.value(i))))
                return false;
    }
    if (!doc.attachedVideo.isEmpty()) {
        if (!append(QStringLiteral("AttachedVideo=") + doc.attachedVideo))
            return false;
        if (doc.videoTimeShiftMs != 0 && !append(QStringLiteral("VideoTimeShift=%1").arg(doc.videoTimeShiftMs)))
            return false;
    }
    // The port's own key (the original skips unknown lines of the header; not signed).
    if (doc.platform != KeyPlatform::Windows && !append(QStringLiteral("Platform=") + keyPlatformName(doc.platform)))
        return false;
    // The time stamps (the port's own, re/stamps.md).
    for (int i = 0; i < doc.stamps.size(); ++i) {
        const Stamp &s = doc.stamps[i];
        const int flags = (s.voided ? 1 : 0) | (std::max(1, s.version) - 1) << 1;
        QString line = QStringLiteral("Stamp%1=%2 %3 %4 ").arg(i + 1).arg(s.end).arg(s.delayMs).arg(flags)
                       + QString::fromLatin1(s.token.toBase64());
        if (s.version >= 2)
            line += QStringLiteral(" %1").arg(s.mediaEnd);
        if (s.version >= 3)
            line += u' ' + (s.key.isEmpty() ? QStringLiteral("-") : Z85::encode(s.key));
        if (!append(std::move(line)))
            return false;
    }
    for (int i = 0, n = 0; i < doc.stamps.size(); ++i) {
        const Stamp &s = doc.stamps[i];
        if (s.parts.isEmpty() && s.previous.isEmpty())
            continue;
        QString line = QStringLiteral("StampHidden%1=%2 ").arg(++n).arg(i + 1)
                       + (s.previous.isEmpty() ? QStringLiteral("-") : QString::fromLatin1(s.previous.toHex()));
        for (const StampPart &p : s.parts)
            line += QLatin1Char(' ') + partText(p);
        if (!append(std::move(line)))
            return false;
    }
    for (int i = 0; i < doc.stamps.size(); ++i)
        if (!doc.stamps[i].cosign.isEmpty()
            && !append(QStringLiteral("StampCosign%1=").arg(i + 1) + QString::fromLatin1(doc.stamps[i].cosign.toBase64())))
            return false;
    for (int i = 0; i < doc.stampCertificates.size(); ++i)
        if (!append(QStringLiteral("StampCert%1=").arg(i + 1) + QString::fromLatin1(doc.stampCertificates[i].toBase64())))
            return false;
    // The webcam (the port's own, re/webcam.md). The key must not start with a hexadecimal digit: the original
    // reads every line with sscanf("%x %s") into a buffer on its stack.
    if (!doc.webcam.isEmpty()) {
        if (!append(QStringLiteral("Webcam=1 %1 ").arg(doc.webcam.size())
                    + QString::fromLatin1(QCryptographicHash::hash(doc.webcam, QCryptographicHash::Sha256).toHex())))
            return false;
        // All full lines end on a Z85 group boundary, so only the last one can add padding.
        constexpr qsizetype bytesPerLine = kWebcamLine / 5 * 4;
        QByteArrayView bytes(doc.webcam);
        for (qsizetype n = 1; !bytes.isEmpty(); ++n) {
            const qsizetype size = std::min(bytes.size(), bytesPerLine);
            if (!append(QStringLiteral("WebcamData%1=").arg(n) + Z85::encode(bytes.first(size))))
                return false;
            bytes = bytes.sliced(size);
        }
    }
    return true;
}

} // namespace

QStringList serialize(const TsfDocument &doc, bool sign)
{
    QStringList lines;
    lines.reserve(doc.records.size() + 16);
    writeLines(doc, sign, [&](QString line) {
        lines.append(std::move(line));
        return true;
    });
    return lines;
}

ReadError read(const QString &path, TsfDocument &doc)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return ReadError::CannotOpen;
    try {
        ReadError err;
        QString line;
        if (f.isSequential()) {
            // A stream cannot be rewound when its version follows the records.
            QStringList lines;
            if (!readFileLines(f, [&](QByteArrayView bytes) {
                    decodeFileLine(bytes, line);
                    lines.append(line);
                    return true;
                }))
                return ReadError::CannotOpen;
            doc = parse(lines, &err);
        } else {
            // The first version line determines how the records are read, and can follow all of them.
            int version = 0;
            if (!readFileLines(f, [&](QByteArrayView bytes) {
                    if (bytes.size() < kVersionKey.size() || (bytes[0] != 't' && bytes[0] != 'T')
                        || bytes.first(kVersionKey.size()).compare(kVersionKey, Qt::CaseInsensitive) != 0)
                        return true;
                    decodeFileLine(bytes.sliced(kVersionKey.size()), line);
                    version = line.toInt();
                    return false;
                }) || !f.seek(0))
                return ReadError::CannotOpen;

            TsfReader reader(version);
            if (!readFileLines(f, [&](QByteArrayView bytes) {
                    if (reader.readFixedRecord(bytes))
                        return true;
                    decodeFileLine(bytes, line);
                    reader.readLine(line);
                    return true;
                }) || reader.headerVersion() != version)
                return ReadError::CannotOpen;
            doc = reader.finish(&err);
        }
        return err;
    } catch (const std::bad_alloc &) {
        return ReadError::CannotOpen;
    }
}

bool write(const QString &path, const TsfDocument &doc, bool sign)
{
    // Into a file next to it that takes its place when all is written: a full disk or a failure halfway leaves the old
    // file as it was, and is told (QFile would say so of neither: its buffer is written out when closed).
    // A folder where no new file can be made (only the file itself may be written): into the file, as before.
    QSaveFile f(path);
    f.setDirectWriteFallback(true);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    std::array<char, kFileBufferSize + 2> bytes;
    qsizetype used = 0;
    auto flush = [&] {
        const bool ok = f.write(bytes.data(), used) == used;
        used = 0;
        return ok;
    };
    auto append = [&](QStringView line) {
        for (QChar c : line) {
            if (used == kFileBufferSize && !flush())
                return false;
            bytes[size_t(used++)] = Cp1251::fromUnicode(c.unicode());
        }
        bytes[size_t(used++)] = '\r';
        bytes[size_t(used++)] = '\n';
        return used < kFileBufferSize || flush();
    };
    return writeLines(doc, sign, append) && flush() && f.commit();
}

} // namespace Tsf
