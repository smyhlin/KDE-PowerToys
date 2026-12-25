#include <KDBusService>
#include <QtWidgets>

namespace {
QList<QUrl> localUrls(const QByteArray &data)
{
    QList<QUrl> urls;
    for (const auto &line : data.split('\n')) {
        const auto url = QUrl::fromEncoded(line.trimmed());
        if (url.isLocalFile() && url.host().isEmpty() && QFileInfo::exists(url.toLocalFile()))
            urls << url;
    }
    return urls;
}

class FileList : public QListWidget {
public:
    FileList() {
        setIconSize({20, 20});
        setSpacing(2);
    }
    QStringList mimeTypes() const override { return {"text/uri-list"}; }
    QMimeData *mimeData(const QList<QListWidgetItem *> &items) const override
    {
        auto *data = new QMimeData;
        QList<QUrl> urls;
        for (auto *item : items)
            urls << item->data(Qt::UserRole).toUrl();
        data->setUrls(urls);
        return data;
    }
};

QString markdown(QString text)
{
    text.replace("\r\n", "\n").replace('\r', '\n');
    while (text.endsWith('\n')) text.chop(1);
    const auto header = QStringView(text).split('\n').first();
    const QChar delimiter = header.contains('\t') ? '\t' : header.count(';') > header.count(',') ? ';' : ',';
    QString result, field;
    QStringList row;
    bool quoted = false;
    qsizetype width = 0;
    for (qsizetype i = 0; i <= text.size(); ++i) {
        const QChar c = i == text.size() ? QChar('\n') : text.at(i);
        if (c == '"' && (quoted || field.isEmpty())) {
            if (quoted && i + 1 < text.size() && text.at(i + 1) == '"') {
                field += '"';
                ++i;
            } else quoted = !quoted;
        } else if (!quoted && (c == delimiter || c == '\n')) {
            row << field.trimmed().replace("\\", "\\\\").replace("|", "\\|").replace("\n", "<br>");
            field.clear();
            if (c != '\n') continue;
            if (row.size() < 2 || (width && row.size() != width)) return {};
            result += "| " + row.join(" | ") + " |\n";
            if (!width) {
                width = row.size();
                result += '|' + QString(" --- |").repeated(width) + '\n';
            }
            row.clear();
        } else field += c;
    }
    return quoted ? QString() : result;
}

class Paste : public QWidget {
    FileList files;
    QStackedWidget historyStack;
    QFileIconProvider icons;
    QLabel status;
    QProcess watcher, archive;
    QByteArray pending;
    QList<QUrl> latest;
    bool background = false;

    void display()
    {
        show();
        raise();
        activateWindow();
    }
    void error(const QString &message)
    {
        status.setText(message);
        display();
    }
    void syncHistoryView()
    {
        historyStack.setCurrentIndex(files.count() > 0 ? 1 : 0);
    }
    void remember(const QList<QUrl> &urls)
    {
        latest = urls;
        for (auto it = urls.crbegin(); it != urls.crend(); ++it) {
            const auto path = it->toLocalFile();
            for (int n = 0; n < files.count(); ++n) {
                if (files.item(n)->data(Qt::UserRole).toUrl().toLocalFile() == path) {
                    delete files.takeItem(n);
                    break;
                }
            }
            QFileInfo info(path);
            auto *item = new QListWidgetItem(icons.icon(info), info.fileName() + "  —  " + info.path());
            item->setData(Qt::UserRole, *it);
            item->setToolTip(path);
            files.insertItem(0, item);
            if (files.count() > 100) delete files.takeItem(100);
        }
        syncHistoryView();
    }
    QList<QUrl> selected() const
    {
        QList<QUrl> urls;
        for (auto *item : files.selectedItems()) urls << item->data(Qt::UserRole).toUrl();
        return urls.isEmpty() ? latest : urls;
    }
    QByteArray paste(const QString &type)
    {
        QProcess process;
        process.start("wl-paste", {"-n", "-t", type});
        if (!process.waitForFinished(10000) || process.exitCode()) return {};
        return process.readAllStandardOutput();
    }
    bool publish(const QList<QUrl> &urls)
    {
        if (urls.isEmpty()) {
            error("Оберіть файли в історії або скопіюйте їх у Dolphin (Ctrl+C).");
            return false;
        }
        QByteArray data;
        for (const auto &url : urls) {
            if (!QFileInfo::exists(url.toLocalFile())) {
                error("Файл більше не існує: " + url.toLocalFile());
                return false;
            }
            data += url.toEncoded() + "\r\n";
        }
        QProcess copy;
        copy.start("wl-copy", {"--type", "text/uri-list"});
        copy.write(data);
        copy.closeWriteChannel();
        if (!copy.waitForFinished(5000) || copy.exitCode()) {
            error("Не вдалося записати файли в буфер. Перевірте wl-copy.");
            return false;
        }
        status.setText("Скопійовано файлів у буфер: " + QString::number(urls.size()));
        return true;
    }
    QString output(const QString &suffix)
    {
        const auto dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (dir.isEmpty()) return {};
        QTemporaryFile file(dir + "/pt-paste-XXXXXX." + suffix);
        if (!file.open()) return {};
        file.setAutoRemove(false);
        return file.fileName();
    }
    void image(QList<QUrl> urls, bool telegram)
    {
        QImage bitmap;
        if (urls.isEmpty()) {
            const auto formats = pasteTypes();
            if (formats.contains("text/uri-list")) urls = localUrls(paste("text/uri-list"));
            if (urls.isEmpty()) {
                for (const auto &type : formats) {
                    if (type.startsWith("image/") && bitmap.loadFromData(paste(type))) break;
                }
            }
        }
        if (!urls.isEmpty()) {
            if (urls.size() != 1 || !bitmap.load(urls.first().toLocalFile()))
                return error("Оберіть одне зображення, наприклад WebP, JPEG чи PNG.");
        }
        if (bitmap.isNull()) return error("У буфері немає зображення.");
        if (!telegram || urls.isEmpty()) {
            const auto path = output("png");
            if (path.isEmpty() || !bitmap.save(path, "PNG")) {
                QFile::remove(path);
                return error("Не вдалося зберегти PNG.");
            }
            urls = {QUrl::fromLocalFile(path)};
        }
        if (!publish(urls) || !telegram) return;
        if (!QProcess::startDetached("telegram-desktop", {}))
            return error("Файл скопійовано. Відкрийте Telegram і натисніть Ctrl+V.");
        status.setText("Готово · вставте файл у потрібний чат Telegram за допомогою Ctrl+V.");
        hide();
        if (!background) qApp->quit();
    }
    QStringList pasteTypes()
    {
        QProcess query;
        query.start("wl-paste", {"--list-types"});
        if (!query.waitForFinished(3000)) return {};
        return QString::fromUtf8(query.readAllStandardOutput()).split('\n');
    }
    void zip()
    {
        if (archive.state() != QProcess::NotRunning) return error("Триває створення архіву.");
        const auto urls = selected();
        if (urls.isEmpty()) return error("Оберіть файли для архіву.");
        QStringList args;
        QSet<QString> names;
        for (const auto &url : urls) {
            const QFileInfo info(url.toLocalFile());
            if (!info.isFile() || info.isSymLink() || names.contains(info.fileName()))
                return error("Для ZIP потрібні звичайні файли з різними назвами.");
            names.insert(info.fileName());
            args << "-C" << info.absolutePath() << "./" + info.fileName();
        }
        const auto path = output("zip");
        if (path.isEmpty()) return error("Не вдалося створити ZIP.");
        status.setText("Створення ZIP…");
        archive.start("bsdtar", QStringList{"-cf", path, "--format", "zip"} + args);
        if (!archive.waitForStarted()) {
            QFile::remove(path);
            error("Не вдалося запустити bsdtar.");
        }
    }
public:
    Paste()
    {
        setWindowTitle("Розумний буфер обміну · KDE PowerToys");
        resize(760, 520);

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(18, 16, 18, 14);
        layout->setSpacing(12);

        // Header
        auto *hdr = new QHBoxLayout;
        auto *titleCol = new QVBoxLayout;
        titleCol->setSpacing(2);
        auto *title = new QLabel("Розумний буфер обміну");
        auto tf = title->font();
        tf.setPointSize(14);
        tf.setBold(true);
        title->setFont(tf);
        auto *sub = new QLabel("Перетягуйте файли з історії в інші програми або конвертуйте вміст буфера в один клік.");
        sub->setWordWrap(true);
        titleCol->addWidget(title);
        titleCol->addWidget(sub);
        hdr->addLayout(titleCol, 1);
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear-history"), "Очистити історію");
        clearBtn->setCursor(Qt::PointingHandCursor);
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            files.clear();
            latest.clear();
            syncHistoryView();
            status.setText("Історію файлів очищено.");
        });
        hdr->addWidget(clearBtn, 0, Qt::AlignTop);
        layout->addLayout(hdr);

        // History with empty state
        auto *empty = new QFrame;
        empty->setFrameShape(QFrame::StyledPanel);
        auto *el = new QVBoxLayout(empty);
        el->setAlignment(Qt::AlignCenter);
        auto *eIcon = new QLabel;
        eIcon->setAlignment(Qt::AlignCenter);
        eIcon->setPixmap(QIcon::fromTheme("edit-paste").pixmap(32, 32));
        auto *eText = new QLabel("<b>Історія скопійованих файлів порожня</b><br>Скопіюйте файли в Dolphin (Ctrl+C) — вони автоматично з'являться тут.");
        eText->setAlignment(Qt::AlignCenter);
        eText->setWordWrap(true);
        el->addWidget(eIcon);
        el->addWidget(eText);

        files.setDragEnabled(true);
        files.setDragDropMode(QAbstractItemView::DragOnly);
        files.setDefaultDropAction(Qt::CopyAction);
        files.setSelectionMode(QAbstractItemView::ExtendedSelection);

        historyStack.addWidget(empty);
        historyStack.addWidget(&files);
        layout->addWidget(&historyStack, 1);

        auto makeBtn = [this](const QString &iconName, const QString &label, const QString &tip, auto fn) {
            auto *button = new QPushButton(QIcon::fromTheme(iconName), label);
            button->setToolTip(tip);
            button->setCursor(Qt::PointingHandCursor);
            button->setMinimumHeight(34);
            connect(button, &QPushButton::clicked, this, fn);
            return button;
        };

        // Grouped action cards
        auto *groupsRow = new QHBoxLayout;
        groupsRow->setSpacing(10);

        auto *filesBox = new QGroupBox("Файли з історії");
        auto *fl = new QVBoxLayout(filesBox);
        fl->addWidget(makeBtn("edit-copy", "Копіювати вибрані файли",
                              "Покласти вибрані файли назад у буфер обміну", [this] { publish(selected()); }));
        fl->addWidget(makeBtn("utilities-terminal", "Шляхи для термінала",
                              "Скопіювати екрановані абсолютні шляхи для bash/zsh", [this] {
            QStringList paths;
            for (const auto &url : selected()) paths << "'" + url.toLocalFile().replace("'", "'\\''") + "'";
            if (paths.isEmpty()) return error("Спершу оберіть файли в історії.");
            QApplication::clipboard()->setText(paths.join(' '));
            status.setText("Екрановані шляхи скопійовано для термінала.");
        }));
        fl->addWidget(makeBtn("application-zip", "Запакувати у ZIP → буфер",
                              "Створити тимчасовий ZIP з вибраних файлів і скопіювати його", [this] { zip(); }));
        groupsRow->addWidget(filesBox, 1);

        auto *convBox = new QGroupBox("Конвертація буфера");
        auto *cl = new QVBoxLayout(convBox);
        cl->addWidget(makeBtn("image-png", "Зображення з буфера → файл PNG",
                              "Перетворити скриншот або скопійовану картинку на локальний файл PNG у буфері", [this] { image({}, false); }));
        cl->addWidget(makeBtn("image-x-generic", "WebP / вибране фото → PNG",
                              "Конвертувати вибране зображення (наприклад WebP) у сумісний PNG-файл", [this] { image(selected(), false); }));
        cl->addWidget(makeBtn("text-markdown", "Таблиця TSV/CSV → Markdown",
                              "Перетворити таблицю з буфера на Markdown-таблицю", [this] {
            auto *clip = QApplication::clipboard();
            const auto table = markdown(clip->text());
            if (table.isEmpty()) return error("Скопіюйте таблицю TSV або CSV з однаковою кількістю стовпців.");
            clip->setText(table);
            status.setText("Таблицю Markdown скопійовано у буфер.");
        }));
        groupsRow->addWidget(convBox, 1);

        layout->addLayout(groupsRow);

        // Prominent Telegram action
        auto *tgBtn = makeBtn("telegram", "Telegram: підготувати зображення як файл без стиснення",
                              "Кладе локальний файл у буфер і переводить фокус у Telegram (вставте через Ctrl+V)",
                              [this] { image(files.selectedItems().isEmpty() ? QList<QUrl>{} : selected(), true); });
        layout->addWidget(tgBtn);

        status.setTextFormat(Qt::PlainText);
        status.setWordWrap(true);
        status.setText("Підказка: для Telegram автонадсилання вимкнено — вставте підготовлений файл через Ctrl+V.");
        layout->addWidget(&status);

        connect(&archive, &QProcess::finished, this, [this](int code, QProcess::ExitStatus state) {
            const auto path = archive.arguments().at(1);
            if (code || state != QProcess::NormalExit) {
                QFile::remove(path);
                return error("Не вдалося створити ZIP: " + QString::fromLocal8Bit(archive.readAllStandardError()));
            }
            publish({QUrl::fromLocalFile(path)});
        });
        connect(&watcher, &QProcess::readyReadStandardOutput, this, [this] {
            pending += watcher.readAllStandardOutput();
            qsizetype end;
            while ((end = pending.indexOf('\0')) >= 0) {
                remember(localUrls(pending.left(end)));
                pending.remove(0, end + 1);
            }
        });
        connect(&watcher, &QProcess::errorOccurred, this, [this] { status.setText("Не вдалося запустити wl-paste."); });
        connect(&watcher, &QProcess::finished, this, [this] { status.setText("Спостереження за буфером зупинено. Потрібен wl-clipboard 2.3 або новіший."); });
        watcher.start("wl-paste", {"-n", "-t", "text/uri-list", "--watch", "sh", "-c", "if [ \"$CLIPBOARD_STATE\" = data ]; then cat; printf '\\0'; fi"});
    }
    ~Paste() override
    {
        watcher.disconnect(this);
        watcher.terminate();
        watcher.waitForFinished(1000);
        if (archive.state() != QProcess::NotRunning) {
            archive.disconnect(this);
            archive.kill();
            archive.waitForFinished();
            QFile::remove(archive.arguments().at(1));
        }
    }
    void run(QStringList args, const QString &cwd)
    {
        args.removeFirst();
        if (args.contains("--quit")) return qApp->quit();
        if (args.removeAll("--background")) {
            background = true;
            qApp->setQuitOnLastWindowClosed(false);
            return;
        }
        const bool telegram = args.removeAll("--telegram");
        QList<QUrl> urls;
        for (const auto &arg : args) {
            auto url = arg.startsWith("file:") ? QUrl(arg) : QUrl::fromLocalFile(QDir(cwd).absoluteFilePath(arg));
            if (!QFileInfo::exists(url.toLocalFile())) return error("Файл не знайдено: " + arg);
            urls << url;
        }
        if (telegram) return image(urls, true);
        files.clearSelection();
        if (!urls.isEmpty()) {
            remember(urls);
            for (int i = 0; i < files.count(); ++i)
                if (urls.contains(files.item(i)->data(Qt::UserRole).toUrl())) files.item(i)->setSelected(true);
        }
        display();
    }
};
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setOrganizationDomain("kde-powertoys.local");
    KDBusService service(KDBusService::Unique);
    if (app.arguments().contains("--quit")) return 0;
    Paste window;
    QObject::connect(&service, &KDBusService::activateRequested, &window, &Paste::run);
    QTimer::singleShot(0, &window, [&] { window.run(app.arguments(), QDir::currentPath()); });
    return app.exec();
}
