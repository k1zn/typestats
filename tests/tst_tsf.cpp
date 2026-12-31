#include "core/Cp1251.h"
#include "core/TsfFile.h"
#include "core/Z85.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/resource.h>
#endif

class TstTsf : public QObject
{
    Q_OBJECT
private slots:
    void dataLineFormat()
    {
        KeyRecord r;
        r.dtUs = 0x1A2B3;
        r.flags = 0x0D410000 | 0x1E | KeyRecord::Transient; // vk 'A', scan 0x1E
        r.ch = u'ф';
        QCOMPARE(Tsf::dataLine(r), QStringLiteral("0001A2B3 04440D41001E"));
        r.comment = QStringLiteral("метка");
        QCOMPARE(Tsf::dataLine(r), QStringLiteral("0001A2B3 04440D41001E\t;метка"));
        // A comment that breaks lines (a window's title) stays on its line: its rest is not read as a record.
        r.comment = QStringLiteral("окно\r\n00000001 000000410000");
        QCOMPARE(Tsf::dataLine(r), QStringLiteral("0001A2B3 04440D41001E\t;окно  00000001 000000410000"));
    }

    void writeFailsWhole()
    {
        // A file that cannot be written is told, and the one there is stays as it was.
        TsfDocument d;
        KeyRecord r;
        r.dtUs = 5;
        r.flags = 0x41 << 16 | 0x1E;
        d.records.append(r);
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("w.tsf"));
        QVERIFY(Tsf::write(path, d, false));
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray before = f.readAll();
        f.close();
        // Not even opened.
        QVERIFY(!Tsf::write(dir.filePath(QStringLiteral("no/such/dir/w.tsf")), d, false));
        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("taken.tsf"))); // a directory in its place
        QVERIFY(!Tsf::write(dir.filePath(QStringLiteral("taken.tsf")), d, false));
#ifdef Q_OS_UNIX
        // Failing halfway (a full disk): the limit of a file's size makes the writes past it fail (EFBIG). Writing
        // the file in place would have cut it down.
        TsfDocument big = d;
        for (int i = 0; i < 2000; ++i)
            big.records.append(r);
        rlimit old{};
        QVERIFY(getrlimit(RLIMIT_FSIZE, &old) == 0);
        rlimit small = old;
        small.rlim_cur = 4096;
        const auto oldHandler = std::signal(SIGXFSZ, SIG_IGN); // or the process is killed
        QVERIFY(setrlimit(RLIMIT_FSIZE, &small) == 0);
        const bool written = Tsf::write(path, big, false);
        setrlimit(RLIMIT_FSIZE, &old);
        (void)std::signal(SIGXFSZ, oldHandler);
        QVERIFY(!written);
#endif
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), before);
        f.close();
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files), QStringList{QStringLiteral("w.tsf")}); // no file left behind
    }

    void roundTrip()
    {
        TsfDocument d;
        for (int i = 0; i < 5; ++i) {
            KeyRecord r;
            r.dtUs = 1000 * i + 7;
            r.flags = 0x01000000u | (0x41u + i) << 16 | (0x1Eu + i);
            r.ch = char16_t(u'a' + i);
            if (i == 2)
                r.comment = QStringLiteral("x;y");
            d.records.append(r);
        }
        d.author = QStringLiteral("Автор");
        d.comment = QStringLiteral("line1\r\nline2");
        d.date = QStringLiteral("29.09.2026 12:00:00");
        d.fingerZonesName = QStringLiteral("Стандарт");
        for (int i = 0; i < 8; ++i)
            d.fingers.append(QString::number(i));

        const QStringList lines = Tsf::serialize(d, false);
        QCOMPARE(lines.value(5), QStringLiteral("tsfVersion=1"));
        Tsf::ReadError err;
        TsfDocument back = Tsf::parse(lines, &err);
        QCOMPARE(err, Tsf::ReadError::None);
        QCOMPARE(back.records.size(), 5);
        for (int i = 0; i < 5; ++i) {
            QCOMPARE(back.records[i].dtUs, d.records[i].dtUs);
            QCOMPARE(back.records[i].flags, d.records[i].flags);
            QCOMPARE(back.records[i].ch, d.records[i].ch);
            QCOMPARE(back.records[i].comment, d.records[i].comment);
        }
        QCOMPARE(back.author, d.author);
        QCOMPARE(back.comment, QStringLiteral("line1line2"));
        QCOMPARE(back.date, d.date);
        QCOMPARE(back.fingerZonesName, d.fingerZonesName);
        QCOMPARE(back.fingers, d.fingers);
    }

    void fixedRecordsMatchParser()
    {
        QTemporaryDir dir;
        QFile file(dir.filePath(QStringLiteral("records.tsf")));
        const QStringList lines{QStringLiteral("ABCDef12 fFff00AbC123"), QStringLiteral("00000000 000000000000"),
                                QStringLiteral("FFFFFFFF FFFFFFFFFFFF"), QStringLiteral("00000000 00000000000X"),
                                QStringLiteral("00000001 00410041001e\t;comment"), QStringLiteral("TSFVersion=1")};
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray bytes = lines.join(u'\n').toLatin1();
        QCOMPARE(file.write(bytes), bytes.size());
        file.close();
        TsfDocument fromFile;
        QCOMPARE(Tsf::read(file.fileName(), fromFile), Tsf::ReadError::None);
        const auto expected = Tsf::parse(lines);
        QCOMPARE(fromFile.records.size(), 4);
        QCOMPARE(Tsf::serialize(fromFile, false), Tsf::serialize(expected, false));
    }

    void streamedFile()
    {
        TsfDocument d;
        KeyRecord r;
        r.dtUs = 0x1A2B3;
        r.ch = u'ф';
        r.comment = QString(140000, QLatin1Char('x')) + QStringLiteral("конец\r\nметки");
        d.records = {r};
        d.author = QStringLiteral("Автор");
        d.webcam = QByteArray(150001, 'x'); // several full lines and a padded last group
        d.webcam[60000] = '\0';

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("streamed.tsf"));
        QVERIFY(Tsf::write(path, d, true));
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const auto lines = Tsf::serialize(d, true);
        QCOMPARE(f.readAll(), Cp1251::encode(lines.join(QStringLiteral("\r\n")) + QStringLiteral("\r\n")));
        f.close();

        QString encoded;
        QString webcamHeader;
        for (const QString &line : lines)
            if (line.startsWith(u"WebcamData"))
                encoded += line.mid(line.indexOf(u'=') + 1);
            else if (line.startsWith(u"Webcam="))
                webcamHeader = line;
        QCOMPARE(encoded, Z85::encode(d.webcam));

        TsfDocument back;
        QCOMPARE(Tsf::read(path, back), Tsf::ReadError::None);
        QCOMPARE(back.records.size(), 1);
        const QString expectedComment = QString(140000, QLatin1Char('x')) + QStringLiteral("конец  метки");
        QCOMPARE(back.records[0].comment, expectedComment);
        QCOMPARE(back.author, d.author);
        QCOMPARE(back.webcam, d.webcam);
        QVERIFY(back.signed_ && back.signatureValid && !back.webcamDamaged);

        // The format joins chunks by index before decoding. A line ending inside a group still works.
        const QStringList split = {webcamHeader, QStringLiteral("WebcamData3=") + encoded.mid(4),
                                   QStringLiteral("WebcamData1=") + encoded.left(1),
                                   QStringLiteral("WebcamData2=") + encoded.mid(1, 3)};
        QCOMPARE(Tsf::parse(split).webcam, d.webcam);
        const TsfDocument damaged = Tsf::parse({QStringLiteral("Webcam=1 9223372036854775807 ") + webcamHeader.right(64),
                                                QStringLiteral("WebcamData1=00000")});
        QVERIFY(damaged.webcam.isEmpty());
        QVERIFY(damaged.webcamDamaged);
    }

    void readMixedLineEndings()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("mixed.tsf"));
        QByteArray data(65535, '!');
        data += "\r\n0000001A 04440441001E\rTSFVERSION=1\nautor=first\r\nautor=second\rtsfVersion=0";
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write(data), qint64(data.size()));
        f.close();

        TsfDocument d;
        QCOMPARE(Tsf::read(path, d), Tsf::ReadError::None);
        QCOMPARE(d.version, 1);
        QCOMPARE(d.records.size(), 1);
        QCOMPARE(d.records[0].dtUs, 0x1Au);
        QCOMPARE(d.records[0].ch, u'ф');
        QCOMPARE(d.author, QStringLiteral("first"));
        QCOMPARE(Tsf::read(dir.filePath(QStringLiteral("missing.tsf")), d), Tsf::ReadError::CannotOpen);
        QCOMPARE(d.records.size(), 1);
        QCOMPARE(d.author, QStringLiteral("first"));
    }

    void platform()
    {
        // Where the recording was made: the port's own header key; the original skips it, the signature
        // does not cover it. No key - Windows (every older file).
        TsfDocument d;
        KeyRecord r;
        r.dtUs = 5;
        r.flags = 0x5B << 16 | 0x5B | KeyRecord::Extended | KeyRecord::NoChar;
        d.records.append(r);
        d.author = QStringLiteral("a");
        d.date = QStringLiteral("d");
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("p.tsf"));
        for (KeyPlatform p : {KeyPlatform::Windows, KeyPlatform::Linux, KeyPlatform::MacOS}) {
            d.platform = p;
            QVERIFY(Tsf::write(path, d, true));
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QByteArray bytes = f.readAll();
            QCOMPARE(bytes.contains("Platform="), p != KeyPlatform::Windows);
            TsfDocument back;
            QCOMPARE(Tsf::read(path, back), Tsf::ReadError::None);
            QCOMPARE(back.platform, p);
            QVERIFY(back.signed_ && back.signatureValid);
            QCOMPARE(back.records.size(), 1);
        }
        QCOMPARE(Tsf::parse({QStringLiteral("platform=LINUX")}).platform, KeyPlatform::Linux);
        QCOMPARE(Tsf::parse({QStringLiteral("Platform=Amiga")}).platform, KeyPlatform::Windows);
        QCOMPARE(Tsf::parse({QStringLiteral("Platform=macOS")}).records.size(), 0);
    }

    void headerLinesAreNotData()
    {
        const QStringList lines = {QStringLiteral("date=12.03.2016"), QStringLiteral("Finger0=abc"),
                                   QStringLiteral("AttachedVideo=a.avi"), QStringLiteral("tsfVersion=1")};
        QCOMPARE(Tsf::parse(lines).records.size(), 0);
    }

    void edgeCases()
    {
        // sscanf("%x %s") and TStrings::Values as the original reads them.
        const QStringList lines = {
            QStringLiteral("  0001A2B3 04440D41001E"),
            QStringLiteral("0x0001A2B3 04440D41001E\t;комм=ент;с;точкой"),
            QStringLiteral("1a2b3 0000000041001e"),
            QStringLiteral("FFFFFFFFF 04440D41001E"),          // dt wraps around
            QStringLiteral("0001A2B3 1234567890ABCDEF0"),      // more than 16 digits: not data
            QStringLiteral("0001A2B3 G4440D41001E"),
            QStringLiteral("0001A2B3"),
            QStringLiteral("zzz 123"),
            QStringLiteral("AUTOR=Первый"),
            QStringLiteral("autor=второй"),                    // the first one counts
            QStringLiteral("Date=01.01.2020"),
            QStringLiteral("comment=описание = с равно"),
            QStringLiteral("FingerZonesName=Своя"),
            QStringLiteral("finger0=1"), QStringLiteral("Finger1=2"), QStringLiteral("FINGER7=8"),
            QStringLiteral("AttachedVideo=v.avi"), QStringLiteral("VideoTimeShift=-250"),
            QStringLiteral("tsfVersion=1"),
            QStringLiteral("signature=0123"),
            QStringLiteral("\t00000010   0000000041001E   хвост ; коммент"),
        };
        const TsfDocument d = Tsf::parse(lines);
        const QList<std::tuple<quint32, quint32, int, QString>> expected = {
            {0x1A2B3, 0x0D41001E, 0x444, {}},
            {0x1A2B3, 0x0D41001E, 0x444, QStringLiteral("комм=ент;с;точкой")},
            {0x1A2B3, 0x41001E, 0, {}},
            {0xFFFFFFFF, 0x0D41001E, 0x444, {}},
            {0x10, 0x41001E, 0, QStringLiteral(" коммент")},
        };
        QCOMPARE(d.records.size(), expected.size());
        for (int i = 0; i < expected.size(); ++i) {
            const auto &[dt, flags, ch, comment] = expected[i];
            QCOMPARE(d.records[i].dtUs, dt);
            QCOMPARE(d.records[i].flags, flags);
            QCOMPARE(int(d.records[i].ch), ch);
            QCOMPARE(d.records[i].comment, comment);
        }
        QCOMPARE(d.author, QStringLiteral("Первый"));
        QCOMPARE(d.date, QStringLiteral("01.01.2020"));
        QCOMPARE(d.comment, QStringLiteral("описание = с равно"));
        QCOMPARE(d.fingers, (QStringList{"1", "2", "", "", "", "", "", "8"}));
        QCOMPARE(d.videoTimeShiftMs, -250);
        QVERIFY(d.signed_);
        QVERIFY(!d.signatureValid);
    }

    void version0()
    {
        // "%d %d": dt, key with ANSI char in the low byte and vk in bits 16..23
        const QStringList lines = {QStringLiteral("1500 %1").arg(0x01410000 | 0xE0)}; // 'A' vk, cp1251 'а'
        TsfDocument d = Tsf::parse(lines);
        QCOMPARE(d.version, 0);
        QCOMPARE(d.records.size(), 1);
        QCOMPARE(d.records[0].dtUs, 1500u);
        QCOMPARE(d.records[0].ch, u'а');
        QCOMPARE(d.records[0].scan(), 0x1E);
        QCOMPARE(d.records[0].vk(), 0x41);
    }

    void goldenFiles_data()
    {
        QTest::addColumn<QString>("file");
        for (const QString &f : QDir(QStringLiteral(TS_GOLDEN_DIR)).entryList({QStringLiteral("*.tsf")}))
            QTest::newRow(qPrintable(f)) << QStringLiteral(TS_GOLDEN_DIR "/") + f;
    }

    void goldenFiles()
    {
        QFETCH(QString, file);
        TsfDocument d;
        QCOMPARE(Tsf::read(file, d), Tsf::ReadError::None);
        QVERIFY(d.records.size() > 10);
        QVERIFY(d.signed_);
        QVERIFY2(d.signatureValid, "MD5 signature mismatch");
        // Re-serialising must reproduce the original file byte for byte.
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray original = f.readAll();
        const QString tmp = QDir::temp().filePath(QStringLiteral("ts_roundtrip.tsf"));
        QVERIFY(Tsf::write(tmp, d, true));
        QFile g(tmp);
        QVERIFY(g.open(QIODevice::ReadOnly));
        QCOMPARE(g.readAll(), original);
    }

    void newerVersionWarns()
    {
        Tsf::ReadError err;
        Tsf::parse({QStringLiteral("tsfVersion=2")}, &err);
        QCOMPARE(err, Tsf::ReadError::NewerVersion);
    }
};

QTEST_GUILESS_MAIN(TstTsf)
#include "tst_tsf.moc"
