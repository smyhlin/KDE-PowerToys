#include <QtWidgets>
#include <QUuid>
#include "../ui_kit.h"

namespace {

bool isArchiveName(const QString &name) {
    const auto l = name.toLower();
    for (const char *ext : {".zip", ".epub", ".tar", ".tar.gz", ".tgz", ".tar.bz2", ".tbz2", ".tar.xz", ".txz", ".tar.zst"})
        if (l.endsWith(ext)) return true;
    return false;
}

QStringList tarFormatArgs(const QString &path) {
    const auto l = path.toLower();
    if (l.endsWith(".zip") || l.endsWith(".epub")) return {"--format", "zip"};
    if (l.endsWith(".tar.gz") || l.endsWith(".tgz")) return {"-z"};
    if (l.endsWith(".tar.bz2") || l.endsWith(".tbz2")) return {"-j"};
    if (l.endsWith(".tar.xz") || l.endsWith(".txz")) return {"-J"};
    if (l.endsWith(".tar.zst")) return {"--zstd"};
    return {};
}

bool safeExtract(const QString &archive, const QString &destDir, QString &err) {
    QProcess chk;
    chk.start("bsdtar", {"-tf", archive});
    if (!chk.waitForFinished(30000) || chk.exitCode() != 0) {
        err = QString::fromUtf8(chk.readAllStandardError()).trimmed();
        return false;
    }
    for (const auto &line : QString::fromUtf8(chk.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts)) {
        if (line.startsWith('/') || line.contains("../") || line == ".." || line.contains('\\')) {
            err = pt::tr("Небезпечний шлях в архіві: ", "Unsafe archive path: ") + line;
            return false;
        }
    }
    QProcess p;
    p.start("bsdtar", {"-xf", archive, "-C", destDir});
    if (!p.waitForFinished(60000) || p.exitCode() != 0) {
        err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        return false;
    }
    QDirIterator it(destDir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        if (it.fileInfo().isSymLink()) {
            err = pt::tr("Символічні посилання в архіві заборонені з міркувань безпеки.", "Symlinks inside archives are rejected for safety.");
            return false;
        }
    }
    return true;
}

bool repackDir(const QString &srcDir, const QString &targetArchive, bool makeBackup, QString &err) {
    QFileInfo fi(targetArchive);
    const QString tmpOut = fi.dir().filePath(".pt-archive-tmp-" + QUuid::createUuid().toString(QUuid::Id128).left(8) + "-" + fi.fileName());
    QStringList args{"-cf", tmpOut};
    args << tarFormatArgs(targetArchive) << "-C" << srcDir;
    const auto top = QDir(srcDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden);
    if (top.isEmpty()) { err = "Archive cannot be empty"; return false; }
    for (const auto &e : top) args << e;

    QProcess p;
    p.start("bsdtar", args);
    if (!p.waitForFinished(120000) || p.exitCode() != 0) {
        QFile::remove(tmpOut);
        err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        return false;
    }
    if (makeBackup) {
        const QString backup = targetArchive + ".bak";
        QFile::remove(backup);
        QFile::copy(targetArchive, backup);
    }
    if (::rename(tmpOut.toLocal8Bit().constData(), targetArchive.toLocal8Bit().constData()) != 0) {
        QFile::remove(tmpOut);
        err = pt::tr("Не вдалося атомарно замінити архів.", "Atomic replace failed.");
        return false;
    }
    return true;
}

struct ArchiveLevel {
    QString archiveFile; // original file on disk (or inside parent's workDir)
    QString workDir;     // extracted directory
    bool dirty = false;
};

class ArchiveExplorer : public QWidget {
    Q_OBJECT
    QList<ArchiveLevel> stack_;
    QString curPreviewFile_;

    QStackedWidget *mainStack_ = nullptr;
    QLabel *crumbLbl_ = nullptr, *dirtyBadge_ = nullptr, *previewTitle_ = nullptr, *statusLbl_ = nullptr;
    QLineEdit *filterEd_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QStackedWidget *previewStack_ = nullptr;
    QPlainTextEdit *textEd_ = nullptr;
    QLabel *imgLbl_ = nullptr;
    QPushButton *upBtn_ = nullptr, *saveFileBtn_ = nullptr, *repackBtn_ = nullptr;

    void cleanupAll() {
        for (const auto &lvl : stack_) QDir(lvl.workDir).removeRecursively();
        stack_.clear();
    }

    void openRootArchive(const QString &path) {
        if (path.isEmpty() || !QFileInfo::exists(path)) return;
        cleanupAll();
        if (!drillInto(path)) return;
        mainStack_->setCurrentIndex(1);
    }

    bool drillInto(const QString &archivePath) {
        QTemporaryDir td(QDir::tempPath() + "/pt-arc-XXXXXX");
        if (!td.isValid()) return false;
        td.setAutoRemove(false);
        QString err;
        if (!safeExtract(archivePath, td.path(), err)) {
            QDir(td.path()).removeRecursively();
            QMessageBox::warning(this, "Archive Explorer", err);
            return false;
        }
        stack_.append({archivePath, td.path(), false});
        refreshView();
        return true;
    }

    void goUpLevel() {
        if (stack_.size() <= 1) return;
        const auto top = stack_.takeLast();
        if (top.dirty) {
            QString err;
            if (!repackDir(top.workDir, top.archiveFile, false, err)) {
                QMessageBox::warning(this, "Archive Explorer", err);
                stack_.append(top);
                return;
            }
            stack_.last().dirty = true;
        }
        QDir(top.workDir).removeRecursively();
        refreshView();
    }

    void saveAndRepackAll() {
        if (stack_.isEmpty()) return;
        for (int i = stack_.size() - 1; i >= 0; --i) {
            QString err;
            const bool isRoot = (i == 0);
            if (!repackDir(stack_[i].workDir, stack_[i].archiveFile, isRoot, err)) {
                QMessageBox::warning(this, "Archive Explorer", err);
                return;
            }
            stack_[i].dirty = false;
        }
        updateDirtyBadge();
        statusLbl_->setText(pt::tr("Архів безпечно перепаковано (резервна копія .bak збережена).",
                                   "Archive safely repacked (.bak backup saved)."));
    }

    void updateDirtyBadge() {
        bool anyDirty = false;
        for (const auto &l : stack_) if (l.dirty) anyDirty = true;
        dirtyBadge_->setVisible(anyDirty);
        repackBtn_->setEnabled(!stack_.isEmpty());
    }

    void refreshView() {
        if (stack_.isEmpty()) return;
        QStringList crumbs;
        for (const auto &l : stack_) crumbs << QFileInfo(l.archiveFile).fileName();
        crumbLbl_->setText(crumbs.join("  ›  "));
        upBtn_->setEnabled(stack_.size() > 1);
        updateDirtyBadge();

        tree_->clear();
        const QString rootDir = stack_.last().workDir;
        const QString filter = filterEd_->text().trimmed().toLower();
        QFileIconProvider ip;

        std::function<void(const QString &, QTreeWidgetItem *)> populate = [&](const QString &dirPath, QTreeWidgetItem *parent) {
            QDir d(dirPath);
            for (const QFileInfo &fi : d.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDir::DirsFirst | QDir::Name)) {
                const bool matches = filter.isEmpty() || fi.fileName().toLower().contains(filter);
                if (fi.isDir()) {
                    auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
                    item->setIcon(0, ip.icon(fi));
                    item->setText(0, fi.fileName());
                    item->setText(1, pt::tr("Тека", "Folder"));
                    item->setData(0, Qt::UserRole, fi.absoluteFilePath());
                    populate(fi.absoluteFilePath(), item);
                    if (!filter.isEmpty() && item->childCount() == 0 && !matches) delete item;
                    else if (!filter.isEmpty()) item->setExpanded(true);
                } else if (matches) {
                    auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
                    item->setIcon(0, isArchiveName(fi.fileName()) ? QIcon::fromTheme("package-x-generic") : ip.icon(fi));
                    item->setText(0, fi.fileName());
                    item->setText(1, pt::formatBytes(fi.size()));
                    item->setData(0, Qt::UserRole, fi.absoluteFilePath());
                }
            }
        };
        populate(rootDir, nullptr);
    }

    QString selectedPath() const {
        auto *it = tree_->currentItem();
        return it ? it->data(0, Qt::UserRole).toString() : QString();
    }

    void previewFile(const QString &path) {
        curPreviewFile_.clear();
        saveFileBtn_->setEnabled(false);
        QFileInfo fi(path);
        if (!fi.isFile()) {
            previewTitle_->setText(fi.fileName());
            textEd_->clear();
            previewStack_->setCurrentIndex(0);
            return;
        }
        previewTitle_->setText(fi.fileName() + "  ·  " + pt::formatBytes(fi.size()));
        const QString ext = fi.suffix().toLower();
        if (QStringList({"png", "jpg", "jpeg", "webp", "bmp", "gif", "svg"}).contains(ext)) {
            QImage img(path);
            imgLbl_->setPixmap(pt::compositeOnCheckerboard(img, {440, 340}));
            previewStack_->setCurrentIndex(1);
            return;
        }
        if (isArchiveName(fi.fileName())) {
            textEd_->setPlainText(pt::tr("Це вкладений архів. Двічі клацніть по ньому зліва, щоб відкрити його вміст!",
                                         "This is a nested archive. Double-click it on the left to drill inside!"));
            textEd_->setReadOnly(true);
            previewStack_->setCurrentIndex(0);
            return;
        }
        QFile f(path);
        if (fi.size() < 2 * 1024 * 1024 && f.open(QIODevice::ReadOnly)) {
            const QByteArray raw = f.readAll();
            if (!raw.contains('\0')) {
                curPreviewFile_ = path;
                textEd_->setReadOnly(false);
                textEd_->setPlainText(QString::fromUtf8(raw));
                saveFileBtn_->setEnabled(true);
                previewStack_->setCurrentIndex(0);
                return;
            }
        }
        textEd_->setReadOnly(true);
        textEd_->setPlainText(pt::tr("Бінарний файл (%1). Скористайтесь кнопкою «Відкрити зовні» або «Витягти».",
                                     "Binary file (%1). Use Open Externally or Extract.").arg(pt::formatBytes(fi.size())));
        previewStack_->setCurrentIndex(0);
    }

public:
    explicit ArchiveExplorer(const QString &initialArchive) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("Провідник і редактор вкладених архівів · KDE PowerToys",
                              "Nested Archive Explorer & Editor · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("package-x-generic"));
        resize(1060, 660);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(10);

        auto *openBtn = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Відкрити архів…", "Open Archive…"));
        repackBtn_ = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("Зберегти й перепакувати", "Save && Repack"));
        repackBtn_->setProperty("ptPrimary", true);
        repackBtn_->setEnabled(false);
        root->addWidget(pt::makeHeader(
            "package-x-generic",
            pt::tr("Провідник вкладених архівів", "Nested Archive Explorer & Editor"),
            pt::tr("Занурення у вкладені ZIP/TAR/EPUB · редагування тексту на місці або в Kate · додавання/видалення · безпечне перепакування з .bak",
                   "Drill into nested ZIP/TAR/EPUB · inline edit or Kate · add/extract/delete files · atomic repack with .bak backup"),
            {openBtn, repackBtn_}));

        mainStack_ = new QStackedWidget;
        auto *drop = new pt::DropArea(
            "package-x-generic",
            pt::tr("Перетягніть архів сюди (ZIP, EPUB, TAR.GZ, TAR.ZST)", "Drop an archive here (ZIP, EPUB, TAR.GZ, TAR.ZST)"),
            pt::tr("Безпечне розпакування із захистом від symlink/path-traversal і резервною копією .bak при збереженні.",
                   "Safe extraction with symlink/traversal protection and automatic .bak backup when repacking."));
        drop->onDropped = [this](const QStringList &ps) { if (!ps.isEmpty()) openRootArchive(ps.first()); };
        drop->onClicked = [this] { openRootArchive(QFileDialog::getOpenFileName(this, pt::tr("Вибрати архів", "Open Archive"))); };
        mainStack_->addWidget(drop);

        auto *work = new QWidget;
        auto *wl = new QVBoxLayout(work);
        wl->setContentsMargins(0, 0, 0, 0);
        wl->setSpacing(10);

        // Breadcrumb bar
        auto *navCard = pt::makeCard(nullptr, true);
        auto *nl = new QHBoxLayout(navCard);
        nl->setContentsMargins(10, 7, 10, 7);
        upBtn_ = new QPushButton(QIcon::fromTheme("go-up"), pt::tr("Рівень вище", "Up Level"));
        upBtn_->setProperty("ptChip", true);
        crumbLbl_ = new QLabel; QFont cf = crumbLbl_->font(); cf.setBold(true); crumbLbl_->setFont(cf);
        dirtyBadge_ = pt::makeBadge(pt::tr("Є незбережені зміни", "Unsaved changes"), "ptBadgeAccent");
        dirtyBadge_->hide();
        nl->addWidget(upBtn_); nl->addWidget(crumbLbl_, 1); nl->addWidget(dirtyBadge_);
        wl->addWidget(navCard);

        // Split: Left Tree | Right Preview & Actions
        auto *split = new QSplitter;
        split->setChildrenCollapsible(false);

        auto *leftCard = pt::makeCard();
        auto *ll = new QVBoxLayout(leftCard);
        ll->setContentsMargins(10, 10, 10, 10);
        ll->setSpacing(8);
        filterEd_ = new QLineEdit; filterEd_->setPlaceholderText(pt::tr("Фільтр файлів в архіві…", "Filter archive entries…"));
        filterEd_->setClearButtonEnabled(true);
        tree_ = new QTreeWidget;
        tree_->setHeaderLabels({pt::tr("Ім’я", "Name"), pt::tr("Розмір", "Size")});
        tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        tree_->setAlternatingRowColors(true);
        auto *tBtns = new QHBoxLayout;
        auto *addFBtn = new QPushButton(QIcon::fromTheme("list-add"), pt::tr("Додати…", "Add…"));
        auto *extFBtn = new QPushButton(QIcon::fromTheme("archive-extract"), pt::tr("Витягти…", "Extract…"));
        auto *delFBtn = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Видалити", "Delete"));
        delFBtn->setProperty("ptDanger", true);
        tBtns->addWidget(addFBtn); tBtns->addWidget(extFBtn); tBtns->addWidget(delFBtn);
        ll->addWidget(filterEd_); ll->addWidget(tree_, 1); ll->addLayout(tBtns);
        split->addWidget(leftCard);

        auto *rightCard = pt::makeCard();
        auto *rl = new QVBoxLayout(rightCard);
        rl->setContentsMargins(12, 10, 12, 10);
        rl->setSpacing(8);
        auto *pTop = new QHBoxLayout;
        previewTitle_ = new QLabel(pt::tr("Перегляд і редагування", "Preview & Inline Editor"));
        previewTitle_->setProperty("ptSection", true);
        saveFileBtn_ = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("Зберегти файл", "Save File"));
        saveFileBtn_->setProperty("ptChip", true);
        saveFileBtn_->setEnabled(false);
        auto *kateBtn = new QPushButton(QIcon::fromTheme("kate"), pt::tr("У Kate", "Edit in Kate"));
        kateBtn->setProperty("ptChip", true);
        pTop->addWidget(previewTitle_, 1); pTop->addWidget(saveFileBtn_); pTop->addWidget(kateBtn);
        rl->addLayout(pTop);

        previewStack_ = new QStackedWidget;
        textEd_ = new QPlainTextEdit;
        auto *imgCard = pt::makeCheckerboardPreview(imgLbl_, 280);
        previewStack_->addWidget(textEd_);
        previewStack_->addWidget(imgCard);
        rl->addWidget(previewStack_, 1);
        split->addWidget(rightCard);
        split->setStretchFactor(0, 1);
        split->setStretchFactor(1, 1);
        wl->addWidget(split, 1);

        mainStack_->addWidget(work);
        root->addWidget(mainStack_, 1);

        statusLbl_ = new QLabel(pt::tr("Готово · двічі клацніть по вкладеному архіву, щоб зайти всередину.",
                                       "Ready · double-click any nested archive to drill inside."));
        statusLbl_->setProperty("ptMuted", true);
        root->addWidget(statusLbl_);

        connect(openBtn, &QPushButton::clicked, this, [this] {
            openRootArchive(QFileDialog::getOpenFileName(this, pt::tr("Вибрати архів", "Open Archive")));
        });
        connect(upBtn_, &QPushButton::clicked, this, &ArchiveExplorer::goUpLevel);
        connect(repackBtn_, &QPushButton::clicked, this, &ArchiveExplorer::saveAndRepackAll);
        connect(filterEd_, &QLineEdit::textChanged, this, &ArchiveExplorer::refreshView);
        connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *cur) {
            if (cur) previewFile(cur->data(0, Qt::UserRole).toString());
        });
        connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *it) {
            const QString p = it->data(0, Qt::UserRole).toString();
            if (QFileInfo(p).isFile() && isArchiveName(p)) drillInto(p);
        });
        connect(saveFileBtn_, &QPushButton::clicked, this, [this] {
            if (curPreviewFile_.isEmpty() || stack_.isEmpty()) return;
            QSaveFile f(curPreviewFile_);
            if (f.open(QIODevice::WriteOnly)) {
                f.write(textEd_->toPlainText().toUtf8());
                f.commit();
                stack_.last().dirty = true;
                updateDirtyBadge();
                statusLbl_->setText(pt::tr("Збережено у тимчасову копію — натисніть «Зберегти й перепакувати».",
                                           "Saved to staging — click Save & Repack to commit to archive."));
            }
        });
        connect(kateBtn, &QPushButton::clicked, this, [this] {
            const QString p = selectedPath();
            if (QFileInfo(p).isFile() && !stack_.isEmpty()) {
                QProcess::startDetached("kate", {p});
                stack_.last().dirty = true;
                updateDirtyBadge();
            }
        });
        connect(addFBtn, &QPushButton::clicked, this, [this] {
            if (stack_.isEmpty()) return;
            const auto fs = QFileDialog::getOpenFileNames(this, pt::tr("Додати файли в архів", "Add Files to Archive"));
            if (fs.isEmpty()) return;
            QString destDir = stack_.last().workDir;
            const QString sel = selectedPath();
            if (QFileInfo(sel).isDir()) destDir = sel;
            for (const QString &src : fs) {
                const QString dst = destDir + "/" + QFileInfo(src).fileName();
                QFile::remove(dst);
                QFile::copy(src, dst);
            }
            stack_.last().dirty = true;
            refreshView();
        });
        connect(extFBtn, &QPushButton::clicked, this, [this] {
            const QString sel = selectedPath();
            if (!QFileInfo(sel).isFile()) return;
            const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Витягти файл", "Extract File"), QFileInfo(sel).fileName());
            if (!dst.isEmpty()) { QFile::remove(dst); QFile::copy(sel, dst); statusLbl_->setText(pt::tr("Витягнуто: ", "Extracted: ") + dst); }
        });
        connect(delFBtn, &QPushButton::clicked, this, [this] {
            const QString sel = selectedPath();
            if (sel.isEmpty() || stack_.isEmpty()) return;
            QFileInfo fi(sel);
            if (fi.isDir()) QDir(sel).removeRecursively(); else QFile::remove(sel);
            stack_.last().dirty = true;
            refreshView();
        });

        if (!initialArchive.isEmpty()) openRootArchive(initialArchive);
    }

    ~ArchiveExplorer() override { cleanupAll(); }

protected:
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override {
        for (const QUrl &u : e->mimeData()->urls()) {
            if (u.isLocalFile() && isArchiveName(u.toLocalFile())) { openRootArchive(u.toLocalFile()); break; }
        }
        e->acceptProposedAction();
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-archive");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    QString archive;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (!a.startsWith("--")) { archive = a; break; }
    }
    ArchiveExplorer w(archive);
    w.show();
    return app.exec();
}

#include "main.moc"
