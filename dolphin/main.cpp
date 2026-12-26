#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>
#include "../ui_kit.h"

static bool launch(QString program, QStringList paths)
{
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    const auto bin = QCoreApplication::applicationDirPath();
    auto plugins = QDir::cleanPath(bin + "/../lib/pt-dolphin");
    const QFileInfo plugin(plugins + "/generic/libpt-dolphin-hooks.so");
    if (!plugin.isFile() || !plugin.isReadable()) {
        QMessageBox::warning(nullptr, "KDE PowerToys",
                             pt::tr("Модуль недоступний: %1. Перевстановіть KDE PowerToys.",
                                    "Cannot read hook plugin: %1. Reinstall KDE PowerToys.").arg(plugin.filePath()));
        return false;
    }
    const QString executable = QStandardPaths::findExecutable(program);
    if (executable.isEmpty()) {
        QMessageBox::warning(nullptr, "KDE PowerToys",
                             pt::tr("Встановіть %1 і перевірте PATH.", "Install %1 and check PATH.").arg(program));
        return false;
    }
    const QString existingPluginPath = env.value("QT_PLUGIN_PATH");
    if (!existingPluginPath.isEmpty()) plugins += ':' + existingPluginPath;
    env.insert("QT_PLUGIN_PATH", plugins);
    env.insert("PT_DOLPHIN_BIN", bin);
    child.setProcessEnvironment(env);
    child.setProgram(executable);
    QStringList args{"-plugin", "ptdolphinhooks"};
    if (program == "dolphin") args << "--new-window";
    if (!paths.isEmpty()) args << "--" << paths;
    child.setArguments(args);
    if (child.startDetached()) return true;
    QMessageBox::warning(nullptr, program, child.errorString());
    return false;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName("pt-dolphin");
    app.setDesktopFileName("local.kde-powertoys");
    app.setWindowIcon(QIcon::fromTheme("system-file-manager"));
    pt::applyModernStyle(app);
    auto paths = app.arguments().mid(1);
    if (paths.value(0) == "--dolphin" || paths.value(0) == "--gwenview") {
        const auto program = paths.takeFirst().mid(2);
        return launch(program, paths) ? 0 : 1;
    }

    QWidget window;
    window.setWindowTitle(pt::tr("Розширення Dolphin і Gwenview · KDE PowerToys",
                                 "Dolphin & Gwenview Hooks · KDE PowerToys"));
    window.setProperty("ptRoot", true);
    auto *layout = new QVBoxLayout(&window);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(12);
    layout->addWidget(pt::makeHeader("system-file-manager",
        pt::tr("Розширення Dolphin і Gwenview", "Dolphin & Gwenview Hooks"), {}));

    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    layout->addWidget(scroll, 1);
    auto *options = new QWidget;
    auto *body = new QVBoxLayout(options);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(layout->spacing());

    auto *help = new QLabel(pt::tr(
        "Відкрийте програму кнопкою внизу або через пункт «Dolphin (PowerToys)» чи «Gwenview (PowerToys)» у меню програм. У звичайних вікнах розширення не діють.",
        "Use the buttons below or choose “Dolphin (PowerToys)” or “Gwenview (PowerToys)” in the app menu. Regular windows are unaffected."));
    help->setWordWrap(true);
    body->addWidget(help);

    QSettings settings("KDEPowerToys", "kde-powertoys");

    const auto save = [&window](const QString &key, bool checked) {
        QSettings prefs("KDEPowerToys", "kde-powertoys");
        prefs.setValue(key, checked);
        prefs.sync();
        if (prefs.status() != QSettings::NoError)
            QMessageBox::warning(&window, "KDE PowerToys",
                pt::tr("Не вдалося зберегти налаштування у файлі %1.",
                       "Could not save settings to %1.").arg(prefs.fileName()));
    };

    auto *masterCard = pt::makeCard();
    auto *ml = new QHBoxLayout(masterCard);
    ml->setContentsMargins(14, 10, 14, 10);
    auto *master = new QCheckBox(pt::tr("Увімкнути розширення", "Enable hooks"));
    auto mf = master->font();
    mf.setBold(true);
    master->setFont(mf);
    master->setChecked(settings.value("dolphin/enabled", true).toBool());
    ml->addWidget(master);
    body->addWidget(masterCard);

    auto *listCard = pt::makeCard();
    auto *fl = new QVBoxLayout(listCard);
    fl->setContentsMargins(14, 12, 14, 12);
    fl->setSpacing(10);

    auto addOption = [&](const QString &key, const QString &keycap, const QString &label, const QString &desc) {
        auto *row = new QHBoxLayout;
        row->setSpacing(10);
        auto *box = new QCheckBox(label);
        auto bf = box->font();
        bf.setBold(true);
        box->setFont(bf);
        box->setChecked(settings.value(key, true).toBool());
        box->setAccessibleDescription(keycap + ". " + desc);
        auto *col = new QVBoxLayout;
        col->setSpacing(2);
        col->addWidget(box);
        auto *sub = new QLabel(desc);
        sub->setWordWrap(true);
        col->addWidget(sub);
        row->addLayout(col, 1);
        row->addWidget(pt::makeBadge(keycap), 0, Qt::AlignTop);
        fl->addLayout(row);
        QObject::connect(box, &QCheckBox::toggled, &window, [save, key](bool checked) {
            save(key, checked);
        });
    };

    const auto space = pt::tr("Пробіл", "Space");
    addOption("dolphin/preview", space,
              pt::tr("Швидкий перегляд", "Quick Look"),
              pt::tr("Переглядайте вибраний файл у Dolphin. Увімкніть швидкий перегляд у PowerToys.",
                     "Preview the selected file in Dolphin. Requires Quick Look to be enabled in PowerToys."));
    addOption("dolphin/drag", space,
              pt::tr("Під час перетягування", "Drag preview"),
              pt::tr("Переглядайте файл, не відпускаючи кнопку миші. Також потрібен швидкий перегляд.",
                     "Preview a file while dragging it in Dolphin. Also requires Quick Look."));
    addOption("dolphin/paste", "Ctrl+V",
              pt::tr("Вставити як PNG", "Paste as PNG"),
              pt::tr("Зберігайте зображення з буфера обміну як новий PNG-файл у поточній теці Dolphin.",
                     "Save the clipboard image as a new PNG in the current Dolphin folder."));
    addOption("dolphin/scrub", pt::tr("Наведення", "Hover"),
              pt::tr("Кадри відео", "Video frames"),
              pt::tr("Проведіть курсором по відео в Dolphin. Для перегляду потрібні ffprobe та ffmpeg.",
                     "Move across a video in Dolphin to preview frames. Requires ffprobe and ffmpeg."));
    addOption("dolphin/ocr", "Ctrl+Shift+O",
              pt::tr("OCR у Gwenview", "Gwenview OCR"),
              pt::tr("Копіює текст із ділянки в Gwenview. Увімкніть OCR та встановіть Spectacle і Tesseract.",
                     "Copy text from a region in Gwenview. Enable OCR and install Spectacle and Tesseract."));

    body->addWidget(listCard);
    body->addStretch();
    scroll->setWidget(options);
    options->setAutoFillBackground(false);

    listCard->setEnabled(master->isChecked());
    QObject::connect(master, &QCheckBox::toggled, &window, [save, listCard](bool on) {
        listCard->setEnabled(on);
        save("dolphin/enabled", on);
    });

    auto *btnRow = new QHBoxLayout;
    btnRow->setSpacing(10);
    auto *dBtn = new QPushButton(QIcon::fromTheme("system-file-manager"),
                                 pt::tr("Відкрити Dolphin", "Launch Dolphin"));
    auto *gBtn = new QPushButton(QIcon::fromTheme("gwenview"),
                                 pt::tr("Відкрити Gwenview", "Launch Gwenview"));
    for (auto *b : {dBtn, gBtn}) {
        b->setMinimumHeight(38);
        b->setCursor(Qt::PointingHandCursor);
        btnRow->addWidget(b, 1);
    }
    QObject::connect(dBtn, &QPushButton::clicked, &window, [&] { launch("dolphin", paths); });
    QObject::connect(gBtn, &QPushButton::clicked, &window, [&] { launch("gwenview", paths); });
    layout->addLayout(btnRow);

    // Measure wrapped descriptions at the actual card width, not the scroll area's capped size hint.
    window.ensurePolished();
    const auto margins = layout->contentsMargins();
    const int sides = margins.left() + margins.right();
    const auto available = window.screen()->availableGeometry();
    const int width = qMin(available.width(), qMax(620, options->minimumSizeHint().width() + sides));
    const int fixedHeight = layout->sizeHint().height() - scroll->sizeHint().height();
    const int height = fixedHeight + options->heightForWidth(width - sides);
    window.resize(width, qMin(height, available.height() * 9 / 10));
    window.show();
    return app.exec();
}
