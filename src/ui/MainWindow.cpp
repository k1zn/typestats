#include "MainWindow.h"

#include "AboutDialog.h"
#include "Presets.h"
#include "StampRecorder.h"
#include "TextInputWindow.h"
#include "GraphPanels.h"
#include "GraphWidget.h"
#include "HistogramWindow.h"
#include "KlavogramWidget.h"
#include "ExtraStatsWindow.h"
#include "AppPaths.h"
#include "Hotkeys.h"
#include "LiveStatsWindow.h"
#include "Look.h"
#include "SettingsDialog.h"
#include "TextView.h"
#ifdef TS_HAVE_WEBCAM
#include "VideoPropertiesDialog.h"
#include "VideoWindow.h"
#include "WebcamRecorder.h"
#endif
#include "Retranslate.h"
#include "TaskbarMarker.h"
#include "Texts.h"
#include "FilePropertiesDialog.h"
#include "FingerZonesDialog.h"
#include "core/Editing.h"
#include "core/Ext80.h"
#include "core/Journal.h"
#include "core/KeyList.h"
#include "core/MainStats.h"
#include "core/NumberFormat.h"
#include "core/WebmWriter.h"
#include "platform/FileAssociation.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QEventLoop>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QMessageBox>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QSplitter>
#include <QSystemTrayIcon>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QGridLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QProgressDialog>
#include <QThread>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QStyle>
#include <QUrl>
#include <QToolButton>
#include <QToolTip>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

// The text of the time stamps' button: its colour, bold, little padding (the toolbar is tight).
QString proofStyle(const QColor &color)
{
    return QStringLiteral("QToolButton { color: %1; font-weight: bold; padding: 0px 2px; }").arg(color.name());
}


#ifdef TS_HAVE_WEBCAM
// A video camera in a colour; `dot` - the red dot of recording on it.
QIcon cameraIcon(const QColor &color, bool dot)
{
    QIcon icon;
    for (int size : {16, 32, 48}) {
        QPixmap pixmap(size, size);
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(size / 16.0, size / 16.0);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawRoundedRect(QRectF(0.5, 4, 10.5, 8.5), 1.8, 1.8);
        const QPointF lens[] = {{11.5, 7.2}, {15.5, 4.8}, {15.5, 11.7}, {11.5, 9.3}};
        p.drawPolygon(lens, 4);
        if (dot) {
            p.setBrush(QColor(230, 30, 30));
            p.setPen(QPen(Qt::white, 0.8));
            p.drawEllipse(QPointF(5.75, 8.25), 2.6, 2.6);
        }
        p.end();
        icon.addPixmap(pixmap);
    }
    return icon;
}
#endif

QString appTitle()
{
    return QStringLiteral("Typing statistics (" TS_VERSION ")");
}

// A report-style list with grid lines (TListView, vsReport + GridLines + RowSelect).
QTableWidget *reportList(const QStringList &headers, const QFont &font)
{
    auto *list = new QTableWidget(0, headers.size());
    list->setFont(font);
    list->setHorizontalHeaderLabels(headers);
    list->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    list->horizontalHeader()->setHighlightSections(false);
    list->verticalHeader()->hide();
    list->verticalHeader()->setMinimumSectionSize(1);
    list->verticalHeader()->setDefaultSectionSize(QFontMetrics(font).height() + 1);
    list->setSelectionBehavior(QAbstractItemView::SelectRows);
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setWordWrap(false);
    return list;
}

void setRows(QTableWidget *list, const QVector<QStringList> &rows)
{
    if (list->rowCount() != rows.size())
        list->setRowCount(rows.size());
    for (int r = 0; r < rows.size(); ++r)
        for (int c = 0; c < rows[r].size(); ++c) {
            // A new item repaints the list: the key list is set on every step of scrolling.
            if (const QTableWidgetItem *old = list->item(r, c); old && old->text() == rows[r][c])
                continue;
            auto *item = new QTableWidgetItem(rows[r][c]);
            item->setToolTip(rows[r][c]);
            list->setItem(r, c, item);
        }
}

// Preset keys of the series' visibility, in the order of the legend.
const char *const kSeriesKeys[] = {"VgrCurSpeed", "VgrMedSpeed", "VgrClassicSpeed", "VgrPrivSpeed",
                                   "VgrCurRythm", "VgrMedRythm", "VhsPeriodMed",    "VhsPeriod"};

// The date and time as DateTimeToStr(Now) writes them: the system's short date and long time.
QString nowString()
{
    const QDateTime now = QDateTime::currentDateTime();
    return QLocale::system().toString(now.date(), QLocale::ShortFormat) + QLatin1Char(' ')
           + now.time().toString(QStringLiteral("H:mm:ss"));
}

QFrame *bevel(QWidget *parent, int x, int y, int w, int h, QFrame::Shape shape)
{
    auto *f = new QFrame(parent);
    f->setFrameStyle(int(shape) | int(QFrame::Sunken));
    f->setGeometry(x, y, w, h);
    return f;
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QWidget(parent), m_schemes(AppPaths::file(QStringLiteral("FingerZones.ini"))), m_journal(AppPaths::dataDir())
{
    m_doc.platform = currentKeyPlatform(); // a recording made here
    m_stamps = new StampRecorder(this);
    m_stamps->setClip(&m_clip);
    m_stampCache.clear(); // the records replaced: the checks of the stamps are done anew
    m_stamps->attach(&m_doc);
    // A stamp (or a failed request) and the video alone are not unsaved records: a save takes a stamp of all there
    // is (stampForSave), and video that goes on after it is not worth a question when closing.
    connect(m_stamps, &StampRecorder::changed, this, &MainWindow::updateProof);
    translated(this, [this] { updateTitle(); }); // "Журнал %1"

#ifdef TS_HAVE_WEBCAM
    // The webcam (re/webcam.md): recording follows the capture once it starts (startCapture).
    m_webcam = new WebcamRecorder(this);
    m_webcam->setSettings(WebcamRecorder::Settings::load());
    m_webcam->setClip(&m_clip);
    m_video = new VideoWindow(this);
    m_video->setClip(&m_clip);
    connect(m_webcam, &WebcamRecorder::picture, m_video, &VideoWindow::setPicture);
    connect(m_webcam, &WebcamRecorder::recordingChanged, this, &MainWindow::updateVideoMode);
    connect(m_webcam, &WebcamRecorder::packetsAdded, m_stamps, &StampRecorder::packetsAdded);
    connect(m_webcam, &WebcamRecorder::packetsAdded, this, &MainWindow::updateCameraButton);
    connect(m_webcam, &WebcamRecorder::failed, this, [this](const QString &reason) {
        m_cameraError = reason;
        m_video->setMessage(reason);
        updateCameraButton();
    });
    connect(m_webcam, &WebcamRecorder::resolutionReduced, this, [this](QSize size) {
        m_cameraError = tr("Для плавной записи разрешение видео снижено до %1×%2: кодер не успевает")
                            .arg(size.width()).arg(size.height());
        updateCameraButton();
    });
    connect(m_video, &VideoWindow::visibilityChanged, this, &MainWindow::updateVideoMode);
    connect(m_video, &VideoWindow::playToggled, this, &MainWindow::playVideo);
    connect(m_video, &VideoWindow::seekRequested, this, &MainWindow::seekVideo);
    connect(m_video, &VideoWindow::saveRequested, this, &MainWindow::saveVideo);
    m_playTimer = new QTimer(this);
    m_playTimer->setInterval(33);
    connect(m_playTimer, &QTimer::timeout, this, &MainWindow::playTick);
#endif

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->addWidget(createToolBar());

    // Left: text, graph with its scroll bar, klavogram.
    m_text = new TextView;
    auto *graphPane = new QWidget;
    m_graphPane = graphPane;
    auto *graphLayout = new QVBoxLayout(graphPane);
    graphLayout->setContentsMargins(0, 0, 0, 0);
    graphLayout->setSpacing(0);
    m_graph = new GraphWidget;
    m_graph->installEventFilter(this);
    m_graphScroll = new QScrollBar(Qt::Horizontal);
    graphLayout->addWidget(m_graph, 1);
    graphLayout->addWidget(m_graphScroll);
    m_klav = new KlavogramWidget;

    auto *left = new QSplitter(Qt::Vertical);
    left->setChildrenCollapsible(false);
    left->addWidget(m_text);
    left->addWidget(graphPane);
    left->addWidget(m_klav);
    left->setStretchFactor(0, 0);
    left->setStretchFactor(1, 1);
    left->setStretchFactor(2, 0);
    left->setSizes({120, 192, 200});
    // The least the panes are usable at: two lines of text, the graph, the nine tracks of the klavogram with their
    // labels (its minimumSizeHint). The window holds them all (the graph can still be folded to its scroll bar by hand).
    m_text->setMinimumHeight(40);

    // Right: main statistics and the keys of the visible part of the klavogram.
    m_stats = reportList({QString(), QString()}, font());
    m_stats->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_stats->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_stats->horizontalHeader()->resizeSection(1, 92);
    QFont mono(QStringLiteral("Courier New"));
    mono.setPixelSize(15);
    m_keys = reportList({QString(), QString(), QString()}, mono);
    translated(this, [this] {
        m_stats->setHorizontalHeaderLabels({tr("Параметр"), tr("Значение")});
        m_keys->setHorizontalHeaderLabels({tr("Пауза"), tr("Длительность"), tr("Клавиша")});
    });
    m_keys->horizontalHeader()->resizeSection(0, 80);
    m_keys->horizontalHeader()->resizeSection(1, 80);
    m_keys->horizontalHeader()->setStretchLastSection(true);
    m_keys->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_keys->setMinimumHeight(m_keys->horizontalHeader()->sizeHint().height() + 2 * m_keys->frameWidth()
                             + 3 * m_keys->verticalHeader()->defaultSectionSize()); // three keys
    auto *right = new QWidget;
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);
    rightLayout->addWidget(m_stats);
    rightLayout->addWidget(m_keys, 1);

    auto *split = new QSplitter(Qt::Horizontal);
    split->setChildrenCollapsible(false);
    split->addWidget(left);
    split->addWidget(right);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    split->setSizes({652, 218});
    right->setMinimumWidth(100);
    m_leftSplit = left;
    updatePanesMinimum();
    connect(left, &QSplitter::splitterMoved, this, &MainWindow::graphPaneResized);
    m_mainSplit = split;
    root->addWidget(split, 1);

    m_damaged = new QLabel(this);
    translated(this, [this] { m_damaged->setText(tr("Внимание! Файл повреждён!")); });
    m_damaged->setAlignment(Qt::AlignCenter);
    m_damaged->setAutoFillBackground(true);
    m_damaged->setFrameStyle(int(QFrame::Panel) | int(QFrame::Raised));
    QFont warn = m_damaged->font();
    warn.setPixelSize(24);
    warn.setBold(true);
    m_damaged->setFont(warn);
    m_damaged->setGeometry(128, 224, 409, 49);
    m_damaged->hide();

    connect(m_text, &QTextEdit::selectionChanged, this, &MainWindow::selectionChanged);
    connect(m_text, &TextView::deleteRequested, this, &MainWindow::deleteSelection);
    connect(m_text, &TextView::markRequested, this, &MainWindow::mark);
    connect(m_text, &TextView::copyRequested, this, [this] { copy(0); });
    connect(m_text, &TextView::hovered, this, &MainWindow::textHovered);
    connect(m_text, &TextView::menuRequested, this, &MainWindow::showTextMenu);
    connect(new QShortcut(QKeySequence::Undo, this), &QShortcut::activated, this, &MainWindow::undo);
    connect(m_klav, &KlavogramWidget::viewChanged, this, &MainWindow::klavogramMoved);
    createGraphPanels();

    m_live = new LiveStatsWindow(this);
    m_extra = new ExtraStatsWindow(this);
    connect(m_extra, &ExtraStatsWindow::shown, this, &MainWindow::updateExtraStats);
    connect(m_extra, &ExtraStatsWindow::elementSelected, this, &MainWindow::scrollKlavogramToElement);
    connect(m_extra, &ExtraStatsWindow::exportRequested, this, [this] { exportTable(false); });
    m_input = new TextInputWindow(this);
    connect(new QShortcut(QKeySequence(Qt::Key_F4), this), &QShortcut::activated, this, &MainWindow::showTextInput);
    m_tray = new QSystemTrayIcon(QApplication::windowIcon(), this);
    auto *trayMenu = new QMenu(this);
    QAction *captureAction = trayMenu->addAction(QString());
    captureAction->setCheckable(true);
    captureAction->setChecked(true);
    connect(captureAction, &QAction::toggled, m_capture, &QCheckBox::setChecked);
    connect(m_capture, &QCheckBox::toggled, captureAction, &QAction::setChecked);
    QAction *liveAction = trayMenu->addAction(QString(), this, &MainWindow::showLiveStats);
    QAction *quitAction = trayMenu->addAction(QString(), this, &QWidget::close);
    translated(this, [=] {
        captureAction->setText(tr("Вкл"));
        liveAction->setText(tr("Оперативная статистика"));
        quitAction->setText(tr("Выход"));
    });
    m_tray->setContextMenu(trayMenu);
    m_tray->setToolTip(QStringLiteral("Ts: ON"));
    connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger)
            restoreFromTray();
    });
    m_hist = new HistogramWindow(this);
    connect(m_hist, &HistogramWindow::shown, this, &MainWindow::updateHistograms);
    connect(m_hist, &HistogramWindow::elementSelected, this, &MainWindow::scrollKlavogramToElement);
    connect(m_hist, &HistogramWindow::extraRowSelected, m_extra, &ExtraStatsWindow::selectRow);
    connect(m_hist, &HistogramWindow::extraRequested, this, &MainWindow::showExtraStats);
    connect(m_extra, &ExtraStatsWindow::rowsChanged, this, [this] { m_hist->setExtraRows(m_extra->rows()); });
    connect(&m_hook, &KeyboardHook::key, this, &MainWindow::keyEvent);
    connect(&m_hook, &KeyboardHook::failed, this, &MainWindow::hookFailed);
    connect(&m_hook, &KeyboardHook::started, this, &MainWindow::hookStarted);
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &MainWindow::tick);
    timer->start(100);

    resize(876, 579);
    updateThemeColors();
    m_language = Texts::currentLanguage(); // put in place by main (or `--lang` for this run)
    loadSettings();
    applySettings();
    // What the window writes itself, in the language of the moment.
    translated(this, [this] {
        m_themeButton->setToolTip(Look::isDark() ? tr("Светлая тема") : tr("Тёмная тема"));
        updateMainStats();
        updateProof();
#ifdef TS_HAVE_WEBCAM
        updateVideoMode(); // the video window's message, the camera's button
#endif
    });
}

QToolButton *MainWindow::toolButton(QWidget *panel, int n, int x, int y, int h, std::function<QString()> hint)
{
    auto *b = new QToolButton(panel);
    b->setIcon(QIcon(QStringLiteral(":/icons/Form1_SpeedButton%1.png").arg(n)));
    b->setIconSize(QSize(16, 16));
    translated(this, [b, hint = std::move(hint)] { b->setToolTip(hint()); });
    b->setFocusPolicy(Qt::NoFocus);
    b->setGeometry(x, y, 23, h);
    b->setEnabled(false); // enabled by whoever connects it
    return b;
}

QWidget *MainWindow::createToolBar()
{
    auto *bar = new QFrame;
    bar->setFrameStyle(int(QFrame::Panel) | int(QFrame::Raised));
    bar->setFixedHeight(57);

    auto action = [&](int n, int x, int y, int h, std::function<QString()> hint, void (MainWindow::*slot)(), bool enabled = false) {
        QToolButton *b = toolButton(bar, n, x, y, h, std::move(hint));
        if (slot) {
            b->setEnabled(true);
            connect(b, &QToolButton::clicked, this, slot);
        }
        if (enabled)
            b->setEnabled(true);
        return b;
    };
    // Upper row.
    action(1, 6, 4, 23, [] { return tr("Очистить (%1)").arg(Hotkeys::clear()); }, &MainWindow::requestClear);
    action(6, 30, 4, 23, [] { return tr("Прочитать"); }, &MainWindow::open);
    m_saveButton = action(5, 54, 4, 23, [] { return tr("Сохранить"); }, &MainWindow::save);
    m_blockButton = action(27, 78, 4, 23, [] { return tr("Сохранить блок"); }, nullptr);
    connect(m_blockButton, &QToolButton::clicked, this, [this] { saveDocument(true); });
    m_blockButton->setEnabled(false);
    action(26, 102, 4, 23, [] { return tr("Открыть журнал"); }, &MainWindow::openJournal);
    connect(action(7, 126, 4, 23, [] { return tr("Экспортировать в Excel"); }, nullptr, true), &QToolButton::clicked, this,
            [this] { exportTable(true); });
    action(12, 150, 4, 23, [] { return tr("Дополнительная статистика"); }, &MainWindow::showExtraStats);
    action(19, 174, 4, 23, [] { return tr("Статистические гистограммы"); }, &MainWindow::showHistograms);
    // The original's attached AVI (Form5, Form6) is not ported: its buttons stay, disabled. The webcam has its own
    // button in the corner.
    action(20, 198, 4, 23, [] { return tr("Видео"); }, nullptr);
    action(22, 222, 4, 23, [] { return tr("Настройки..."); }, &MainWindow::showSettings);
    action(4, 246, 4, 23, [] { return tr("Оперативная статистика"); }, &MainWindow::showLiveStats);
    m_helpButton = action(3, 270, 4, 23, [] { return tr("О программе"); }, &MainWindow::showHelpMenu);
    bevel(bar, 3, 29, 294, 2, QFrame::HLine);
    // Lower row.
    m_deleteButton = action(10, 6, 32, 22, [] { return tr("Удалить (%1)").arg(Hotkeys::deleteKey()); }, &MainWindow::deleteSelection);
    m_deleteButton->setEnabled(false);
    connect(action(11, 30, 32, 22, [] { return tr("Копировать (%1)").arg(Hotkeys::copy()); }, nullptr, true), &QToolButton::clicked, this, [this] { copy(0); });
    connect(action(13, 54, 32, 22, [] { return tr("Копировать без ошибок"); }, nullptr, true), &QToolButton::clicked, this, [this] { copy(1); });
    action(14, 78, 32, 22, [] { return tr("Отменить (%1)").arg(Hotkeys::undo()); }, &MainWindow::undo);
    action(18, 102, 32, 22, [] { return tr("Удалить нетекстовые клавиши"); }, &MainWindow::removeNonText);
    action(15, 126, 32, 22, [] { return tr("Пометить (%1)").arg(Hotkeys::mark()); }, &MainWindow::mark);
    action(21, 150, 32, 22, [] { return tr("Свойства видео"); }, nullptr);
    m_axisButton = action(16, 174, 32, 22, [] { return tr("Настройка оси Y графиков"); }, &MainWindow::showAxisPanel);
    m_legendButton = action(17, 198, 32, 22, [] { return tr("Легенда"); }, &MainWindow::showLegend);
    action(23, 222, 32, 22, [] { return tr("Ввод текста (%1)").arg(Hotkeys::textInput()); }, &MainWindow::showTextInput);
    action(25, 246, 32, 22, [] { return tr("Преобразовать в текущую раскладку"); }, &MainWindow::convertLayout);
    QToolButton *quit = toolButton(bar, 24, 270, 32, 22, [] { return tr("Выход"); });
    quit->setEnabled(true);
    connect(quit, &QToolButton::clicked, this, &QWidget::close);

    bevel(bar, 297, 2, 2, 53, QFrame::VLine);
    m_capture = new QCheckBox(bar);
    m_capture->setChecked(true);
    m_capture->move(304, 1);
    m_onlyText = new QCheckBox(bar);
    m_onlyText->setChecked(true);
    m_onlyText->move(304, 17);

    bevel(bar, 396, 2, 2, 53, QFrame::VLine);
    m_byPauses = new QCheckBox(bar);
    m_byPauses->move(402, 1);
    auto *pauseLabel = new QLabel(bar);
    pauseLabel->move(403, 18);
    m_pause = new QSpinBox(bar);
    m_pause->setRange(200, 10000);
    m_pause->setSingleStep(100);
    m_pause->setValue(2000);
    m_pause->setKeyboardTracking(false);
    m_pause->setGeometry(403, 32, 62, 21);
    auto *ms = new QLabel(bar);
    ms->move(470, 35);

    bevel(bar, 537, 2, 2, 53, QFrame::VLine);
    auto *presetLabel = new QLabel(bar);
    presetLabel->move(546, 9);
    auto *fingerLabel = new QLabel(bar);
    fingerLabel->move(546, 33);
    m_presets = new QComboBox(bar);
    m_presets->setGeometry(592, 4, 152, 21);
    m_fingers = new QComboBox(bar);
    m_fingers->setGeometry(592, 28, 152, 21);
    translated(this, [=, this] {
        // Placed by hand: each as wide as its text.
        auto text = [](auto *w, const QString &t) {
            w->setText(t);
            w->adjustSize();
        };
        text(m_capture, tr("Вкл"));
        m_capture->setToolTip(tr("Управление перехватом (%1)").arg(Hotkeys::onOff()));
        text(m_onlyText, tr("Только текст"));
        m_onlyText->setToolTip(tr("Режим отображения"));
        text(m_byPauses, tr("Разбивать по паузам"));
        m_byPauses->setToolTip(tr("Режим \"Один текст\"/\"Много текстов\""));
        text(pauseLabel, tr("Пауза разбиения"));
        m_pause->setToolTip(tr("Превышение этого времени считается за паузу в наборе"));
        text(ms, tr("мс"));
        text(presetLabel, tr("Пресет"));
        text(fingerLabel, tr("Пальцы"));
        m_presets->setToolTip(tr("Пресеты настроек"));
        m_fingers->setToolTip(tr("Начальная позиция пальцев и расстановка по зонам"));
    });
    m_fingers->addItems(m_schemes.names());
    connect(m_fingers, &QComboBox::currentTextChanged, this, &MainWindow::zonesChanged);
    m_newPresetButton = toolButton(bar, 8, 744, 3, 23, [] { return tr("Создать пресет (Правой кнопкой - удалить)"); });
    m_newPresetButton->setEnabled(true);
    m_newPresetButton->installEventFilter(this);
    connect(m_newPresetButton, &QToolButton::clicked, this, &MainWindow::createPreset);
    m_presets->addItems(Presets::names());
    m_presets->setCurrentIndex(m_presets->findText(Presets::current()));
    connect(m_presets, &QComboBox::textActivated, this, &MainWindow::selectPreset);
    m_newZonesButton = toolButton(bar, 9, 744, 27, 23, [] { return tr("Создать расстановку (Правой кнопкой - удалить)"); });
    m_newZonesButton->setEnabled(true);
    m_newZonesButton->installEventFilter(this);
    connect(m_newZonesButton, &QToolButton::clicked, this, &MainWindow::createFingerZones);
    QToolButton *editZones = toolButton(bar, 2, 768, 27, 23, [] { return tr("Редактировать расстановку"); });
    editZones->setEnabled(true);
    connect(editZones, &QToolButton::clicked, this, &MainWindow::editFingerZones);

    connect(m_capture, &QCheckBox::toggled, this, &MainWindow::captureToggled);
    connect(m_onlyText, &QCheckBox::toggled, this, &MainWindow::recalculate);
    connect(m_byPauses, &QCheckBox::toggled, this, &MainWindow::recalculate);
    connect(m_pause, &QSpinBox::valueChanged, this, &MainWindow::recalculate);

    // The empty right corner: the theme (kept there by eventFilter when the window is resized).
    m_themeButton = new QToolButton(bar);
    m_themeButton->setIconSize(QSize(16, 16));
    m_themeButton->setFocusPolicy(Qt::NoFocus);
    m_themeButton->setFixedSize(23, 23);
    m_themeButton->setCheckable(true);
    m_themeButton->setChecked(Look::isDark());
    connect(m_themeButton, &QToolButton::toggled, this, &MainWindow::setDarkTheme);
    // Left of it: the time stamps of the recording, when there are any or they are being taken.
    m_proofButton = new QToolButton(bar);
    m_proofButton->setFocusPolicy(Qt::NoFocus);
    m_proofButton->setAutoRaise(true);
    m_proofButton->setFixedHeight(23);
    m_proofButton->hide();
    connect(m_proofButton, &QToolButton::clicked, this, &MainWindow::showProof);
    bar->installEventFilter(this);
    // The corner's buttons never go over the toolbar's controls: a narrower window cuts them off on the right.
    m_cornerLeft = editZones->geometry().right() + 1 + kCornerGap;
#ifdef TS_HAVE_WEBCAM
    // Under them: the webcam - its video, and the menu of what is recorded.
    m_cameraButton = new QToolButton(bar);
    m_cameraButton->setFocusPolicy(Qt::NoFocus);
    m_cameraButton->setAutoRaise(true);
    m_cameraButton->setFixedHeight(23);
    m_cameraButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_cameraButton->setPopupMode(QToolButton::MenuButtonPopup);
    auto *menu = new QMenu(m_cameraButton);
    m_cameraVideo = menu->addAction(QString());
    m_cameraVideo->setCheckable(true);
    m_cameraAudio = menu->addAction(QString());
    m_cameraAudio->setCheckable(true);
    m_cameraStop = menu->addAction(QString(), this, [this] { stopCamera(!m_cameraStopped); });
    menu->addSeparator();
    QAction *cameraProperties = menu->addAction(QString(), this, &MainWindow::videoProperties);
    m_cameraSave = menu->addAction(QString(), this, &MainWindow::saveVideo);
    translated(this, [=, this] {
        m_cameraVideo->setText(tr("Записывать камеру при наборе"));
        m_cameraAudio->setText(tr("Записывать звук с микрофона"));
        cameraProperties->setText(tr("Свойства камеры…"));
        m_cameraSave->setText(tr("Сохранить видео в WebM…"));
    });
    connect(menu, &QMenu::aboutToShow, this, [this] {
        const WebcamRecorder::Settings &s = m_webcam->settings();
        m_cameraVideo->setChecked(s.video);
        m_cameraAudio->setChecked(s.audio);
        m_cameraSave->setEnabled(!m_clip.isEmpty());
        // While recording: the recording of this document ends here; stopped: typing goes on recording it again.
        m_cameraStop->setText(m_cameraStopped ? tr("Продолжить запись камеры") : tr("Остановить запись камеры"));
        // Hidden when there is nothing to stop (a disabled item of the native style looks like doubled text).
        m_cameraStop->setVisible(m_cameraStopped ? (s.video || s.audio) : m_webcam->isRecording());
    });
    auto toggle = [this](bool WebcamRecorder::Settings::*what, bool on) {
        WebcamRecorder::Settings s = m_webcam->settings();
        s.*what = on;
        s.save();
        m_cameraError.clear();
        m_webcam->setSettings(s);
        updateVideoMode();
    };
    connect(m_cameraVideo, &QAction::triggered, this, [toggle](bool on) { toggle(&WebcamRecorder::Settings::video, on); });
    connect(m_cameraAudio, &QAction::triggered, this, [toggle](bool on) { toggle(&WebcamRecorder::Settings::audio, on); });
    m_cameraButton->setMenu(menu);
    connect(m_cameraButton, &QToolButton::clicked, this, &MainWindow::showVideo);
    m_cameraButton->setText(QStringLiteral("00:00"));
    m_cameraButton->setIcon(cameraIcon(Qt::black, false));
    m_cameraButton->setStyleSheet(proofStyle(Qt::black));
#endif
    return bar;
}

namespace {

// A crescent (the dark theme is off) or a sun (on).
QIcon themeIcon(bool dark)
{
    QIcon icon;
    for (int size : {16, 32, 48}) {
        QPixmap pixmap(size, size);
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(size / 16.0, size / 16.0);
        if (!dark) {
            QPainterPath moon, bite;
            moon.addEllipse(QRectF(2, 2, 12, 12));
            bite.addEllipse(QRectF(6.5, 0, 11, 11));
            p.fillPath(moon.subtracted(bite), QColor(72, 84, 150));
        } else {
            const QColor sun(255, 186, 32);
            const QPointF center(8, 8);
            p.setPen(Qt::NoPen);
            p.setBrush(sun);
            p.drawEllipse(center, 3.4, 3.4);
            p.setPen(QPen(sun, 1.5, Qt::SolidLine, Qt::RoundCap));
            for (int i = 0; i < 8; ++i) {
                const double a = i * M_PI / 4;
                const QPointF d(std::cos(a), std::sin(a));
                p.drawLine(center + d * 5.2, center + d * 7.2);
            }
        }
        icon.addPixmap(pixmap);
    }
    return icon;
}

} // namespace

void MainWindow::setDarkTheme(bool on)
{
    Look::setDark(on);
    updateThemeColors();
}

void MainWindow::updateThemeColors()
{
    const bool dark = Look::isDark();
    m_themeButton->setIcon(themeIcon(dark));
    m_themeButton->setToolTip(dark ? tr("Светлая тема") : tr("Тёмная тема"));
    QPalette warnPalette = m_damaged->palette();
    warnPalette.setColor(QPalette::Window, Look::colors().damaged);
    warnPalette.setColor(QPalette::WindowText, Look::colors().damagedText);
    m_damaged->setPalette(warnPalette);
    m_legend->updateColors();
    m_live->updateColors();
    m_cameraKey.clear(); // the colours of its states
    updateCameraButton();
    if (m_model.text.isEmpty())
        return;
    // The colours of the text styles are in its document: it is built again, with the selection and the scroll.
    const int anchor = m_text->textCursor().anchor(), position = m_text->textCursor().position(); // numbers: a cursor
    const int scroll = m_text->verticalScrollBar()->value();                                        // follows the edits
    m_text->setModel(m_model);
    {
        const QSignalBlocker b(m_text);
        QTextCursor c(m_text->document());
        c.setPosition(anchor);
        c.setPosition(position, QTextCursor::KeepAnchor);
        m_text->setTextCursor(c);
    }
    m_text->verticalScrollBar()->setValue(scroll);
    klavogramMoved(); // the highlight of the part on the klavogram
}

void MainWindow::loadSettings()
{
    // The keys of the original's preset (FUN_0041ab08) with its effective defaults.
    const QSettings s;
    const QSignalBlocker b1(m_pause), b2(m_onlyText), b3(m_byPauses);
    m_pause->setValue(s.value(QStringLiteral("Pause"), 2000).toInt());
    m_onlyText->setChecked(s.value(QStringLiteral("TextOnly"), true).toBool());
    m_byPauses->setChecked(s.value(QStringLiteral("SplitOnEnter"), false).toBool());
    const QByteArray geometry = s.value(QStringLiteral("WindowGeometry")).toByteArray();
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
    } else if (s.contains(QStringLiteral("MainWinWidth"))) {
        // Taken over from the original.
        resize(s.value(QStringLiteral("MainWinWidth")).toInt(), s.value(QStringLiteral("MainWinHeight"), height()).toInt());
        if (s.contains(QStringLiteral("MainWinLeft")))
            move(s.value(QStringLiteral("MainWinLeft")).toInt(), s.value(QStringLiteral("MainWinTop")).toInt());
    }
    // Heights of the text and the klavogram (the graph takes the rest) - once the window is laid out: before it is
    // shown the panes have no size of their own, and the graph would fold for want of room. Width of the right panel.
    m_panes = {s.value(QStringLiteral("TextWinHeight"), 120).toInt(), s.value(QStringLiteral("KlavWinHeight"), 200).toInt(),
               s.value(QStringLiteral("GraphFolded"), false).toBool()};
    m_panesPending = true;
    if (isVisible())
        layOutPanes();
    const int rightWidth = s.value(QStringLiteral("RightPanelWidth"), 218).toInt();
    m_mainSplit->setSizes({std::max(100, width() - rightWidth - m_mainSplit->handleWidth()), rightWidth});
    m_keys->horizontalHeader()->resizeSection(0, s.value(QStringLiteral("DlitCol1Width"), 80).toInt());
    m_keys->horizontalHeader()->resizeSection(1, s.value(QStringLiteral("DlitCol2Width"), 80).toInt());
    m_fingers->setCurrentIndex(std::max(0, m_fingers->findText(s.value(QStringLiteral("FingerZonesName")).toString())));

    m_live->loadSettings();
    m_extra->loadSettings();
    m_input->loadSettings();

    static const bool shownByDefault[GraphWidget::SeriesCount] = {false, true, false, false, false, true, true, false};
    for (int i = 0; i < GraphWidget::SeriesCount; ++i)
        if (i != GraphWidget::Pause)
            m_graph->setSeriesVisible(i, s.value(QLatin1String(kSeriesKeys[i]), shownByDefault[i]).toBool());
    if (s.value(QLatin1String(kSeriesKeys[GraphWidget::Pause]), false).toBool())
        m_graph->setSeriesVisible(GraphWidget::Pause, true);
    GraphWidget::AxisSettings axis;
    axis.speedMin = s.value(QStringLiteral("SpeedYmin"), 0).toInt();
    axis.speedMax = s.value(QStringLiteral("SpeedYmax"), -1).toInt();
    axis.rhythmMin = s.value(QStringLiteral("RythmYmin"), 0).toInt();
    axis.rhythmMax = s.value(QStringLiteral("RythmYmax"), 100).toInt();
    axis.autoRound = s.value(QStringLiteral("AutoRound"), true).toBool();
    m_axisPanel->setSettings(axis);
    m_graph->setAxisSettings(axis);
    m_axisPanel->setLockY(s.value(QStringLiteral("FixedY"), false).toBool());
    const int mode = s.value(QStringLiteral("PrimaryGraph"), 0).toInt();
    m_graph->setMode(mode >= 0 && mode <= 2 ? GraphWidget::Mode(mode) : GraphWidget::SpeedMode);
    m_legend->setMinimized(s.value(QStringLiteral("LegendMinimized"), false).toBool());
    m_legendOpen = s.value(QStringLiteral("LegendVisible"), true).toBool();
    m_legend->setVisible(m_legendOpen && !m_graphFolded);
    updatePanelButtons();
    if (s.contains(QStringLiteral("LegendWinLeft"))) {
        m_legend->move(s.value(QStringLiteral("LegendWinLeft")).toInt(), s.value(QStringLiteral("LegendWinTop")).toInt());
        m_legendPlaced = true;
    }
}

void MainWindow::saveSettings() const
{
    QSettings s;
    s.setValue(QStringLiteral("Pause"), m_pause->value());
    s.setValue(QStringLiteral("TextOnly"), m_onlyText->isChecked());
    s.setValue(QStringLiteral("SplitOnEnter"), m_byPauses->isChecked());
    s.setValue(QStringLiteral("WindowGeometry"), saveGeometry());
    m_live->saveSettings();
    m_extra->saveSettings();
    m_input->saveSettings();
    s.setValue(QStringLiteral("TextWinHeight"), m_leftSplit->sizes().value(0));
    s.setValue(QStringLiteral("KlavWinHeight"), m_leftSplit->sizes().value(2));
    s.setValue(QStringLiteral("GraphFolded"), m_graphFolded); // the port's own: folded by hand
    s.setValue(QStringLiteral("RightPanelWidth"), m_mainSplit->sizes().value(1));
    s.setValue(QStringLiteral("DlitCol1Width"), m_keys->horizontalHeader()->sectionSize(0));
    s.setValue(QStringLiteral("DlitCol2Width"), m_keys->horizontalHeader()->sectionSize(1));
    s.setValue(QStringLiteral("FingerZonesName"), m_fingers->currentText());

    for (int i = 0; i < GraphWidget::SeriesCount; ++i)
        s.setValue(QLatin1String(kSeriesKeys[i]), m_graph->seriesVisible(i));
    const GraphWidget::AxisSettings &axis = m_graph->axisSettings();
    s.setValue(QStringLiteral("SpeedYmin"), axis.speedMin);
    s.setValue(QStringLiteral("SpeedYmax"), axis.speedMax);
    s.setValue(QStringLiteral("RythmYmin"), axis.rhythmMin);
    s.setValue(QStringLiteral("RythmYmax"), axis.rhythmMax);
    s.setValue(QStringLiteral("AutoRound"), axis.autoRound);
    s.setValue(QStringLiteral("FixedY"), m_graph->lockY());
    s.setValue(QStringLiteral("PrimaryGraph"), int(m_graph->mode()));
    s.setValue(QStringLiteral("LegendMinimized"), m_legend->minimized());
    s.setValue(QStringLiteral("LegendVisible"), m_legendOpen);
    s.setValue(QStringLiteral("LegendWinLeft"), m_legend->x());
    s.setValue(QStringLiteral("LegendWinTop"), m_legend->y());
}

void MainWindow::showSettings()
{
    SettingsDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    dialog.save();
    applySettings();
}

void MainWindow::applySettings()
{
    // FUN_00429bbc; the rows of the statistics list follow MainOption* in updateStats().
    const QSettings s;
    // The language (Form8, a preset): at once, every window.
    if (const QString language = Texts::currentLanguage(); language != m_language) {
        m_language = language;
        Texts::setLanguage(language);
    }
    const int textFont = std::clamp(s.value(QStringLiteral("TextFontSize"), 12).toInt(), 8, 24);
    m_text->setFontSize(textFont);
    m_input->setFontSize(textFont);
    m_tray->setVisible(s.value(QStringLiteral("MinimizeToTray"), false).toBool() && QSystemTrayIcon::isSystemTrayAvailable());
    m_klav->setFontSize(std::clamp(s.value(QStringLiteral("KlavogrFontSize"), 9).toInt(), 8, 24));
    updatePanesMinimum();
    m_keyDigits = std::clamp(s.value(QStringLiteral("DlitDigits"), 3).toInt(), 0, 3);
    m_live->setSpeedRange(s.value(QStringLiteral("opLoSpeed"), 200).toInt(), s.value(QStringLiteral("opHiSpeed"), 500).toInt());
    m_globalOnOff = s.value(QStringLiteral("GlobalOnOff"), true).toBool();
    m_globalClear = s.value(QStringLiteral("GlobalClear"), true).toBool();
    m_autoComments = s.value(QStringLiteral("AutoComments"), false).toBool();
    m_journalOn = s.value(QStringLiteral("JournalOn"), false).toBool();
    const bool stamping = s.value(QStringLiteral("StampRecording"), false).toBool();
    if (stamping != m_stamps->enabled()) {
        m_stamps->setEnabled(stamping);
        updateProof();
    }
    m_mainOptions.resize(MainStats::RowCount);
    for (int i = 0; i < MainStats::RowCount; ++i)
        m_mainOptions[i] = s.value(QStringLiteral("MainOption%1").arg(i), true).toBool();
    recalculate();
}

void MainWindow::showForm(const QString &name)
{
    if (name == QLatin1String("settings"))
        showSettings();
    else if (name == QLatin1String("extra"))
        showExtraStats();
    else if (name == QLatin1String("about"))
        AboutDialog(this).exec();
    else if (name == QLatin1String("input"))
        showTextInput();
    else if (name == QLatin1String("kbd"))
        editFingerZones();
    else if (name == QLatin1String("video"))
        showVideo();
    else if (name == QLatin1String("video-props"))
        videoProperties();
    else if (name.startsWith(QLatin1String("hist"))) {
        showHistograms();
        if (name == QLatin1String("hist-fingers"))
            m_hist->setRoot(Histograms::Node::AllFingers);
        if (name == QLatin1String("hist-extra")) {
            showExtraStats();
            m_hist->setRoot(Histograms::Node::Extra);
        }
    }
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    if (m_saving || !askToSave()) { // the tray's "Выход" while a save waits for its stamp: the save first
        e->ignore();
        return;
    }
    saveSettings();
    Presets::store(Presets::current()); // the preset follows what was changed while it was current
    e->accept();
    m_tray->hide();
    QApplication::quit(); // the tool windows do not keep the program running
}

bool MainWindow::askToSave(bool replacing)
{
    if (m_asking)
        return false;
    QScopedValueRollback<bool> guard(m_asking, true);
    QSettings settings;
    const QString key = replacing ? QStringLiteral("AskSaveOnReplace") : QStringLiteral("AskSaveOnExit");
    if (!m_unsaved || m_doc.records.isEmpty() || !settings.value(key, true).toBool())
        return true;
    if (isHidden())
        restoreFromTray();
    QMessageBox box(QMessageBox::Question, appTitle(),
                    replacing ? tr("Текущая запись будет заменена. Сохранить изменения?") : tr("Записи не сохранены. Сохранить их перед выходом?"),
                    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
    box.setDefaultButton(QMessageBox::Save);
    box.button(QMessageBox::Save)->setText(tr("Сохранить"));
    box.button(QMessageBox::Discard)->setText(tr("Не сохранять"));
    box.button(QMessageBox::Cancel)->setText(tr("Отмена"));
    auto *never = new QCheckBox(tr("Больше не спрашивать"), &box);
    box.setCheckBox(never);
    const int answer = box.exec();
    if (answer == QMessageBox::Cancel)
        return false;
    if (answer != QMessageBox::Discard && (answer != QMessageBox::Save || !saveDocument(false) || m_unsaved))
        return false;
    if (never->isChecked())
        settings.setValue(key, false);
    return true;
}

void MainWindow::updateProof()
{
    // Once per turn of the event loop: a stamp, an edit and a document may come together.
    if (m_proofPending)
        return;
    m_proofPending = true;
    QTimer::singleShot(0, this, [this] {
        m_proofPending = false;
        if (m_doc.stamps.isEmpty() && !m_stamps->enabled()) {
            m_proofButton->hide();
            placeCornerButtons();
            return;
        }
        Stamps::Report r = stampReport();
        // While recording, what came after the last stamp waits for the next one (in 10 s at most): not missing.
        // Only what was typed and filmed here: the unstamped tail of a file that was opened is not waiting for anything.
        const bool live = m_stamps->enabled() && m_capture->isChecked()
                          && r.records - r.pendingRecords >= m_stamps->ownRecordsFrom()
                          && r.packets - r.pendingPackets >= m_stamps->ownPacketsFrom();
        const int pendingRecords = live ? r.pendingRecords : 0, pendingPackets = live ? r.pendingPackets : 0;
        r.records -= pendingRecords;
        r.packets -= pendingPackets;
        if (r.status != Stamps::Report::Status::Broken && r.records > 0 && r.confirmed >= r.records
            && r.packetsStamped >= r.packets && r.voided == 0 && r.unknown == 0) {
            // A cosign on its way (a second or so) confirms the last part a second time.
            const int awaited = live ? m_stamps->cosignAwaitedFrom() : -1;
            const bool twice = r.confirmedTwice >= r.records || (awaited >= 0 && r.firstSingle >= awaited);
            r.status = twice ? Stamps::Report::Status::Confirmed : Stamps::Report::Status::Single;
        }
        // Short: the corner has room for little; the words are in the hint and the details.
        QString text, hint;
        QColor color = Look::colors().dimInk;
        // The records whose time is confirmed and the video under the stamps: the smaller part.
        qint64 percent = r.records ? qint64(r.confirmed) * 100 / r.records : 100;
        if (r.packets)
            percent = std::min(percent, qint64(r.packetsStamped) * 100 / r.packets);
        switch (r.status) {
        case Stamps::Report::Status::None:
            text = tr("Метки");
            hint = tr("Запись будет заверена метками времени");
            break;
        case Stamps::Report::Status::Confirmed:
            text = QStringLiteral("✓ 100 %");
            hint = tr("Запись заверена метками времени");
            if (pendingRecords || pendingPackets)
                hint += u'\n' + tr("Последнее набранное и снятое ждёт следующей метки");
            color = Look::colors().proofOk;
            break;
        case Stamps::Report::Status::Single:
            text = QStringLiteral("✓ 100 %");
            hint = tr("Запись заверена, но время %1 % записей подтвердила только одна служба времени (нужны две)")
                       .arg(std::max<qint64>(1, qint64(r.records - std::min(r.records, r.confirmedTwice)) * 100 / r.records));
            color = Look::colors().proofPartial;
            break;
        case Stamps::Report::Status::Partial:
            text = QStringLiteral("✓ %1 %").arg(std::min<qint64>(percent, 99)); // 100 % is for all of it
            hint = tr("Время подтверждено для %1 % записей").arg(r.records ? qint64(r.confirmed) * 100 / r.records : 0);
            if (r.packets)
                hint += u'\n' + tr("Видео под метками: %1 %").arg(qint64(r.packetsStamped) * 100 / r.packets);
            color = Look::colors().proofPartial;
            break;
        case Stamps::Report::Status::Broken:
            text = QStringLiteral("✗");
            hint = tr("Метки времени не сходятся с записью");
            color = Look::colors().proofBad;
            break;
        }
        if (!m_stamps->lastError().isEmpty()) {
            text += QStringLiteral(" !");
            hint += u'\n' + tr("Метку времени получить не удалось: %1").arg(m_stamps->lastError());
        }
        m_proofButton->setText(text);
        m_proofButton->setStyleSheet(proofStyle(color));
        m_proofButton->setToolTip(hint + u'\n' + tr("Подробнее — по щелчку"));
        m_proofButton->adjustSize();
        m_proofButton->show();
        placeCornerButtons();
    });
}

Stamps::Report MainWindow::stampReport() const
{
    // A block's first record: the dt the chain had (the normalization gives the first press 60 s).
    std::optional<quint32> firstDt;
    for (const KeyRecord &r : m_doc.records)
        if (r.isDown()) {
            firstDt = r.dtUs;
            break;
        }
    return Stamps::verify(Recalc::normalized(m_doc.records), m_doc.stamps, m_doc.stampCertificates, &m_clip,
                          DocTime::modelOffset(m_doc.records), firstDt, &m_stampCache);
}

void MainWindow::showProof()
{
    const Stamps::Report r = stampReport();
    const QLocale loc;
    const auto percent = [&](int part) { return r.records ? qint64(part) * 100 / r.records : 0; };
    QStringList lines;
    if (r.stamps == 0) {
        lines << tr("Меток времени пока нет: они ставятся во время набора.");
    } else {
        lines << tr("Меток времени: %1 (%2)").arg(r.stamps).arg(r.authorities.join(QStringLiteral(", ")));
        if (r.firstMs) {
            const QDateTime first = QDateTime::fromMSecsSinceEpoch(r.firstMs);
            const QDateTime last = QDateTime::fromMSecsSinceEpoch(r.lastMs);
            const auto time = [](const QDateTime &dt) { return dt.time().toString(QStringLiteral("HH:mm:ss")); };
            const auto dateTime = [&](const QDateTime &dt) {
                return loc.toString(dt.date(), QLocale::ShortFormat) + QLatin1Char(' ') + time(dt);
            };
            lines << tr("Набрано: %1 — %2")
                         .arg(dateTime(first), first.date() == last.date() ? time(last) : dateTime(last));
        }
        lines << tr("Записей: %1, под метками: %2").arg(r.records).arg(r.stamped);
        lines << tr("Время подтверждено: %1 (%2 %), расхождение до %3 с")
                     .arg(r.confirmed)
                     .arg(percent(r.confirmed))
                     .arg(loc.toString(r.driftMs / 1000.0, 'f', 1));
        lines << tr("Время подтвердили две службы: %1 (%2 %)").arg(r.confirmedTwice).arg(percent(r.confirmedTwice));
        if (r.packets)
            lines << tr("Видео: пакетов %1, под метками: %2 (%3 %)")
                         .arg(r.packets)
                         .arg(r.packetsStamped)
                         .arg(qint64(r.packetsStamped) * 100 / r.packets);
        if (r.packets && m_clip.shiftMs) // not under the stamps: whoever looks at the video should know it
            lines << tr("Видео сдвинуто вручную: %1 мс").arg(m_clip.shiftMs);
        if (r.packetsLate)
            lines << tr("Кадры позже своей метки: %1").arg(r.packetsLate);
        if (r.packetsGaps)
            lines << tr("Из видео вырезаны куски: %1").arg(r.packetsGaps);
        if (r.hiddenBeforeUs || r.hiddenAfterUs)
            lines << tr("Блок из записи, заверенной метками: до него скрыто %1 с, после — %2 с")
                         .arg(loc.toString(r.hiddenBeforeUs / 1e6, 'f', 1), loc.toString(r.hiddenAfterUs / 1e6, 'f', 1));
        if (r.voided)
            lines << tr("Изменено после записи: участков — %1").arg(r.voided);
        if (r.unknown)
            lines << tr("Меток версии, которую эта программа не проверяет: %1").arg(r.unknown);
        if (r.bad)
            lines << tr("Не сходятся с записью или подписью: меток — %1").arg(r.bad);
    }
    lines << tr("Искусственных нажатий (от программ): %1").arg(r.injected);
    if (!m_stamps->lastError().isEmpty())
        lines << QString() << tr("Последняя ошибка: %1").arg(m_stamps->lastError());
    QMessageBox box(QMessageBox::Information, appTitle(), lines.join(u'\n'), QMessageBox::Ok, this);
    box.setInformativeText(
        tr("Метки ставят службы времени DigiCert, Sectigo, GlobalSign, Certum, SwissSign и Microsoft: они "
           "подтверждают, что записи были набраны в это время и не менялись позже. Каждую метку ставят две службы "
           "сразу: подделать её не поможет украденный ключ одной из них. Наружу уходят только хэши, без вашего "
           "набранного текста. Включается в настройках."));
    box.exec();
}

void MainWindow::changeEvent(QEvent *e)
{
    QWidget::changeEvent(e);
    // Minimized with the tray icon on: the window leaves the task bar.
    if (e->type() == QEvent::WindowStateChange && isMinimized() && m_tray && m_tray->isVisible())
        QTimer::singleShot(0, this, &QWidget::hide);
}

void MainWindow::restoreFromTray()
{
    showNormal();
    raise();
    activateWindow();
}

void MainWindow::setTitle(const QString &document, bool journal)
{
    m_titleDocument = document;
    m_titleJournal = journal;
    updateTitle();
}

void MainWindow::updateTitle()
{
    // Qt has no application window of its own: the task bar shows the title of this one.
    QString title = (!m_capture || m_capture->isChecked() ? QStringLiteral("Ts: ON - ") : QStringLiteral("Ts: OFF - "))
                    + appTitle();
    if (!m_titleDocument.isEmpty())
        title += QStringLiteral(" - ") + (m_titleJournal ? tr("Журнал %1").arg(m_titleDocument) : m_titleDocument);
    setWindowTitle(title);
}

void MainWindow::hookFailed(const QString &reason, const QString &command)
{
    // Nothing can be recorded: "Ts: OFF", and the reason once (the hook may start by itself later).
    m_hookError = reason;
    m_hookCommand = command;
    m_capture->setChecked(false);
    showHookError();
}

void MainWindow::hookStarted()
{
    if (m_hookError.isEmpty())
        return;
    m_hookError.clear();
    m_capture->setChecked(true);
    if (m_hookErrorBox)
        m_hookErrorBox->close();
}

void MainWindow::showHookError()
{
    if (m_hookErrorBox) {
        m_hookErrorBox->raise();
        return;
    }
    if (m_hookCommand.isEmpty()) {
        auto *box = new QMessageBox(QMessageBox::Warning, appTitle(), m_hookError, QMessageBox::Ok, this);
        box->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_hookErrorBox = box;
    } else {
        // The command in one line and a button that copies it; the window stays until the hook starts.
        auto *dialog = new QDialog(this);
        dialog->setWindowTitle(appTitle());
        auto *icon = new QLabel(dialog);
        const int iconSize = style()->pixelMetric(QStyle::PM_MessageBoxIconSize, nullptr, dialog);
        icon->setPixmap(style()->standardIcon(QStyle::SP_MessageBoxInformation, nullptr, dialog).pixmap(iconSize));
        auto *text = new QLabel(m_hookError, dialog);
        text->setWordWrap(true);
        auto *command = new QLineEdit(m_hookCommand, dialog);
        command->setReadOnly(true);
        command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        command->setCursorPosition(0);
        command->setMinimumWidth(480);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
        auto *copy = buttons->addButton(tr("Скопировать команду"), QDialogButtonBox::ActionRole);
        copy->setDefault(true);
        connect(copy, &QPushButton::clicked, dialog, [this, copy] {
            QGuiApplication::clipboard()->setText(m_hookCommand);
            copy->setText(tr("Скопировано"));
        });
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        auto *grid = new QGridLayout(dialog);
        grid->addWidget(icon, 0, 0, Qt::AlignTop);
        grid->addWidget(text, 0, 1);
        grid->addWidget(command, 1, 1);
        grid->addWidget(buttons, 2, 0, 1, 2);
        grid->setHorizontalSpacing(12);
        m_hookErrorBox = dialog;
    }
    m_hookErrorBox->setAttribute(Qt::WA_DeleteOnClose);
    m_hookErrorBox->open();
}

void MainWindow::captureToggled(bool on)
{
    if (on && !m_hookError.isEmpty()) {
        // Switched on while the hook does not work: it stays off.
        const QSignalBlocker b(m_capture);
        m_capture->setChecked(false);
        showHookError();
        return;
    }
    m_tray->setToolTip(on ? QStringLiteral("Ts: ON") : QStringLiteral("Ts: OFF"));
    updateTitle();
    TaskbarMarker::set(this, on);
    const QIcon icon = QApplication::windowIcon();
    m_tray->setIcon(on ? icon : QIcon(icon.pixmap(32, 32, QIcon::Disabled)));
    // Switched off: the keys still held get their releases.
    if (!on && !m_opening && Recorder::appendReleases(m_doc.records) > 0) {
        m_unsaved = true;
        recalculate();
    }
    if (!m_opening)
        m_stamps->captureChanged(on);
#ifdef TS_HAVE_WEBCAM
    // Off: the camera stops. On: it waits for a key typed into this document (keyEvent).
    if (m_webcam && !on)
        m_webcam->setCapture(false);
    if (m_webcam)
        updateVideoMode();
#endif
    m_text->setFocus();
}

void MainWindow::showTextInput()
{
    m_input->show();
    m_input->raise();
    m_input->activateWindow();
}

void MainWindow::showHelpMenu()
{
    // The original's menu also had "Справка", its help site (fil.urikor.net), which is long gone: only "About" is left.
    AboutDialog(this).exec();
}

void MainWindow::selectPreset(const QString &name)
{
    // ComboBox1Select: the settings in use go to the preset they belong to, then the chosen one is read.
    saveSettings();
    Presets::store(Presets::current());
    Presets::load(name);
    Presets::setCurrent(name);
    loadSettings();
    applySettings();
}

void MainWindow::createPreset()
{
    // SpeedButton8Click: the settings in use under a new name.
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Создание нового пресета настроек"), tr("Название пресета"),
                                               QLineEdit::Normal, QString(), &ok);
    if (!ok || name.isEmpty())
        return;
    saveSettings();
    Presets::store(name);
    Presets::setCurrent(name);
    if (m_presets->findText(name) < 0)
        m_presets->addItem(name);
    m_presets->setCurrentText(name);
}

void MainWindow::deletePreset()
{
    const QString name = Presets::current();
    if (name.isEmpty())
        return;
    if (QMessageBox::question(this, tr("Удаление пресета"), tr("Вы действительно хотите удалить пресет?")) != QMessageBox::Yes)
        return;
    Presets::remove(name);
    m_presets->removeItem(m_presets->findText(name));
    if (m_presets->count() == 0) {
        Presets::setCurrent(QString());
        m_presets->setCurrentIndex(-1);
        return;
    }
    // The first of those left becomes current.
    m_presets->setCurrentIndex(0);
    Presets::setCurrent(m_presets->currentText());
    Presets::load(m_presets->currentText());
    loadSettings();
    applySettings();
}

bool MainWindow::acknowledgeCapture()
{
    QSettings settings;
    if (settings.value(QStringLiteral("CaptureNoticeSeen"), false).toBool())
        return true;
    QMessageBox notice(QMessageBox::Information, appTitle(),
                       tr("Программа записывает нажатия клавиш в других приложениях, в том числе при вводе паролей и личных сообщений."),
                       QMessageBox::Ok | QMessageBox::Cancel);
    notice.setInformativeText(tr("Перед вводом личных данных снимите флажок «Вкл». Если включён журнал, нажатия сохраняются на диске."));
    notice.button(QMessageBox::Ok)->setText(tr("Продолжить"));
    notice.button(QMessageBox::Cancel)->setText(tr("Выйти"));
    if (notice.exec() != QMessageBox::Ok)
        return false;
    settings.setValue(QStringLiteral("CaptureNoticeSeen"), true);
    return true;
}

void MainWindow::startCapture()
{
    m_hook.start(); // the webcam records from the first key (keyEvent)
    m_hookStarted = true;
#ifdef TS_HAVE_WEBCAM
    updateVideoMode(); // the camera opens to be ready for it
#endif
}

void MainWindow::offerFileAssociation()
{
    using FileAssociation::State;
    const State state = FileAssociation::tsfState();
    if (state == State::Unsupported || state == State::Ours)
        return;
    if (state == State::Moved) { // it was this program: the new place, without asking
        FileAssociation::associateTsf();
        return;
    }
    QSettings settings;
    if (settings.value(QStringLiteral("TsfAssociationAsked"), false).toBool())
        return;
    settings.setValue(QStringLiteral("TsfAssociationAsked"), true);
    QString text = tr("Открывать записи набора (файлы .tsf) в этой программе двойным щелчком?");
    if (state != State::None)
        text += QStringLiteral("\n\n") + tr("Сейчас они открываются в другой программе.");
    if (QMessageBox::question(this, appTitle(), text) != QMessageBox::Yes)
        return;
    if (!FileAssociation::associateTsf()) {
        QMessageBox::warning(this, appTitle(), tr("Не удалось назначить программу для файлов .tsf."));
        return;
    }
    if (FileAssociation::tsfState() == State::Overridden)
        QMessageBox::information(
            this, appTitle(),
            tr("Система запомнила для файлов .tsf другую программу, и сменить её может только пользователь: щёлкните "
               "по файлу .tsf правой кнопкой, «Открыть с помощью» → «Выбрать другое приложение», выберите Typing "
               "statistics и отметьте «Всегда использовать это приложение»."));
}

void MainWindow::normalizeRecords()
{
    // Editing works on the records the text was built from (the original normalizes them in place). The first
    // press gets 60 s: the clip's time follows (re/webcam.md).
    // Keys recorded since the last rebuild (tick() waits for the window) are not in the model yet: it is built now, or
    // they would be lost. The model's records only grow at the end, so the indexes the caller took from it still hold.
    if (m_needRecalc) {
        m_needRecalc = false;
        const int scroll = m_text->verticalScrollBar()->value(); // the text only grows at the end: the view stays
        recalculate();
        m_text->verticalScrollBar()->setValue(scroll);
    }
    m_clip.moveOrigin(DocTime::modelOffset(m_doc.records));
    m_doc.records = m_model.records;
    m_docEndUs = DocTime::end(m_doc.records);
    syncWebcamClock();
    keepRoomForRecording();
    m_stampCache.clear(); // the records replaced: the checks of the stamps are done anew
    m_stamps->attach(&m_doc); // the same normalized records, the chain built anew
}

void MainWindow::beginEdit()
{
    normalizeRecords();
    for (int i = 0; i < m_doc.records.size(); ++i)
        m_doc.records[i].tag = quint32(i + 1);
    m_undo = m_doc.records;
    m_undoStamps = m_doc.stamps;
    m_undoOriginUs = m_clip.originUs;
}

void MainWindow::endEdit()
{
    // The stamps follow their records; those whose records changed are voided (re/stamps.md).
    Stamps::follow(m_doc.stamps, m_undo, m_doc.records);
    // The clip follows the time of the first record: an edit changes it, the times after it stay.
    if (!m_doc.records.isEmpty()) {
        const int old = int(m_doc.records[0].tag) - 1;
        if (old >= 0 && old < m_undo.size())
            m_clip.moveOrigin(DocTime::of(m_undo, old) - DocTime::of(m_doc.records, 0));
    }
    m_docEndUs = DocTime::end(m_doc.records);
    syncWebcamClock();
    m_stampCache.clear(); // the records replaced: the checks of the stamps are done anew
    m_stamps->attach(&m_doc);
    m_unsaved = true;
    recalculate();
    updateProof();
}

void MainWindow::keepRoomForRecording()
{
    // Recording goes on into this vector, on the hook's time: room for a while, so that the next key
    // does not reallocate the whole recording (milliseconds at half a million records). The room
    // survives the copies of editing: a copy of a vector with reserved room keeps it.
    m_doc.records.reserve(m_doc.records.size() + std::max<qsizetype>(m_doc.records.size() / 2, 4096));
}

void MainWindow::selectionChanged()
{
    m_klav->scrollToPosition(m_text->selectionStart());
    updateStats();
    klavogramMoved();
    updateSelectionButtons();
}

void MainWindow::updateSelectionButtons()
{
    // "Удалить" and "Сохранить блок" act on the selection (Enabled = False in the DFM).
    const bool selected = m_text->selectionLength() != 0;
    m_deleteButton->setEnabled(selected);
    m_blockButton->setEnabled(selected);
}

void MainWindow::deleteSelection()
{
    const auto [from, to] = Editing::recordRange(m_model, m_text->selectionStart(), m_text->selectionLength());
    if (to == 0)
        return;
    beginEdit();
    Editing::deleteRange(m_doc.records, from, to);
    endEdit();
}

void MainWindow::removeNonText()
{
    const auto [b, e] = Stats::range(m_model, m_text->selectionStart(), m_text->selectionLength(), m_byPauses->isChecked());
    beginEdit();
    Editing::removeNonText(m_doc.records, m_model.recordOfElement(b), m_model.recordOfElement(e));
    endEdit();
}

void MainWindow::convertLayout()
{
    // ConvCurLayout 0x429e80: the selection as if it was typed in the layout active now.
    const auto [from, to] = Editing::recordRange(m_model, m_text->selectionStart(), m_text->selectionLength());
    if (to == 0)
        return;
    beginEdit(); // the original's record range keeps the copy for "Отменить"
    Editing::convertLayout(m_doc.records, from, to, m_toUnicode, KeyboardHook::capsLock());
    KeyboardHook::clearDeadKey();
    endEdit();
}

void MainWindow::undo()
{
    // One level: the records before the last deletion and the current ones change places.
    if (m_undo.isEmpty())
        return;
    normalizeRecords();
    m_doc.records.swap(m_undo);
    m_doc.stamps.swap(m_undoStamps);
    std::swap(m_clip.originUs, m_undoOriginUs);
    m_docEndUs = DocTime::end(m_doc.records);
    syncWebcamClock();
    m_unsaved = true;
    keepRoomForRecording();
    m_stampCache.clear(); // the records replaced: the checks of the stamps are done anew
    m_stamps->attach(&m_doc);
    recalculate();
    updateProof();
}

void MainWindow::editLabel(int record)
{
    normalizeRecords();
    askLabel(record);
}

void MainWindow::askLabel(int record)
{
    if (record < 0 || record >= m_doc.records.size())
        return;
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("Текстовая метка"), tr("Текст метки"), QLineEdit::Normal,
                                               m_doc.records[record].comment, &ok);
    if (ok) {
        m_doc.records[record].comment = text;
        m_unsaved = true;
    }
    const int scroll = m_text->verticalScrollBar()->value();
    recalculate();
    m_text->verticalScrollBar()->setValue(scroll);
}

void MainWindow::mark()
{
    const int start = m_text->selectionStart();
    const int from = m_model.recordAt(start), to = m_model.recordAt(start + m_text->selectionLength());
    if (from >= to) {
        editLabel(from); // no selection: the comment at the cursor
        return;
    }
    normalizeRecords();
    const int label = Editing::markRange(m_doc.records, from, to);
    m_unsaved = true;
    if (label > 0) {
        askLabel(label);
        return;
    }
    const int scroll = m_text->verticalScrollBar()->value();
    recalculate();
    m_text->verticalScrollBar()->setValue(scroll);
}

void MainWindow::removeLabel(int record)
{
    normalizeRecords();
    Editing::removeLabel(m_doc.records, record);
    m_unsaved = true;
    const int scroll = m_text->verticalScrollBar()->value();
    recalculate();
    m_text->verticalScrollBar()->setValue(scroll);
}

void MainWindow::copy(int kind)
{
    const auto [b, e] = Stats::range(m_model, m_text->selectionStart(), m_text->selectionLength(), m_byPauses->isChecked());
    QString text;
    if (kind == 2) {
        const QSettings s;
        Editing::TagOptions opt;
        opt.color = s.value(QStringLiteral("CopyBlock1"), true).toBool();
        opt.strike = s.value(QStringLiteral("CopyBlock2"), true).toBool();
        opt.colorNext = s.value(QStringLiteral("CopyBlock3"), true).toBool();
        text = Editing::copyTagged(m_model, b, e, opt);
    } else {
        text = Editing::copyText(m_model, b, e, kind == 1);
    }
    QApplication::clipboard()->setText(text.replace(QLatin1Char('\r'), QLatin1Char('\n')));
}

void MainWindow::textHovered(int textPos, const QPoint &globalPos)
{
    // Memo4MouseMove: the pause at a fragment separator, the label of marked text.
    m_labelRecord = -1;
    QString hint;
    if (textPos >= 0 && textPos < m_model.text.size() && m_model.size() > 0) {
        if (m_model.text.at(textPos) == QChar(0x2021)) {
            const int e = m_model.elementAt(textPos);
            if (e > 0 && e < m_model.size() && !m_model.klav.isEmpty()) {
                const int last = int(m_model.klav.size()) - 1;
                const qint64 gap = m_model.klav[std::min(m_model.klavOfElement(e), last)].t
                                   - m_model.klav[std::min(m_model.klavOfElement(e - 1), last)].t;
                hint = formatFixed(double(kExtMilli * gap), 3, QLocale()) + QLatin1Char(' ') + Texts::units().ms;
            }
        } else {
            const int r = m_model.recordAt(textPos);
            if (r < m_model.records.size()) {
                const int start = Editing::labelStart(m_model.records, r);
                if (start >= 0) {
                    m_labelRecord = start;
                    hint = m_model.records[start].comment;
                } else if (!m_model.records[r].comment.isEmpty()) {
                    m_labelRecord = r;
                }
            }
        }
    }
    if (hint.isEmpty())
        QToolTip::hideText();
    else
        QToolTip::showText(globalPos, hint, m_text);
}

void MainWindow::showTextMenu(const QPoint &globalPos)
{
    const int label = m_labelRecord;
    QMenu menu(this);
    if (m_text->selectionLength() != 0) {
        menu.addAction(tr("Удалить"), this, &MainWindow::deleteSelection);
        menu.addAction(tr("Пометить"), this, &MainWindow::mark);
    }
    if (label >= 0) {
        menu.addAction(tr("Редактировать метку"), this, [this, label] { editLabel(label); });
        menu.addAction(tr("Удалить метку"), this, [this, label] { removeLabel(label); });
    }
    menu.addAction(tr("Копировать"), this, [this] { copy(0); });
    menu.addAction(tr("Копировать без ошибок"), this, [this] { copy(1); });
    menu.addAction(tr("Копировать с тегами"), this, [this] { copy(2); });
    menu.exec(globalPos);
}

void MainWindow::keyEvent(const HookEvent &e)
{
    RecorderSettings s;
    s.capture = m_capture->isChecked();
    s.globalOnOff = m_globalOnOff;
    s.globalClear = m_globalClear;
    s.autoComments = m_autoComments;
    s.splitMs = m_pause->value();
    s.byPauses = m_byPauses->isChecked();
    s.liveVisible = m_live->isVisible();
    Recorder::Context c;
    // Typing into the program's own windows is not recorded - except the text input window, which is
    // there to be typed into (its Esc and F2 are commands, though).
    // The window is the one of the moment of the key when the hook tells it (Windows: the hook thread does
    // not wait for us, and the user may have switched windows since).
    const quint32 vk = (e.flags >> 16) & 0xFF;
    bool own = false, input = false;
    if (e.window != 0) {
        own = e.ownWindow;
        input = m_input->internalWinId() != 0 && quint64(m_input->internalWinId()) == e.window;
    } else {
        const QWidget *active = QApplication::activeWindow();
        own = active != nullptr;
        input = active == m_input;
    }
    c.ownWindow = own && (!input || vk == 0x1B || vk == 0x71);
    const quint64 window = e.window;
    c.foregroundWindow = [window] { return window != 0 ? window : KeyboardHook::foregroundWindow(); };
    c.comment = [window] {
        // Date and time as the system writes them, then the title of the window typed into.
        const QLocale system = QLocale::system();
        const QDateTime now = QDateTime::currentDateTime();
        return system.toString(now.date(), QLocale::ShortFormat) + QLatin1Char(' ')
               + now.time().toString(QStringLiteral("H:mm:ss")) + QLatin1Char(' ')
               + (window != 0 ? KeyboardHook::windowTitle(window) : KeyboardHook::foregroundTitle());
    };

    const Recorder::Outcome out = m_recorder.handle(e, s, c, m_doc.records);
    if (out.recorded)
        m_docEndUs += m_doc.records.last().dtUs;
    syncWebcamClock(); // the timer moves with every event
    if (out.setCapture)
        m_capture->setChecked(*out.setCapture);
    if (out.clear)
        QTimer::singleShot(0, this, &MainWindow::requestClear);
    if (out.toggleLive)
        m_live->setVisible(!m_live->isVisible());
    if (out.liveChanged)
        m_livePending = true;
    if (out.liveReset)
        m_liveTicks = 10; // shown at the next tick
    if (out.recorded) {
        m_unsaved = true;
        m_stamps->recordsAdded();
        if (m_journalOn && !m_journal.append(m_doc.records.last()) && !m_journalFailed) {
            m_journalFailed = true; // said once
            auto *box = new QMessageBox(QMessageBox::Warning, appTitle(),
                                        tr("Не удалось записать журнал %1").arg(m_journal.path()), QMessageBox::Ok, this);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open(); // not exec(): this is the hook
        }
        m_needRecalc = true;
        m_lastKey.start();
#ifdef TS_HAVE_WEBCAM
        // The camera records what is typed into this document: from its first key (a document only opened to be looked
        // at does not open the camera). It takes a moment to start: the first keys may come before the first frame.
        if (m_webcam && m_capture->isChecked() && !m_cameraStopped && !m_webcam->isRecording())
            m_webcam->setCapture(true);
#endif
    }
}

void MainWindow::tick()
{
    // The text is rebuilt when the user comes back to the window (Timer1Timer).
    if (m_needRecalc && (isActiveWindow() || (m_input->isActiveWindow() && m_lastKey.elapsed() > 800))) {
        m_needRecalc = false;
        recalculate();
        m_text->moveCursor(QTextCursor::End);
    }
    // The running statistics are shown at most twice a second.
    if (m_livePending && ++m_liveTicks >= 5) {
        m_livePending = false;
        m_liveTicks = 0;
        m_live->setStats(m_recorder.live());
    }
}

void MainWindow::showLiveStats()
{
    // ShowOpStat: shows the window (the Ctrl+Alt+O hotkey toggles it).
    m_live->show();
    m_live->raise();
}

void MainWindow::resizeEvent(QResizeEvent *e)
{
    QWidget::resizeEvent(e);
    // A smaller window takes the height from the graph first (it stretches): below its least the text and the
    // klavogram give way instead - the graph folds only by hand.
    if (!m_panesPending && !m_graphFolded && m_leftSplit->sizes().value(1) < kGraphMinHeight) {
        const QList<int> sizes = m_leftSplit->sizes();
        fitGraph(sizes.value(0), sizes.value(2));
    }
    updateKeyList(); // the list holds another number of rows
    m_legend->keepInside();
    m_axisPanel->keepInside();
}

void MainWindow::layOutPanes()
{
    m_panesPending = false;
    const QList<int> sizes = m_leftSplit->sizes();
    const int total = sizes.value(0) + sizes.value(1) + sizes.value(2);
    const int textMin = m_text->minimumHeight(), klavMin = m_klav->minimumSizeHint().height();
    int text = std::max(textMin, m_panes.text), klav = std::max(klavMin, m_panes.klav);
    if (m_panes.graphFolded) {
        const int bar = m_graphScroll->sizeHint().height();
        m_leftSplit->setSizes({text, bar, std::max(klavMin, total - text - bar)});
    } else {
        fitGraph(text, klav);
    }
    graphPaneResized();
}

// The left column holds the text, the graph shown and the klavogram at their least (the klavogram's grows with its font).
void MainWindow::updatePanesMinimum()
{
    m_leftSplit->setMinimumHeight(m_text->minimumHeight() + kGraphMinHeight + m_klav->minimumSizeHint().height()
                                  + 2 * m_leftSplit->handleWidth());
}

// The panes with the text and the klavogram as tall as asked; on a smaller window they give way, so that the graph keeps
// the least it is shown at (graphPaneResized folds it below).
void MainWindow::fitGraph(int text, int klav)
{
    const QList<int> sizes = m_leftSplit->sizes();
    const int total = sizes.value(0) + sizes.value(1) + sizes.value(2);
    const int textMin = m_text->minimumHeight(), klavMin = m_klav->minimumSizeHint().height();
    const int room = total - kGraphMinHeight;
    if (text + klav > room) {
        const int both = std::max(textMin + klavMin, room);
        text = std::clamp(int(qint64(both) * text / (text + klav)), textMin, std::max(textMin, both - klavMin));
        klav = std::max(klavMin, both - text);
    }
    m_leftSplit->setSizes({text, std::max(kGraphMinHeight, total - text - klav), klav});
}

void MainWindow::showEvent(QShowEvent *e)
{
    QWidget::showEvent(e);
    TaskbarMarker::set(this, m_capture->isChecked()); // the window may have got its button only now
    if (m_panesPending)
        layOutPanes();
    if (!m_legendPlaced) {
        // Over the top left corner of the graph, next to the axis.
        m_legendPlaced = true;
        m_legend->move(32, m_graph->mapTo(this, QPoint(0, 0)).y());
    }
    m_legend->keepInside();
}

// The theme and the time stamps in the right corner of the toolbar.
void MainWindow::placeCornerButtons()
{
    // Right-aligned in the toolbar, or as if it was as wide as they need right of its controls.
    int width = m_themeButton->parentWidget()->width();
    width = std::max(width, m_cornerLeft + (m_proofButton->isVisibleTo(m_themeButton->parentWidget())
                                                ? m_proofButton->width() + kCornerGap
                                                : 0)
                                + m_themeButton->width() + kCornerMargin);
    if (m_cameraButton)
        width = std::max(width, m_cornerLeft + m_cameraButton->width() + kCornerMargin);
    m_themeButton->move(width - m_themeButton->width() - kCornerMargin, 4);
    m_proofButton->move(m_themeButton->x() - m_proofButton->width() - kCornerGap, 4);
    if (m_cameraButton) // the lower row, right-aligned with the theme
        m_cameraButton->move(m_themeButton->geometry().right() + 1 - m_cameraButton->width(), 28);
}

bool MainWindow::eventFilter(QObject *o, QEvent *e)
{
    if (m_themeButton && o == m_themeButton->parentWidget() && e->type() == QEvent::Resize)
        placeCornerButtons();
    // The wheel over the graph moves its scroll bar by a small step.
    if (o == m_graph && e->type() == QEvent::Wheel) {
        const int delta = static_cast<QWheelEvent *>(e)->angleDelta().y();
        if (delta)
            m_graphScroll->setValue(m_graphScroll->value() + (delta > 0 ? -1 : 1) * m_graphScroll->singleStep());
        return true;
    }
    if (o == m_newPresetButton && e->type() == QEvent::MouseButtonPress
        && static_cast<QMouseEvent *>(e)->button() == Qt::RightButton) {
        deletePreset();
        return true;
    }
    // The right button on "create a layout" deletes the current one.
    if (o == m_newZonesButton && e->type() == QEvent::MouseButtonPress
        && static_cast<QMouseEvent *>(e)->button() == Qt::RightButton) {
        deleteFingerZones();
        return true;
    }
    return QWidget::eventFilter(o, e);
}

MainWindow::TableBuilder MainWindow::tableBuilder(bool chart) const
{
    // Only immutable Qt containers and translated labels cross the thread boundary.
    if (chart) {
        const QString ms = QStringLiteral(", ") + Texts::units().ms;
        const QStringList headers{tr("Клавиша"), tr("Пауза") + ms, tr("Длительность") + ms};
        return [headers, klav = m_model.klav, names = m_model.keyNames] {
            TableExport::Table table;
            table.header = headers;
            // Match formatFixed(ms, 3) without allocating and parsing two strings per key.
            auto number = [](std::optional<double> ms) -> QVariant {
                if (!ms)
                    return {};
                const Ext scaled = extFloor(extFabs(Ext(*ms)) * Ext(1000) + Ext(0.5));
                if (scaled > Ext(9007199254740992.0))
                    return formatFixed(*ms, 3, QLocale::c()).toDouble();
                return double(scaled) / (*ms < 0 ? -1000.0 : 1000.0);
            };
            const auto presses = KeyList::presses(klav, names);
            table.rows.reserve(presses.size());
            for (const auto &row : presses)
                table.rows.append({row.key, number(row.pause), number(row.duration)});
            return table;
        };
    }
    const bool averages = m_extra->averages();
    QStringList headers{tr("Текст"), tr("Скорость")};
    if (averages)
        headers << tr("Кол-во");
    return [headers, averages, rows = m_extra->rows()] {
        TableExport::Table table;
        table.header = headers;
        table.rows.reserve(rows.size());
        for (const ExtraStats::Row &row : rows) {
            QVariantList cells{row.text, double(qRound(double(row.speed) * 100.0)) / 100.0};
            if (averages)
                cells << row.value;
            table.rows.append(cells);
        }
        return table;
    };
}

void MainWindow::exportTable(bool chart)
{
    if (m_exportProgress) {
        m_exportProgress->raise();
        return;
    }
    if (chart ? m_model.klav.isEmpty() : m_extra->rows().isEmpty())
        return;
    auto build = tableBuilder(chart);
    QString filter;
    QString path = QFileDialog::getSaveFileName(this, {}, QFileInfo(m_path).path(),
                                                QStringLiteral("Excel (*.xlsx);;CSV (*.csv)"), &filter);
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().isEmpty())
        path += filter.contains(QLatin1String("csv")) ? QStringLiteral(".csv") : QStringLiteral(".xlsx");
    startExport(path, chart, std::move(build), [path] { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); });
}

void MainWindow::startExport(const QString &path, bool chart, TableBuilder build, std::function<void()> onSuccess)
{
    auto *progress = new QProgressDialog(tr("Экспорт таблицы…"), tr("Отмена"), 0, 0, this);
    m_exportProgress = progress;
    progress->setWindowTitle(appTitle());
    progress->setAutoReset(false);
    progress->setMinimumDuration(300);
    progress->setValue(0);
    struct Result {
        std::atomic_bool cancelled{false};
        std::atomic_bool saved{false};
    };
    auto result = std::make_shared<Result>();
    connect(progress, &QProgressDialog::canceled, this, [result] { result->cancelled = true; });
    connect(progress, &QDialog::rejected, this, [result] { result->cancelled = true; });
    auto *thread = QThread::create([path, chart, build = std::move(build), locale = QLocale(), result] {
        try {
            const auto table = build();
            result->saved = TableExport::write(path, table, chart, locale, &result->cancelled);
        } catch (const std::bad_alloc &) {
            result->saved = false;
        }
    });
    thread->setParent(this); // QThread::create joins on destruction, including on application exit
    connect(thread, &QThread::finished, this, [this, thread, progress, result, path, onSuccess = std::move(onSuccess)] {
        thread->deleteLater();
        progress->reset();
        progress->deleteLater();
        m_exportProgress = nullptr;
        if (result->cancelled)
            return;
        if (result->saved)
            onSuccess();
        else
            QMessageBox::warning(this, appTitle(), tr("Не удалось сохранить файл %1").arg(path));
    });
    thread->start();
}

void MainWindow::zonesChanged()
{
    m_klav->setZones(m_schemes.zones(m_fingers->currentText()));
    updateExtraStats();
    updateHistograms();
}

void MainWindow::editFingerZones()
{
    // SpeedButton2Click: the editor works on the current layout, which is stored afterwards.
    const QString name = m_fingers->currentText();
    FingerZonesDialog dialog(name, m_schemes.zones(name), this);
    dialog.exec();
    if (dialog.zones().readOnly())
        return;
    m_schemes.store(name, dialog.zones());
    zonesChanged();
}

void MainWindow::createFingerZones()
{
    // SpeedButton9Click: the current layout under a new name.
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Создание расстановки пальцев"), tr("Название расстановки"),
                                               QLineEdit::Normal, QString(), &ok);
    if (!ok || name.isEmpty() || m_fingers->findText(name) >= 0)
        return;
    FingerZones zones = m_schemes.zones(m_fingers->currentText());
    zones.setReadOnly(false);
    m_schemes.store(name, zones);
    m_fingers->addItem(name);
    m_fingers->setCurrentText(name);
}

void MainWindow::deleteFingerZones()
{
    if (m_fingers->currentIndex() <= 0) {
        QMessageBox::warning(this, tr("Ошибка удаления расстановки"), tr("Стандартную расстановку удалить нельзя"));
        return;
    }
    if (QMessageBox::question(this, tr("Удаление расстановки пальцев"), tr("Вы действительно хотите удалить расстановку?"))
        != QMessageBox::Yes)
        return;
    m_schemes.remove(m_fingers->currentText());
    m_fingers->removeItem(m_fingers->currentIndex());
    m_fingers->setCurrentIndex(0);
}

void MainWindow::createGraphPanels()
{
    m_legend = new LegendPanel(m_graph, this);
    m_axisPanel = new AxisPanel(this);
    m_axisPanel->move(121, 121);
    connect(m_legend, &FloatingPanel::closed, this, [this] {
        m_legendOpen = false;
        updatePanelButtons();
    });
    connect(m_axisPanel, &FloatingPanel::closed, this, &MainWindow::updatePanelButtons);

    connect(m_graph, &GraphWidget::viewChanged, this, &MainWindow::graphMoved);
    connect(m_graph, &GraphWidget::axisMenuRequested, this, &MainWindow::showAxisMenu);
    connect(m_graph, &GraphWidget::autoLimitsChanged, this, [this] { m_axisPanel->setAutoLimits(m_graph->autoLimits()); });
    connect(m_graph, &GraphWidget::elementClicked, this, &MainWindow::scrollKlavogramToElement);
    connect(m_graph, &GraphWidget::klavogramSpanRequested, this, [this](int element) {
        // The klavogram is zoomed to span from its first element to the one under the mouse.
        const float from = float(kExtMilli * drawTimeOfElement(m_graph->klavogramFrom()));
        const float span = float(kExtMilli * (drawTimeOfElement(element) - 100)) - from;
        m_klav->setZoom(span > 0.01f ? float(m_klav->width()) / span : 300.0f);
        klavogramMoved();
    });
    connect(m_graphScroll, &QScrollBar::valueChanged, this, [this](int value) {
        if (m_graphFolded) {
            m_klav->setScrollMs(float(value)); // ScrollBar1Scroll: milliseconds of the klavogram
            klavogramMoved();
            return;
        }
        m_graph->setScrollValue(value);
        graphMoved();
    });
    connect(m_axisPanel, &AxisPanel::settingsChanged, this, [this] {
        m_graph->setAxisSettings(m_axisPanel->settings());
        klavogramMoved();
    });
    connect(m_axisPanel, &AxisPanel::lockYChanged, m_graph, &GraphWidget::setLockY);
}

void MainWindow::scrollKlavogramToElement(int element)
{
    // The klavogram starts at the element (FUN_004050cc).
    m_klav->setScrollMs(float(kExtMilli * (drawTimeOfElement(element) - 100)));
    klavogramMoved();
}

void MainWindow::showAxisPanel()
{
    m_axisPanel->show();
    m_axisPanel->raise();
    m_axisPanel->keepInside();
    updatePanelButtons();
}

void MainWindow::showLegend()
{
    m_legendOpen = true;
    if (!m_graphFolded) { // the folded graph shows it once it is unfolded
        m_legend->show();
        m_legend->raise();
        m_legend->keepInside();
    }
    updatePanelButtons();
}

void MainWindow::updatePanelButtons()
{
    m_axisButton->setEnabled(!m_axisPanel->isVisibleTo(this));
    m_legendButton->setEnabled(!m_legendOpen);
}

void MainWindow::showAxisMenu(const QPoint &globalPos)
{
    QMenu menu(this);
    if (!m_axisPanel->isVisibleTo(this))
        menu.addAction(tr("Настройка оси Y"), this, &MainWindow::showAxisPanel);
    if (!m_legendOpen)
        menu.addAction(tr("Показать легенду"), this, &MainWindow::showLegend);
    menu.addSeparator();
    const QString modes[] = {tr("Скорость"), tr("Ритмичность"), tr("Гистограмма")};
    for (int i = 0; i < 3; ++i) {
        QAction *a = menu.addAction(modes[i], this, [this, i] { m_graph->setMode(GraphWidget::Mode(i)); });
        a->setCheckable(true);
        a->setChecked(m_graph->mode() == i);
    }
    menu.exec(globalPos);
}

qint64 MainWindow::drawTimeOfElement(int element) const
{
    if (m_model.klav.isEmpty())
        return 0;
    const int k = m_model.klavOfElement(element);
    return k < m_model.klav.size() ? m_model.klav[k].tDraw : m_model.klav.last().tDraw;
}

void MainWindow::graphPaneResized()
{
    // Panel1CanResize.
    const QList<int> sizes = m_leftSplit->sizes();
    const int pane = sizes.value(1), bar = m_graphScroll->sizeHint().height();
    if (pane < kGraphMinHeight) {
        if (!m_graphFolded) {
            m_graphFolded = true;
            m_graph->hide();
            m_legend->hide();
            m_axisPanel->hide();
            updatePanelButtons();
        }
        if (pane != bar) // only the scroll bar is left; the klavogram takes the rest
            m_leftSplit->setSizes({sizes.value(0), bar, sizes.value(2) + pane - bar});
    } else if (m_graphFolded) {
        m_graphFolded = false;
        m_graph->show();
        m_legend->setVisible(m_legendOpen);
    }
    klavogramMoved();
}

void MainWindow::syncGraphScrollBar()
{
    if (m_graphFolded) {
        // FUN_0040687c for the folded graph: the scroll bar spans the klavogram in milliseconds.
        const float zoom = m_klav->zoom();
        const float page = float(m_klav->width()) / zoom;
        const float left = float(-m_klav->width()) / (zoom * 4.0f);
        const qint64 last = m_model.klav.isEmpty() ? 0 : m_model.klav.last().tDraw;
        const float end = std::max(0.0f, float(kExtMilli * last) + left);
        const QSignalBlocker blocker(m_graphScroll);
        m_graphScroll->setRange(int(3.0f * left), std::max(int(3.0f * left), int(end + page) - int(page)));
        m_graphScroll->setSingleStep(std::max(1, int(0.05f * page)));
        m_graphScroll->setPageStep(int(page));
        m_graphScroll->setValue(int(m_klav->scrollMs()));
        return;
    }
    const GraphWidget::ScrollParams s = m_graph->scrollParams();
    const QSignalBlocker blocker(m_graphScroll);
    m_graphScroll->setRange(s.min, std::max(s.min, s.max));
    m_graphScroll->setSingleStep(s.singleStep);
    m_graphScroll->setPageStep(s.pageStep);
    m_graphScroll->setValue(s.value);
}

void MainWindow::graphMoved()
{
    // The part shown on the klavogram is kept in sight: the klavogram follows the graph.
    if (m_graph->pullKlavogramRange())
        m_klav->setScrollMs(float(kExtMilli * drawTimeOfElement(m_graph->klavogramFrom())));
    klavogramMoved();
}

void MainWindow::klavogramMoved()
{
    // The part of the text that is on the klavogram is highlighted there and on the graph (FUN_00424e64).
    const auto [first, last] = m_klav->visibleRecords();
    const int from = m_model.elementOfKlav(first), to = m_model.elementOfKlav(last);
    m_text->setVisibleRange(m_model.positionOfElement(from), m_model.positionOfElement(to));
    m_graph->setKlavogramRange(from, to);
    syncGraphScrollBar();
    updateKeyList();
    updateVideo();
}

RecalcOptions MainWindow::options() const
{
    RecalcOptions opt;
    opt.splitMs = m_pause->value();
    opt.onlyText = m_onlyText->isChecked();
    opt.byPauses = m_byPauses->isChecked();
    opt.keyNames = m_doc.platform;
    return opt;
}

void MainWindow::recalculate()
{
    m_model = Recalc::run(m_doc.records, options());
    m_text->setModel(m_model);
    m_klav->setModel(&m_model);
    m_graph->setModel(&m_model);
    m_saveButton->setEnabled(!m_doc.records.isEmpty());
    updateSelectionButtons(); // the new text has no selection, and setModel() does not signal it
    updateStats();
    klavogramMoved();
}

void MainWindow::updateStats()
{
    updateMainStats();
    updateExtraStats();
    updateHistograms();
}

void MainWindow::updateMainStats()
{
    const RecalcOptions opt = options();
    const QLocale loc;
    const auto [b, e] = Stats::range(m_model, m_text->selectionStart(), m_text->selectionLength(), opt.byPauses);
    const QStringList names = Texts::statsRowNames();
    const QStringList values = m_model.size() ? Stats::format(Stats::compute(m_model, b, e, opt.splitMs, opt.byPauses), loc, Texts::units())
                                              : QStringList();
    QVector<QStringList> rows;
    for (int i = 0; i < names.size(); ++i)
        if (m_mainOptions.value(i, true))
            rows.append({names[i], values.value(i)});
    setRows(m_stats, rows);
    // The list is as tall as its rows plus one (FUN_00429bbc); the key list gets the rest.
    const int height = m_stats->horizontalHeader()->height() + 2 * m_stats->frameWidth()
                       + int(rows.size() + 1) * m_stats->verticalHeader()->defaultSectionSize();
    if (m_stats->height() != height) {
        m_stats->setFixedHeight(height);
        updateKeyList();
    }
}

void MainWindow::updateHistograms()
{
    if (!m_hist || !m_hist->isVisible())
        return;
    const auto [b, e] = Stats::range(m_model, m_text->selectionStart(), m_text->selectionLength(), m_byPauses->isChecked());
    Histograms::Source source;
    source.model = &m_model;
    std::tie(source.recBegin, source.recEnd) = Histograms::recordRange(m_model, b, e);
    source.splitUs = quint32(m_pause->value()) * 1000;
    source.zones = m_schemes.zones(m_fingers->currentText());
    if (m_histLabelsSerial != m_model.serial) {
        m_histLabels = Histograms::labelsFromRecords(m_model.records, m_model.keyNames);
        m_histLabelsSerial = m_model.serial;
    }
    source.label = m_histLabels;
    source.names = Texts::histogramNames();
    m_hist->setSource(source);
}

void MainWindow::showHistograms()
{
    m_hist->show();
    m_hist->raise();
    m_hist->activateWindow();
}

void MainWindow::updateExtraStats()
{
    // The extra statistics are about the same part of the text as the main ones.
    if (!m_extra || !m_extra->isVisible())
        return;
    const auto [b, e] = Stats::range(m_model, m_text->selectionStart(), m_text->selectionLength(), m_byPauses->isChecked());
    const FingerZones zones = m_schemes.zones(m_fingers->currentText());
    if (m_extraFingersSerial != m_model.serial || !(m_extraFingersZones == zones)) {
        m_extraFingers = fingerSeries(m_model, zones);
        m_extraFingersSerial = m_model.serial;
        m_extraFingersZones = zones;
    }
    m_extra->setSource(&m_model, m_extraFingers, b, e);
}

void MainWindow::showExtraStats()
{
    m_extra->show();
    m_extra->raise();
    m_extra->activateWindow();
}

void MainWindow::updateKeyList()
{
    if (!m_keys)
        return;
    const auto [from, to] = m_klav->visibleSpanUs();
    // As many rows as fit in the list.
    const int limit = std::max(1, m_keys->viewport()->height() / m_keys->verticalHeader()->defaultSectionSize());
    QVector<QStringList> rows;
    for (const KeyListRow &row : KeyList::rows(m_model.klav, QLocale(), from, to, limit, m_keyDigits, m_model.keyNames))
        rows.append({row.pause, row.duration, row.key});
    setRows(m_keys, rows);
}

void MainWindow::setDocument(TsfDocument doc, const QString &title, bool damaged)
{
    // Keep ownership of the loaded buffers when reserving room for subsequent keys.
    m_doc = std::move(doc);
    m_unsaved = false;
    m_undoStamps.clear();
    // The webcam's clip lives apart from the document (its bytes are written when saving).
    m_clip = MediaClip();
    if (!m_doc.webcam.isEmpty() && !MediaClip::parse(m_doc.webcam, m_clip))
        m_clip = MediaClip();
    m_doc.webcam.clear();
    m_docEndUs = DocTime::end(m_doc.records);
#ifdef TS_HAVE_WEBCAM
    if (m_webcam) {
        // Another document (opened, cleared): the camera waits until it is typed into.
        m_webcam->setCapture(false);
        m_cameraStopped = false;
        m_webcam->setClip(&m_clip);
        m_video->setClip(&m_clip);
        syncWebcamClock();
        updateVideoMode();
    }
#endif
    keepRoomForRecording();
    m_stampCache.clear(); // the records replaced: the checks of the stamps are done anew
    m_stamps->attach(&m_doc, true);
    setTitle(title);
    m_damaged->setVisible(damaged);
    m_damaged->raise();
    recalculate();
    updateProof();
}

bool MainWindow::openFile(const QString &path)
{
    if (m_saving) {
        // A file from the Finder (QFileOpenEvent) while a save waits for its stamp: opened once the save is done.
        QTimer::singleShot(200, this, [this, path] { openFile(path); });
        return false;
    }
    if (!askToSave(true))
        return false;
    const QString name = QFileInfo(path).fileName();
    if (Journal::isJournal(path)) {
        TsfDocument doc;
        m_journal.close(); // the journal being written may be the one to read
        if (!Journal::read(path, doc.records)) {
            QMessageBox::warning(this, appTitle(), tr("Не удалось открыть файл %1").arg(path));
            return false;
        }
        m_path.clear(); // a journal is saved as a new .tsf
        m_loaded = false;
        m_undo.clear();
        m_clean = true;
        doc.platform = currentKeyPlatform(); // a journal is written here
        setDocument(std::move(doc), name, false);
        setTitle(name, true);
        return true;
    }
    TsfDocument doc;
    const Tsf::ReadError err = Tsf::read(path, doc);
    if (err == Tsf::ReadError::CannotOpen) {
        QMessageBox::warning(this, appTitle(), tr("Не удалось открыть файл %1").arg(path));
        return false;
    }
    if (err == Tsf::ReadError::NewerVersion)
        QMessageBox::warning(this, appTitle(), tr("Этот файл создан в более поздней версии программы."));
    m_path = path;
    m_loaded = true;
    m_undo.clear();
    m_clean = doc.signed_ && doc.signatureValid;
    if (!doc.fingerZonesName.isEmpty()) {
        // The finger layout of the file: an equal one that is already known, or a new one (LoadTsf).
        const QString scheme = m_schemes.adopt(doc.fingerZonesName, FingerZones::fromStrings(doc.fingers));
        if (m_fingers->findText(scheme) < 0)
            m_fingers->addItem(scheme);
        m_fingers->setCurrentText(scheme);
    }
    // LoadTsf: an opened file is looked at, not added to - recording is switched off ("Вкл").
    // Opening a journal (0x42abcc) leaves it as it is.
    m_opening = true;
    m_capture->setChecked(false);
    m_opening = false;
    const bool damaged = doc.signed_ && !doc.signatureValid;
    setDocument(std::move(doc), name, damaged);
    return true;
}

void MainWindow::open()
{
    const QString path = QFileDialog::getOpenFileName(
        this, {}, QFileInfo(m_path).path(),
        QStringLiteral("Typing statistics files (*.tsf);;Typing statistics journals (*.tsj)"));
    if (!path.isEmpty())
        openFile(path);
}

void MainWindow::openJournal()
{
    // This month's journal, as the original's button does.
    const QString path = JournalWriter(AppPaths::dataDir()).path();
    if (QFileInfo::exists(path))
        openFile(path);
    else
        QMessageBox::information(this, appTitle(), tr("Журнала за этот месяц нет: %1").arg(path));
}

void MainWindow::save()
{
    saveDocument(false);
}

TsfDocument MainWindow::documentForSave(bool block, int *revealed, const StampRecorder::Cover *cover, bool *hasPreroll) const
{
    if (hasPreroll)
        *hasPreroll = false;
    TsfDocument doc = m_doc;
    if (cover && !block) {
        doc.records.resize(cover->records);
        doc.stamps.resize(cover->stamps);
    }
    if (revealed)
        *revealed = 0;
    if (block) {
        // The records of the selection; nothing selected - all of them.
        auto [from, to] = Editing::recordRange(m_model, m_text->selectionStart(), m_text->selectionLength());
        // All of the recording, with the keys the model may not have yet (the stamps taken since are on them). The
        // normalization only grows at the end, so the model's indexes hold in it.
        const KeyRecords records = Recalc::normalized(m_doc.records);
        // The block starts at a press: releases before it are dropped by the normalization anyway (and its stamps
        // must find the records they hashed).
        while (to != 0 && from < to && records[from].isUp())
            ++from;
        doc.records = to == 0 ? records : records.mid(from, to - from);
        doc.attachedVideo.clear();
        // The webcam's clip of the same time (re/webcam.md, "Сохранить блок"): the records are the normalized ones.
        QList<int> kept;
        if (!m_clip.isEmpty()) {
            const qint64 offset = DocTime::modelOffset(m_doc.records);
            MediaClip clip = m_clip;
            if (to == 0) {
                clip.moveOrigin(offset);
            } else if (from < to) {
                clip = m_clip.cut(DocTime::of(records, from) + offset, DocTime::of(records, to - 1) + offset, &kept);
                clip.moveOrigin(-qint64(records[from].dtUs));
            }
            if (hasPreroll)
                *hasPreroll = std::any_of(clip.packets.cbegin(), clip.packets.cend(),
                                         [&](const MediaPacket &p) { return p.ptsUs < clip.startUs; });
            doc.webcam = clip.isEmpty() ? QByteArray() : clip.serialize();
        }
        // A part keeps the stamps of what it holds: the rest of the recording as hidden parts (re/stamps.md).
        if (to != 0) {
            std::optional<quint32> firstDt;
            for (const KeyRecord &r : m_doc.records)
                if (r.isDown()) {
                    firstDt = r.dtUs;
                    break;
                }
            doc.stamps = Stamps::extract(m_doc.stamps, records, &m_clip, from, to, kept, revealed, firstDt);
            if (doc.stamps.isEmpty())
                doc.stampCertificates.clear();
        }
    } else if (!m_clip.isEmpty()) {
        if (cover && cover->packets < m_clip.packets.size()) {
            MediaClip clip = m_clip;
            clip.packets.resize(cover->packets);
            doc.webcam = clip.serialize();
        } else {
            doc.webcam = m_clip.serialize();
        }
    }
    // The finger layout goes into the file unless it is the built-in one.
    doc.fingerZonesName.clear();
    doc.fingers.clear();
    if (m_fingers->currentIndex() > 0) {
        doc.fingerZonesName = m_fingers->currentText();
        doc.fingers = m_schemes.zones(m_fingers->currentText()).toStrings();
    }
    return doc;
}

std::optional<StampRecorder::Cover> MainWindow::stampForSave()
{
    // The authorities answer in about a second; six of them failing one after another would take half a minute.
    std::optional<bool> ok;
    QEventLoop loop;
    const QMetaObject::Connection c = connect(m_stamps, &StampRecorder::flushed, &loop, [&](bool done) {
        ok = done;
        loop.quit();
    });
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    m_stamps->flush();
    if (!ok) {
        // The windows wait with it (keys typed elsewhere are still recorded); clear() and closing too (m_saving).
        QApplication::setOverrideCursor(Qt::WaitCursor);
        setEnabled(false);
        m_input->setEnabled(true); // Form9: what is typed there is recorded, so it is shown too (a window can be)
        m_saving = true;
        loop.exec();
        m_saving = false;
        setEnabled(true);
        QApplication::restoreOverrideCursor();
    }
    disconnect(c);
    if (!ok || !*ok)
        return std::nullopt; // saved as it is: the stamps hold less of it
    return m_stamps->cover();
}

bool MainWindow::saveDocument(bool block)
{
    // SaveTsf: the properties first. A loaded file keeps its author and date; a new recording and a
    // block get the author from the settings and the current time.
    QSettings settings;
    const bool fresh = !m_loaded || block;
    FilePropertiesDialog properties(this);
    if (fresh)
        properties.setProperties(settings.value(QStringLiteral("UserName")).toString(), nowString(), QString(), false);
    else
        properties.setProperties(m_doc.author, m_doc.date, m_doc.comment, true);
    if (properties.exec() != QDialog::Accepted)
        return false;
    QString path = QFileDialog::getSaveFileName(this, {}, m_path, QStringLiteral("Typing statistics files (*.tsf)"));
    if (path.isEmpty())
        return false;
    if (QFileInfo(path).suffix().isEmpty())
        path += QStringLiteral(".tsf");

    std::optional<StampRecorder::Cover> cover;
    if (!block && m_stamps->enabled())
        cover = stampForSave();
    int revealed = 0;
    bool hasPreroll = false;
    TsfDocument doc = documentForSave(block, &revealed, cover ? &*cover : nullptr, &hasPreroll);
    if (hasPreroll && QMessageBox::question(this, appTitle(),
            tr("Для воспроизведения начала блока файл сохранит часть видео или звука до выделения. При экспорте в WebM эта часть тоже попадёт в файл. Сохранить блок?"),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return false;
    // Stamps of the old chain (v1) hash their records in a row: the block carries the records around it as they are.
    if (block && revealed > 0
        && QMessageBox::question(this, appTitle(),
                                 tr("Чтобы блок сохранил метки времени, в файл попадут скрыто (без показа и статистики) "
                                    "соседние нажатия записи: %1. Сохранить метки?")
                                     .arg(revealed))
               != QMessageBox::Yes) {
        doc.stamps.clear();
        doc.stampCertificates.clear();
    }
    doc.author = properties.author();
    doc.date = properties.date();
    doc.comment = properties.description();
    if (!m_loaded && doc.author != settings.value(QStringLiteral("UserName")).toString())
        settings.setValue(QStringLiteral("UserName"), doc.author);
    // A recording made here or loaded with a valid signature is signed (g_fileClean).
    if (!Tsf::write(path, doc, m_clean)) {
        QMessageBox::warning(this, appTitle(), tr("Не удалось сохранить файл %1").arg(path));
        return false;
    }
    if (block)
        return true;
    // The recording goes on as it is (with what came after the stamp of the save).
    const KeyRecords records = m_doc.records;
    const QList<Stamp> stamps = m_doc.stamps;
    const QList<QByteArray> certificates = m_doc.stampCertificates;
    m_doc = doc;
    m_doc.records = records;
    m_doc.stamps = stamps;
    m_doc.stampCertificates = certificates;
    m_doc.webcam.clear();
    m_path = path;
    m_loaded = true;
    m_unsaved = doc.records.size() < m_doc.records.size(); // typed while the stamp was on its way
    setTitle(QFileInfo(path).fileName());
    return true;
}

void MainWindow::requestClear()
{
    if (!m_saving && askToSave(true))
        clear();
}

void MainWindow::clear()
{
    if (m_saving) // the hotkey while a save waits for its stamp
        return;
    m_path.clear();
    m_clean = true;
    m_loaded = false;
    m_undo.clear();
    m_needRecalc = false;
    m_capture->setChecked(true);
    m_input->clear();
    TsfDocument fresh;
    fresh.platform = currentKeyPlatform(); // recorded here
    setDocument(std::move(fresh), {}, false);
}

// --- the webcam (re/webcam.md) ---

void MainWindow::stopCamera(bool stop)
{
    // Stopped: what was recorded stays in the document as it is (its packets are flushed as with "Выкл"); the keys
    // typed after it have no video. Continued: at once while the capture is on (the document is being typed into),
    // else from the next key.
    m_cameraStopped = stop;
#ifdef TS_HAVE_WEBCAM
    if (stop)
        m_webcam->setCapture(false);
    else if (m_capture->isChecked() && !m_doc.records.isEmpty())
        m_webcam->setCapture(true);
    updateVideoMode();
#endif
}

void MainWindow::syncWebcamClock()
{
#ifdef TS_HAVE_WEBCAM
    if (m_webcam)
        m_webcam->setClock(m_docEndUs, m_recorder.timerUs());
#endif
}

void MainWindow::showVideo()
{
#ifdef TS_HAVE_WEBCAM
    m_video->show();
    m_video->raise();
    updateVideoMode();
#endif
}

void MainWindow::videoProperties()
{
#ifdef TS_HAVE_WEBCAM
    VideoPropertiesDialog dialog(this);
    const WebcamRecorder::Settings old = m_webcam->settings();
    dialog.setSettings(old);
    dialog.setShiftMs(m_clip.shiftMs, !m_clip.isEmpty());
    // The picture of the camera chosen while the dialog is open (while recording - of the recording itself). The
    // camera opened for it records nothing: the recorder waits.
    const bool recording = m_webcam->isRecording();
    const bool capturing = m_webcam->isCapturing();
    if (!recording)
        m_webcam->setCapture(false);
    auto preview = [this, &dialog, recording] {
        if (recording)
            return;
        WebcamRecorder::Settings s = dialog.settings();
        s.video = true;
        s.audio = false;
        dialog.setPreviewMessage(tr("Камера включается…"));
        m_webcam->setSettings(s);
    };
    connect(&dialog, &VideoPropertiesDialog::cameraChanged, &dialog, preview);
    connect(m_webcam, &WebcamRecorder::picture, &dialog, &VideoPropertiesDialog::setPicture);
    connect(m_webcam, &WebcamRecorder::failed, &dialog, &VideoPropertiesDialog::setPreviewMessage);
    if (recording && !old.video)
        dialog.setPreviewMessage(tr("Идёт запись без камеры"));
    preview();
    m_webcam->setPreview(true);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    m_webcam->setPreview(false);
    const WebcamRecorder::Settings s = accepted ? dialog.settings() : old;
    if (accepted) {
        s.save();
        m_cameraError.clear();
    }
    if (accepted || !recording)
        m_webcam->setSettings(s);
    if (!recording)
        m_webcam->setCapture(capturing); // typed into already: recording goes on with what was chosen
    if (!accepted) {
        updateVideoMode();
        return;
    }
    if (!m_clip.isEmpty() && dialog.shiftMs() != m_clip.shiftMs) {
        m_clip.shiftMs = dialog.shiftMs();
        m_unsaved = true;
        m_video->setClip(&m_clip);
    }
    updateVideoMode();
#endif
}

void MainWindow::updateVideoMode()
{
#ifdef TS_HAVE_WEBCAM
    // What the camera records while it records into this document; the document's frames otherwise. The camera is
    // not opened just to be looked at here (its picture to place it is in "Свойства камеры").
    const bool live = m_webcam->isRecording() && m_webcam->settings().video;
    // Ready for the first key: the camera and the microphone are open while they would record one (the camera takes
    // up to a second to start).
    m_webcam->setArmed(m_hookStarted && m_capture->isChecked() && !m_cameraStopped);
    m_video->setLive(live);
    m_video->setRecording(m_webcam->isRecording());
    m_webcam->setPreview(live && m_video->isVisible());
    if (!live) {
        const WebcamRecorder::Settings &s = m_webcam->settings();
        m_video->setMessage(!m_clip.isEmpty() ? QString()
                            : s.video     ? tr("В этой записи нет видео.\nКамера начнёт запись с первой клавиши.")
                                          : tr("В этой записи нет видео.\nЗапись камеры включается в меню её кнопки (▾)."));
        updateVideo();
    }
    updateCameraButton();
#endif
}

void MainWindow::updateCameraButton()
{
#ifdef TS_HAVE_WEBCAM
    if (!m_cameraButton)
        return;
    // Recording: red, the length so far; a document with video: green, its length; else the camera alone (wider than
    // its icon), disabled-looking when it is not to record - a click then opens the menu, there is no video to show.
    const WebcamRecorder::Settings &s = m_webcam->settings();
    const bool recording = m_webcam->isRecording();
    const Look::Colors &c = Look::colors();
    QColor color = s.video || s.audio ? c.ink : m_cameraButton->palette().color(QPalette::Disabled, QPalette::ButtonText);
    QString text, hint;
    if (recording || !m_clip.isEmpty()) {
        const qint64 secs = m_clip.isEmpty() ? 0 : std::max<qint64>(0, (m_clip.lastUs() - m_clip.firstUs()) / 1000000);
        text = QStringLiteral("%1:%2").arg(secs / 60).arg(secs % 60, 2, 10, QLatin1Char('0'));
    }
    if (recording) {
        color = c.proofBad;
        hint = s.video ? tr("Камера записывает набор") : tr("Микрофон записывает набор");
    } else if (!m_clip.isEmpty()) {
        color = c.proofOk;
        hint = tr("В записи есть видео (%1)").arg(text);
    } else if (m_cameraStopped && (s.video || s.audio)) {
        hint = tr("Запись камеры остановлена: ▾ — продолжить");
    } else if (s.video || s.audio) {
        hint = s.video ? tr("Камера начнёт запись с первой клавиши") : tr("Запись звука начнётся с первой клавиши");
    } else {
        hint = tr("Запись камеры выключена");
    }
    if (m_webcam->isArmed() && !recording && (s.video || s.audio))
        hint += u'\n' + tr("Выбранные устройства включаются заранее, чтобы сохранить начало набора.");
    if (!m_cameraError.isEmpty() && (s.video || s.audio))
        hint += u'\n' + m_cameraError;
    hint += u'\n' + (text.isEmpty() ? tr("Щелчок — что записывать") : tr("Щелчок — видео, ▾ — что записывать"));
    // Only what changed: a style sheet is costly, and this comes with every packet.
    const QString key = text + color.name() + (recording ? u'r' : u'-');
    if (key != m_cameraKey) {
        m_cameraKey = key;
        m_cameraButton->setText(text);
        m_cameraButton->setToolButtonStyle(text.isEmpty() ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
        m_cameraButton->setPopupMode(text.isEmpty() ? QToolButton::InstantPopup : QToolButton::MenuButtonPopup);
        m_cameraButton->setMinimumWidth(text.isEmpty() ? kCameraIdleWidth : 0);
        m_cameraButton->setIcon(cameraIcon(color, recording && s.video));
        m_cameraButton->setStyleSheet(proofStyle(color));
        m_cameraButton->adjustSize();
        placeCornerButtons();
    }
    m_cameraButton->setToolTip(hint);
#endif
}

void MainWindow::updateVideo()
{
#ifdef TS_HAVE_WEBCAM
    if (m_video && m_video->isVisible() && !m_video->isLive()) {
        m_videoShownUs = m_videoAtUs.value_or(klavogramDocTimeUs());
        const auto [from, to] = videoSpan();
        m_video->setSpan(from, to);
        m_video->showTime(m_videoShownUs);
    }
#endif
}

std::pair<qint64, qint64> MainWindow::videoSpan() const
{
    qint64 from = 0, to = 0;
    bool any = false;
    if (!m_model.klav.isEmpty()) {
        const qint64 offset = DocTime::modelOffset(m_doc.records);
        from = m_model.klav.first().t + offset;
        to = m_model.klav.last().t + offset;
        any = true;
    }
    if (!m_clip.isEmpty()) {
        from = any ? std::min(from, m_clip.firstUs()) : m_clip.firstUs();
        to = any ? std::max(to, m_clip.lastUs()) : m_clip.lastUs();
    }
    return {from, std::max(from, to)};
}

void MainWindow::seekVideo(qint64 docUs)
{
#ifdef TS_HAVE_WEBCAM
    m_videoAtUs = docUs;
    scrollKlavogramToDocTime(docUs);
    updateVideo(); // when the klavogram did not move
    m_videoAtUs.reset();
    if (m_playTimer->isActive()) {
        m_playFromUs = docUs;
        m_video->startSound(docUs);
        m_video->feedSound(docUs);
        m_playClock.start();
    }
#else
    Q_UNUSED(docUs);
#endif
}

qint64 MainWindow::klavogramDocTimeUs() const
{
    // The drawing time of the left edge as real time (in a squeezed pause: just before the fragment after it).
    const qint64 drawUs = qint64(std::trunc(m_klav->scrollMs())) * 1000;
    qint64 us = drawUs;
    if (!m_model.klav.isEmpty()) {
        auto it = std::lower_bound(m_model.klav.begin(), m_model.klav.end(), drawUs,
                                   [](const KlavRecord &r, qint64 t) { return r.tDraw < t; });
        if (it == m_model.klav.end())
            --it;
        us = drawUs - it->tDraw + it->t;
    }
    return us + DocTime::modelOffset(m_doc.records);
}

void MainWindow::scrollKlavogramToDocTime(qint64 docUs)
{
    const QVector<KlavRecord> &klav = m_model.klav;
    if (klav.isEmpty())
        return;
    const qint64 t = docUs - DocTime::modelOffset(m_doc.records);
    auto it = std::upper_bound(klav.begin(), klav.end(), t, [](qint64 v, const KlavRecord &r) { return v < r.t; });
    qint64 draw;
    if (it == klav.begin()) {
        draw = klav.front().tDraw - (klav.front().t - t);
    } else {
        draw = (it - 1)->tDraw + (t - (it - 1)->t);
        if (it != klav.end())
            draw = std::min(draw, it->tDraw); // a squeezed pause waits at the next fragment
    }
    m_klav->setScrollMs(float(draw) / 1000.0f);
    klavogramMoved();
}

void MainWindow::playVideo(bool play)
{
    if (!m_playTimer)
        return;
#ifdef TS_HAVE_WEBCAM
    if (!play) {
        m_playTimer->stop();
        m_video->stopSound();
        return;
    }
    // From where the video stands (after seeking into a squeezed pause it is not the klavogram's edge); from the start
    // when it stands at the end.
    m_playFromUs = m_videoShownUs;
    constexpr qint64 kAtEndUs = 250000; // the slider at its end, the last frame of a playback
    if (const auto [from, to] = videoSpan(); m_playFromUs >= to - kAtEndUs || m_playFromUs < from)
        m_playFromUs = from;
    m_video->startSound(m_playFromUs);
    m_video->feedSound(m_playFromUs);
    m_playClock.start();
    m_playTimer->start();
#else
    Q_UNUSED(play);
#endif
}

void MainWindow::saveVideo()
{
#ifdef TS_HAVE_WEBCAM
    if (m_clip.isEmpty())
        return;
    QString path = QFileDialog::getSaveFileName(this, {}, QFileInfo(m_path).completeBaseName(),
                                                QStringLiteral("WebM (*.webm)"));
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().isEmpty())
        path += QStringLiteral(".webm");
    QSaveFile f(path); // a failure (a full disk) is told, and leaves no part of a file
    f.setDirectWriteFallback(true); // as Tsf::write
    const QByteArray bytes = Webm::write(m_clip);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit())
        QMessageBox::warning(this, appTitle(), tr("Не удалось сохранить файл %1").arg(path));
#endif
}

void MainWindow::playTick()
{
    const qint64 now = m_playFromUs + m_playClock.nsecsElapsed() / 1000;
    const qint64 end = videoSpan().second;
    if (now > end) {
        m_playTimer->stop();
#ifdef TS_HAVE_WEBCAM
        m_video->setPlaying(false);
        m_video->stopSound();
        // Stopped at the very end (the slider too): ▶ starts it again from the beginning.
        m_videoAtUs = end;
        scrollKlavogramToDocTime(end);
        updateVideo();
        m_videoAtUs.reset();
#endif
        return;
    }
    m_videoAtUs = now;
    scrollKlavogramToDocTime(now);
    updateVideo(); // in a squeezed pause the klavogram stands still
    m_videoAtUs.reset();
#ifdef TS_HAVE_WEBCAM
    m_video->feedSound(now);
#endif
}
