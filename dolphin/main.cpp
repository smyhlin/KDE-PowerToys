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
#include <QSettings>
#include <QVBoxLayout>

static bool launch(QString program, QStringList paths)
{
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    const auto bin = QCoreApplication::applicationDirPath();
    auto plugins = QDir::cleanPath(bin + "/../lib/pt-dolphin");
    if (!QFileInfo::exists(plugins + "/generic/libpt-dolphin-hooks.so")) {
        QMessageBox::warning(nullptr, "PowerToys", "Модуль не встановлено: " + plugins);
        return false;
    }
    if (env.contains("QT_PLUGIN_PATH")) plugins += ':' + env.value("QT_PLUGIN_PATH");
    env.insert("QT_PLUGIN_PATH", plugins);
    env.insert("PT_DOLPHIN_BIN", bin);
    child.setProcessEnvironment(env);
    child.setProgram(program);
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
    auto paths = app.arguments().mid(1);
    if (paths.value(0) == "--dolphin" || paths.value(0) == "--gwenview") {
        const auto program = paths.takeFirst().mid(2);
        return launch(program, paths) ? 0 : 1;
    }

    QWidget window;
    window.setWindowTitle("Розширення Dolphin і Gwenview · KDE PowerToys");
    window.resize(620, 490);
    const bool dark = window.palette().color(QPalette::Window).lightness() < 128;
    const QColor border = dark ? QColor(255, 255, 255, 26) : QColor(0, 0, 0, 26);
    const QColor pill = dark ? QColor(255, 255, 255, 22) : QColor(0, 0, 0, 14);
    const QColor cardBg = dark ? window.palette().color(QPalette::Base).lighter(114) : window.palette().color(QPalette::Base);
    window.setStyleSheet(QString(R"(
        QFrame#card { background: %1; border: 1px solid %2; border-radius: 10px; }
        QLabel#keycap { background: %3; border: 1px solid %2; border-radius: 5px; padding: 2px 8px; font-family: monospace; font-size: 11px; font-weight: 600; }
    )").arg(cardBg.name(QColor::HexArgb), border.name(QColor::HexArgb), pill.name(QColor::HexArgb)));

    auto *layout = new QVBoxLayout(&window);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(12);

    auto *title = new QLabel("Розширення Dolphin і Gwenview");
    auto tf = title->font();
    tf.setPointSize(15);
    tf.setBold(true);
    title->setFont(tf);
    layout->addWidget(title);

    auto *help = new QLabel("Системні файли Dolphin та Gwenview не змінюються. Запускайте їх через кнопки нижче або пункти меню програм «Dolphin (PowerToys)» і «Gwenview (PowerToys)».");
    help->setWordWrap(true);
    layout->addWidget(help);

    QSettings settings("KDEPowerToys", "kde-powertoys");

    auto *masterCard = new QFrame;
    masterCard->setObjectName("card");
    auto *ml = new QHBoxLayout(masterCard);
    ml->setContentsMargins(14, 10, 14, 10);
    auto *master = new QCheckBox("Увімкнути всі активні розширення");
    auto mf = master->font();
    mf.setBold(true);
    master->setFont(mf);
    master->setChecked(settings.value("dolphin/enabled", true).toBool());
    ml->addWidget(master);
    layout->addWidget(masterCard);

    auto *listCard = new QFrame;
    listCard->setObjectName("card");
    auto *fl = new QVBoxLayout(listCard);
    fl->setContentsMargins(14, 12, 14, 12);
    fl->setSpacing(10);

    QList<QCheckBox *> subBoxes;
    auto addOption = [&](const QString &key, const QString &keycap, const QString &label, const QString &desc) {
        auto *row = new QHBoxLayout;
        row->setSpacing(10);
        auto *box = new QCheckBox(label);
        auto bf = box->font();
        bf.setBold(true);
        box->setFont(bf);
        box->setChecked(settings.value(key, true).toBool());
        box->setToolTip(desc);
        subBoxes << box;
        auto *col = new QVBoxLayout;
        col->setSpacing(2);
        col->addWidget(box);
        auto *sub = new QLabel(desc);
        sub->setWordWrap(true);
        col->addWidget(sub);
        row->addLayout(col, 1);
        auto *cap = new QLabel(keycap);
        cap->setObjectName("keycap");
        row->addWidget(cap, 0, Qt::AlignTop);
        fl->addLayout(row);
        QObject::connect(box, &QCheckBox::toggled, &window, [&, key](bool checked) {
            settings.setValue(key, checked);
            settings.sync();
        });
    };

    addOption("dolphin/preview", "Space", "Швидкий перегляд файлу (Quick Look)",
              "Натисніть Пробіл над виділеним файлом у Dolphin для миттєвого перегляду.");
    addOption("dolphin/drag", "Drag + Space", "Перегляд під час перетягування",
              "Утримуйте файл мишею й натисніть Пробіл, щоб перевірити його перед скиданням.");
    addOption("dolphin/paste", "Ctrl+V", "Автозбереження зображення як PNG",
              "Якщо в буфері є зображення (скриншот), Ctrl+V у теці Dolphin одразу створить PNG-файл.");
    addOption("dolphin/scrub", "Наведення", "Перемотування відео на мініатюрі",
              "Проведіть курсором по відеофайлу в Dolphin — кадри попереднього перегляду змінюватимуться слідом за мишею.");
    addOption("dolphin/ocr", "Ctrl+Shift+O", "Gwenview: розпізнати текст (OCR)",
              "У Gwenview запускає виділення ділянки для миттєвого копіювання тексту з картинки.");

    layout->addWidget(listCard, 1);

    auto syncMaster = [&, subBoxes](bool on) {
        settings.setValue("dolphin/enabled", on);
        settings.sync();
        for (auto *b : subBoxes) b->setEnabled(on);
    };
    QObject::connect(master, &QCheckBox::toggled, &window, syncMaster);
    syncMaster(master->isChecked());

    auto *btnRow = new QHBoxLayout;
    btnRow->setSpacing(10);
    auto *dBtn = new QPushButton(QIcon::fromTheme("system-file-manager"), "Відкрити Dolphin (PowerToys)");
    auto *gBtn = new QPushButton(QIcon::fromTheme("gwenview"), "Відкрити Gwenview (PowerToys)");
    for (auto *b : {dBtn, gBtn}) {
        b->setMinimumHeight(38);
        b->setCursor(Qt::PointingHandCursor);
        btnRow->addWidget(b, 1);
    }
    QObject::connect(dBtn, &QPushButton::clicked, &window, [&] { launch("dolphin", paths); });
    QObject::connect(gBtn, &QPushButton::clicked, &window, [&] { launch("gwenview", paths); });
    layout->addLayout(btnRow);

    window.show();
    return app.exec();
}
