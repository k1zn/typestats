#include "ui/Look.h"
#include "ui/TextView.h"

#include <QScrollBar>
#include <QSignalSpy>
#include <QTest>

namespace {

void select(TextView &view, int from, int to)
{
    QTextCursor cursor(view.document());
    cursor.setPosition(from);
    cursor.setPosition(to, QTextCursor::KeepAnchor);
    view.setTextCursor(cursor);
}

} // namespace

class TstUiText : public QObject
{
    Q_OBJECT
private slots:
    void appendMatchesRebuild_data()
    {
        QTest::addColumn<QString>("before");
        QTest::addColumn<QString>("suffix");
        QTest::addColumn<bool>("styledEnd");
        QTest::newRow("plain") << QStringLiteral("abc") << QStringLiteral("def") << false;
        QTest::newRow("tail-marked") << QStringLiteral("abc") << QStringLiteral("def") << true;
        QTest::newRow("new-paragraph") << QStringLiteral("abc") << QStringLiteral("\ndef") << true;
        QTest::newRow("empty-last-paragraph") << QStringLiteral("abc\n") << QStringLiteral("def") << true;
        QTest::newRow("styled-break") << QStringLiteral("abc") << QStringLiteral("x\ny") << true;
        QTest::newRow("crlf-at-join") << QStringLiteral("abc\r") << QStringLiteral("\ndef") << false;
        QTest::newRow("unicode") << QString::fromUtf8("абв") << QString::fromUtf8(" г\U0001F642") << false;
    }

    void appendMatchesRebuild()
    {
        QFETCH(QString, before);
        QFETCH(QString, suffix);
        QFETCH(bool, styledEnd);
        TextView view, fresh;
        TextModel old;
        old.text = before;
        old.runs.append({0, 2, TextStyle::Comment});
        if (styledEnd)
            old.runs.append({2, int(before.size()) - 2, TextStyle::Marked});
        view.setModel(old);
        select(view, 1, 3);
        view.setVisibleRange(0, 2);
        const QSignalSpy selectionChanges(&view, &QTextEdit::selectionChanged);

        TextModel updated = old;
        updated.text += suffix;
        updated.runs.append({int(updated.text.size()) - 2, 1, TextStyle::Injected | TextStyle::Marked});
        updated.runs.append({int(updated.text.size()) - 1, 1, TextStyle::Erased});
        fresh.setModel(updated);
        view.setModel(updated);

        QCOMPARE(view.document()->toPlainText(), fresh.document()->toPlainText());
        QCOMPARE(view.document()->toHtml(), fresh.document()->toHtml());
        QCOMPARE(view.textCursor().position(), 0);
        QCOMPARE(view.selectionLength(), 0);
        QCOMPARE(selectionChanges.size(), 0);
        QVERIFY(view.isUndoRedoEnabled());
        QVERIFY(!view.document()->isUndoAvailable());
    }

    void rebuildWhenPrefixFormattingChanges()
    {
        TextView view, fresh;
        TextModel model;
        model.text = QStringLiteral("abc");
        view.setModel(model);
        model.text += u'd';
        model.runs.append({1, 1, TextStyle::Erased});
        fresh.setModel(model);
        view.setModel(model);
        QCOMPARE(view.document()->toHtml(), fresh.document()->toHtml());

        model.text = QStringLiteral("xyz");
        fresh.setModel(model);
        view.setModel(model);
        QCOMPARE(view.document()->toHtml(), fresh.document()->toHtml());
    }

    void appendOnlyChangesTheSuffix()
    {
        TextView view;
        view.resize(200, 80);
        TextModel old;
        old.text = QStringLiteral("line of text\n").repeated(100);
        view.setModel(old);
        view.show();
        view.moveCursor(QTextCursor::End);
        QVERIFY(view.verticalScrollBar()->value() > 0);
        view.setVisibleRange(old.text.size() - 13, old.text.size() - 1);

        const QSignalSpy changes(view.document(), &QTextDocument::contentsChange);
        TextModel updated = old;
        updated.text += QStringLiteral("last line");
        view.setModel(updated);
        QCOMPARE(changes.size(), 1);
        QCOMPARE(changes.first().at(0).toInt(), old.text.size());
        QCOMPARE(changes.first().at(1).toInt(), 0);
        QCOMPARE(changes.first().at(2).toInt(), 9);
        QCOMPARE(view.verticalScrollBar()->value(), 0);
        QVERIFY(view.extraSelections().isEmpty());

        select(view, 1, 3);
        view.setVisibleRange(0, 3);
        const QSignalSpy selectionChanges(&view, &QTextEdit::selectionChanged);
        view.setModel(updated);
        QCOMPARE(changes.size(), 1);
        QCOMPARE(view.selectionStart(), 0);
        QCOMPARE(view.selectionLength(), 0);
        QCOMPARE(selectionChanges.size(), 0);
        QVERIFY(view.extraSelections().isEmpty());
    }

    void redrawWhenThemeOrDocumentChanges()
    {
        const bool oldTheme = Look::isDark();
        TextModel model;
        model.text = QStringLiteral("abcd");
        model.runs.append({1, 1, TextStyle::Erased});
        TextView view;
        view.setModel(model);
        Look::setDark(!oldTheme, false);
        TextView fresh;
        fresh.setModel(model);
        view.setModel(model);
        const QString expected = fresh.document()->toHtml();
        const QString afterTheme = view.document()->toHtml();

        view.setPlainText(QStringLiteral("1234"));
        view.setModel(model);
        const QString afterEdit = view.document()->toHtml();
        Look::setDark(oldTheme, false);
        QCOMPARE(afterTheme, expected);
        QCOMPARE(afterEdit, expected);
    }
};

QTEST_MAIN(TstUiText)
#include "tst_ui_text.moc"
