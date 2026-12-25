#include <QtWidgets>
#include <QImageReader>
#include <QStringDecoder>
#include <QUuid>
#include <KZip>
#include <cerrno>
#include <cstring>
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

QString processFailureDetail(QProcess &p, const QString &fallback) {
    if (p.error() == QProcess::FailedToStart)
        return pt::tr("Не вдалося запустити bsdtar (встановіть libarchive).", "Failed to start bsdtar (install libarchive).");
    if (p.exitStatus() != QProcess::NormalExit)
        return pt::tr("Процес bsdtar аварійно завершився.", "bsdtar crashed unexpectedly.");
    const QString se = QString::fromUtf8(p.readAllStandardError()).trimmed();
    return se.isEmpty() ? fallback : se;
}

bool safeExtract(const QString &archive, const QString &destDir, QString &err) {
    if (QStandardPaths::findExecutable("bsdtar").isEmpty()) {
        err = pt::tr("Не знайдено bsdtar (пакунок libarchive).", "bsdtar (libarchive) was not found.");
        return false;
    }

    // 1. Inspect entry types BEFORE extracting to block symlinks, hardlinks, FIFOs, and device nodes
    QProcess chkMode;
    chkMode.start("bsdtar", {"-tvf", archive});
    if (!chkMode.waitForFinished(30000) || chkMode.exitStatus() != QProcess::NormalExit || chkMode.exitCode() != 0) {
        err = processFailureDetail(chkMode, pt::tr("Не вдалося прочитати заголовок архіву.", "Failed to inspect archive."));
        return false;
    }
    for (const auto &rawLine : QString::fromUtf8(chkMode.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts)) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) continue;
        const QChar mode = line[0];
        if (mode != u'-' && mode != u'd') {
            err = pt::tr("Спеціальні файли, жорсткі або символічні посилання в архіві заборонені з міркувань безпеки.",
                         "Symlinks, hardlinks, FIFOs, and device nodes inside archives are rejected for safety.");
            return false;
        }
    }

    // 2. Inspect entry paths BEFORE extracting to block absolute paths & path traversal
    QProcess chkPaths;
    chkPaths.start("bsdtar", {"-tf", archive});
    if (!chkPaths.waitForFinished(30000) || chkPaths.exitStatus() != QProcess::NormalExit || chkPaths.exitCode() != 0) {
        err = processFailureDetail(chkPaths, pt::tr("Не вдалося прочитати список файлів архіву.", "Failed to list archive entries."));
        return false;
    }
    for (QString line : QString::fromUtf8(chkPaths.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts)) {
        if (line.endsWith('\r')) line.chop(1);
        const QStringList segs = line.split('/', Qt::KeepEmptyParts);
        if (line.startsWith('/') || line.contains('\\') || segs.contains("..")) {
            err = pt::tr("Небезпечний шлях в архіві: ", "Unsafe archive path: ") + line;
            return false;
        }
    }

    // 3. Extract without restoring hostile permissions/ownership
    QProcess p;
    p.start("bsdtar", {"-xf", archive, "--no-same-permissions", "--no-same-owner", "-C", destDir});
    if (!p.waitForFinished(60000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        err = processFailureDetail(p, pt::tr("Помилка розпакування архіву.", "Archive extraction failed."));
        return false;
    }

    // 4. Defense-in-depth post-check + ensure extracted entries are owner-writable for editing & cleanup
    QDirIterator it(destDir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        if (fi.isSymLink()) {
            err = pt::tr("Символічні посилання в архіві заборонені з міркувань безпеки.",
                         "Symlinks inside archives are rejected for safety.");
            return false;
        }
        auto perms = fi.permissions();
        if (fi.isDir()) {
            const auto need = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
            if ((perms & need) != need) QFile::setPermissions(fi.filePath(), perms | need);
        } else {
            const auto need = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
            if ((perms & need) != need) QFile::setPermissions(fi.filePath(), perms | need);
        }
    }
    return true;
}

bool repackEpubWithKZip(const QString &srcDir, const QString &tmpOut, QString &err) {
    KZip dst(tmpOut);
    if (!dst.open(QIODevice::WriteOnly)) {
        err = dst.errorString();
        return false;
    }

    // EPUB OCF requirement: mimetype MUST be first, uncompressed, and without ZIP extra fields
    QByteArray mtBytes("application/epub+zip");
    QFile mtFile(srcDir + "/mimetype");
    if (mtFile.exists() && mtFile.open(QIODevice::ReadOnly)) {
        mtBytes = mtFile.readAll();
    }
    dst.setCompression(KZip::NoCompression);
    dst.setExtraField(KZip::NoExtraField);
    if (!dst.writeFile("mimetype", mtBytes)) {
        err = dst.errorString();
        dst.close();
        QFile::remove(tmpOut);
        return false;
    }
    dst.setExtraField(KZip::DefaultExtraField);
    dst.setCompression(KZip::DeflateCompression);

    bool ok = true;
    std::function<void(const QString &, const QString &)> walk = [&](const QString &dirPath, const QString &prefix) {
        if (!ok) return;
        QDir d(dirPath);
        const auto entries = d.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name);
        if (entries.isEmpty() && !prefix.isEmpty()) {
            if (!dst.writeDir(prefix)) { err = dst.errorString(); ok = false; }
            return;
        }
        for (const QFileInfo &fi : entries) {
            if (!ok) return;
            const QString rel = prefix.isEmpty() ? fi.fileName() : (prefix + "/" + fi.fileName());
            if (fi.isDir()) {
                walk(fi.absoluteFilePath(), rel);
            } else if (rel != "mimetype") {
                QFile f(fi.absoluteFilePath());
                if (!f.open(QIODevice::ReadOnly)) {
                    err = pt::tr("Не вдалося прочитати файл: ", "Failed to read file: ") + rel;
                    ok = false;
                    return;
                }
                if (!dst.writeFile(rel, f.readAll())) {
                    err = dst.errorString();
                    ok = false;
                    return;
                }
            }
        }
    };
    walk(srcDir, {});
    if (!ok || !dst.close()) {
        if (err.isEmpty()) err = dst.errorString();
        QFile::remove(tmpOut);
        return false;
    }
    return true;
}

bool repackDir(const QString &srcDir, const QString &targetArchive, bool makeBackup, QString &err) {
    if (!isArchiveName(targetArchive)) {
        err = pt::tr("Непідтримуваний формат для перепакування: %1", "Unsupported format for repacking: %1")
                  .arg(QFileInfo(targetArchive).fileName());
        return false;
    }
    const auto top = QDir(srcDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden, QDir::Name);
    if (top.isEmpty()) {
        err = pt::tr("Архів не може бути порожнім.", "Archive cannot be empty.");
        return false;
    }

    QFileInfo fi(targetArchive);
    const QString tmpOut = fi.dir().filePath(".pt-archive-tmp-" + QUuid::createUuid().toString(QUuid::Id128).left(8) + "-" + fi.fileName());

    if (targetArchive.endsWith(".epub", Qt::CaseInsensitive)) {
        if (!repackEpubWithKZip(srcDir, tmpOut, err)) return false;
    } else {
        if (QStandardPaths::findExecutable("bsdtar").isEmpty()) {
            err = pt::tr("Не знайдено bsdtar (пакунок libarchive).", "bsdtar (libarchive) was not found.");
            return false;
        }
        // Pass top-level names NUL-delimited via stdin (--null -T -) to prevent -flag or @archive injection
        QStringList args{"-cf", tmpOut};
        args << tarFormatArgs(targetArchive) << "-C" << srcDir << "--null" << "-T" << "-";

        QProcess p;
        p.start("bsdtar", args);
        if (!p.waitForStarted(10000)) {
            err = processFailureDetail(p, pt::tr("Не вдалося запустити bsdtar.", "Failed to start bsdtar."));
            return false;
        }
        QByteArray manifest;
        for (const auto &e : top) {
            manifest.append(QFile::encodeName(e));
            manifest.append('\0');
        }
        p.write(manifest);
        p.closeWriteChannel();
        if (!p.waitForFinished(120000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            QFile::remove(tmpOut);
            err = processFailureDetail(p, pt::tr("Помилка перепакування архіву.", "Archive repacking failed."));
            return false;
        }
    }

    if (fi.exists()) {
        QFile::setPermissions(tmpOut, QFile::permissions(targetArchive));
    }

    if (makeBackup && fi.exists()) {
        const QString backup = targetArchive + ".bak";
        const QString tmpBak = fi.dir().filePath(".pt-archive-bak-" + QUuid::createUuid().toString(QUuid::Id128).left(8));
        if (!QFile::copy(targetArchive, tmpBak)) {
            QFile::remove(tmpOut);
            QFile::remove(tmpBak);
            err = pt::tr("Не вдалося створити резервну копію .bak — оригінал не змінено.",
                         "Failed to create .bak backup — original untouched.");
            return false;
        }
        if (::rename(QFile::encodeName(tmpBak).constData(), QFile::encodeName(backup).constData()) != 0) {
            const QString reason = QString::fromLocal8Bit(std::strerror(errno));
            QFile::remove(tmpOut);
            QFile::remove(tmpBak);
            err = pt::tr("Не вдалося зберегти резервну копію .bak: %1", "Failed to save .bak backup: %1").arg(reason);
            return false;
        }
    }

    if (::rename(QFile::encodeName(tmpOut).constData(), QFile::encodeName(targetArchive).constData()) != 0) {
        const QString reason = QString::fromLocal8Bit(std::strerror(errno));
        QFile::remove(tmpOut);
        err = pt::tr("Не вдалося атомарно замінити архів: %1", "Atomic replace failed: %1").arg(reason);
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
    bool switchingItem_ = false;

    QStackedWidget *mainStack_ = nullptr;
    QLabel *crumbLbl_ = nullptr, *dirtyBadge_ = nullptr, *previewTitle_ = nullptr, *statusLbl_ = nullptr;
    QLineEdit *filterEd_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QStackedWidget *previewStack_ = nullptr;
    QPlainTextEdit *textEd_ = nullptr;
    QLabel *imgLbl_ = nullptr;
    QPushButton *upBtn_ = nullptr, *saveFileBtn_ = nullptr, *repackBtn_ = nullptr;

    bool hasUnsavedText() const {
        return !curPreviewFile_.isEmpty() && !textEd_->isReadOnly() && textEd_->document()->isModified();
    }

    bool anyDirtyLevel() const {
        for (const auto &l : stack_) if (l.dirty) return true;
        return false;
    }

    bool saveCurrentTextToStaging() {
        if (curPreviewFile_.isEmpty() || stack_.isEmpty() || textEd_->isReadOnly()) return true;
        QSaveFile f(curPreviewFile_);
        if (!f.open(QIODevice::WriteOnly)) {
            QMessageBox::warning(this, "Archive Explorer",
                                 pt::tr("Не вдалося відкрити файл для запису: %1", "Failed to open file for writing: %1")
                                     .arg(f.errorString()));
            return false;
        }
        const QByteArray data = textEd_->toPlainText().toUtf8();
        if (f.write(data) != data.size() || !f.commit()) {
            QMessageBox::warning(this, "Archive Explorer",
                                 pt::tr("Не вдалося зберегти файл: %1", "Failed to save file: %1").arg(f.errorString()));
            return false;
        }
        textEd_->document()->setModified(false);
        stack_.last().dirty = true;
        updateDirtyBadge();
        statusLbl_->setText(pt::tr("Збережено у тимчасову копію — натисніть «Зберегти й перепакувати».",
                                   "Saved to staging — click Save & Repack to commit to archive."));
        return true;
    }

    bool ensureInlineTextHandled(bool autoSave) {
        if (!hasUnsavedText()) return true;
        if (autoSave) return saveCurrentTextToStaging();
        const auto ans = QMessageBox::question(
            this, pt::tr("Незбережені зміни", "Unsaved Changes"),
            pt::tr("Файл «%1» було змінено. Зберегти зміни у тимчасову копію?",
                   "File \"%1\" has unsaved edits. Save changes to staging?")
                .arg(QFileInfo(curPreviewFile_).fileName()),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
        if (ans == QMessageBox::Cancel) return false;
        if (ans == QMessageBox::Save) return saveCurrentTextToStaging();
        textEd_->document()->setModified(false);
        updateDirtyBadge();
        return true;
    }

    void clearPreview() {
        curPreviewFile_.clear();
        saveFileBtn_->setEnabled(false);
        previewTitle_->setText(pt::tr("Перегляд і редагування", "Preview & Inline Editor"));
        textEd_->setReadOnly(true);
        textEd_->clear();
        textEd_->document()->setModified(false);
        previewStack_->setCurrentIndex(0);
    }

    void cleanupAll() {
        clearPreview();
        for (const auto &lvl : stack_) QDir(lvl.workDir).removeRecursively();
        stack_.clear();
    }

    bool confirmDiscardArchiveChanges() {
        if (!hasUnsavedText() && !anyDirtyLevel()) return true;
        const auto ans = QMessageBox::question(
            this, pt::tr("Незбережені зміни в архіві", "Unsaved Archive Changes"),
            pt::tr("В архіві є незбережені зміни. Перепакувати архів перед продовженням?",
                   "This archive has unsaved changes. Save & Repack before continuing?"),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
        if (ans == QMessageBox::Cancel) return false;
        if (ans == QMessageBox::Save) return saveAndRepackAll();
        textEd_->document()->setModified(false);
        return true;
    }

    void openRootArchive(const QString &path) {
        if (path.isEmpty() || !QFileInfo::exists(path)) return;
        if (!stack_.isEmpty() && !confirmDiscardArchiveChanges()) return;
        cleanupAll();
        if (!drillInto(path)) {
            mainStack_->setCurrentIndex(0);
            updateDirtyBadge();
            return;
        }
        mainStack_->setCurrentIndex(1);
    }

    bool drillInto(const QString &archivePath) {
        if (!ensureInlineTextHandled(false)) return false;
        QTemporaryDir td(QDir::tempPath() + "/pt-arc-XXXXXX");
        if (!td.isValid()) return false;
        td.setAutoRemove(false);
        QString err;
        if (!safeExtract(archivePath, td.path(), err)) {
            QDir(td.path()).removeRecursively();
            QMessageBox::warning(this, "Archive Explorer", err);
            return false;
        }
        clearPreview();
        stack_.append({archivePath, td.path(), false});
        refreshView();
        return true;
    }

    void goUpLevel() {
        if (stack_.size() <= 1) return;
        if (!ensureInlineTextHandled(false)) return;
        clearPreview();
        const auto top = stack_.takeLast();
        if (top.dirty) {
            QString err;
            if (!repackDir(top.workDir, top.archiveFile, false, err)) {
                QMessageBox::warning(this, "Archive Explorer", err);
                stack_.append(top);
                refreshView();
                return;
            }
            stack_.last().dirty = true;
        }
        QDir(top.workDir).removeRecursively();
        refreshView();
    }

    bool saveAndRepackAll() {
        if (stack_.isEmpty()) return false;
        if (!ensureInlineTextHandled(true)) return false;
        for (int i = stack_.size() - 1; i >= 0; --i) {
            QString err;
            const bool isRoot = (i == 0);
            if (!repackDir(stack_[i].workDir, stack_[i].archiveFile, isRoot, err)) {
                QMessageBox::warning(this, "Archive Explorer", err);
                return false;
            }
            stack_[i].dirty = false;
        }
        updateDirtyBadge();
        statusLbl_->setText(pt::tr("Архів безпечно перепаковано (резервна копія .bak збережена).",
                                   "Archive safely repacked (.bak backup saved)."));
        return true;
    }

    void updateDirtyBadge() {
        dirtyBadge_->setVisible(anyDirtyLevel() || hasUnsavedText());
        repackBtn_->setEnabled(!stack_.isEmpty() && isArchiveName(stack_.first().archiveFile));
    }

    void refreshView() {
        if (stack_.isEmpty()) return;
        QStringList crumbs;
        for (const auto &l : stack_) crumbs << QFileInfo(l.archiveFile).fileName();
        crumbLbl_->setText(crumbs.join("  ›  "));
        upBtn_->setEnabled(stack_.size() > 1);
        updateDirtyBadge();

        switchingItem_ = true;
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
        switchingItem_ = false;
        if (!curPreviewFile_.isEmpty() && !QFileInfo::exists(curPreviewFile_)) clearPreview();
    }

    QString selectedPath() const {
        auto *it = tree_->currentItem();
        return it ? it->data(0, Qt::UserRole).toString() : QString();
    }

    void previewFile(const QString &path) {
        clearPreview();
        QFileInfo fi(path);
        if (!fi.isFile()) {
            previewTitle_->setText(fi.fileName());
            return;
        }
        previewTitle_->setText(fi.fileName() + "  ·  " + pt::formatBytes(fi.size()));
        const QString ext = fi.suffix().toLower();
        if (QStringList({"png", "jpg", "jpeg", "webp", "bmp", "gif", "svg"}).contains(ext)) {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            const QImage img = reader.read();
            if (!img.isNull()) {
                imgLbl_->setPixmap(pt::compositeOnCheckerboard(img, {440, 340}));
                previewStack_->setCurrentIndex(1);
                return;
            }
            if (ext != "svg") {
                textEd_->setReadOnly(true);
                textEd_->setPlainText(pt::tr("Не вдалося відобразити зображення (%1).", "Could not render image (%1).")
                                          .arg(reader.errorString()));
                previewStack_->setCurrentIndex(0);
                return;
            }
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
                QStringDecoder utf8Dec(QStringDecoder::Utf8);
                const QString decoded = utf8Dec.decode(raw);
                if (utf8Dec.hasError()) {
                    textEd_->setReadOnly(true);
                    textEd_->setPlainText(QString::fromLatin1(raw));
                    textEd_->document()->setModified(false);
                    statusLbl_->setText(pt::tr("Кодування не UTF-8 — відкрито лише для перегляду (скористайтесь Kate для редагування).",
                                               "Non-UTF-8 encoding — opened read-only (use Edit in Kate to preserve encoding)."));
                } else {
                    curPreviewFile_ = path;
                    textEd_->setReadOnly(false);
                    textEd_->setPlainText(decoded);
                    textEd_->document()->setModified(false);
                    saveFileBtn_->setEnabled(true);
                }
                previewStack_->setCurrentIndex(0);
                return;
            }
        }
        textEd_->setReadOnly(true);
        textEd_->setPlainText(pt::tr("Бінарний файл (%1). Скористайтесь кнопкою «У Kate» або «Витягти».",
                                     "Binary file (%1). Use Edit in Kate or Extract.").arg(pt::formatBytes(fi.size())));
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
        textEd_->setReadOnly(true);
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
        connect(repackBtn_, &QPushButton::clicked, this, [this] { saveAndRepackAll(); });
        connect(filterEd_, &QLineEdit::textChanged, this, [this] {
            if (hasUnsavedText()) saveCurrentTextToStaging();
            refreshView();
        });
        connect(textEd_->document(), &QTextDocument::modificationChanged, this, [this](bool) {
            updateDirtyBadge();
        });
        connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *cur, QTreeWidgetItem *prev) {
            if (switchingItem_) return;
            if (!ensureInlineTextHandled(false)) {
                switchingItem_ = true;
                tree_->setCurrentItem(prev);
                switchingItem_ = false;
                return;
            }
            if (cur) previewFile(cur->data(0, Qt::UserRole).toString());
            else clearPreview();
        });
        connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *it) {
            if (!it) return;
            const QString p = it->data(0, Qt::UserRole).toString();
            if (QFileInfo(p).isFile() && isArchiveName(p)) drillInto(p);
        });
        connect(saveFileBtn_, &QPushButton::clicked, this, [this] { saveCurrentTextToStaging(); });
        connect(kateBtn, &QPushButton::clicked, this, [this] {
            const QString p = selectedPath();
            if (!QFileInfo(p).isFile() || stack_.isEmpty()) return;
            if (hasUnsavedText() && !saveCurrentTextToStaging()) return;
            if (!QProcess::startDetached("kate", {p})) {
                QDesktopServices::openUrl(QUrl::fromLocalFile(p));
            }
            stack_.last().dirty = true;
            updateDirtyBadge();
        });
        connect(addFBtn, &QPushButton::clicked, this, [this] {
            if (stack_.isEmpty()) return;
            const auto fs = QFileDialog::getOpenFileNames(this, pt::tr("Додати файли в архів", "Add Files to Archive"));
            if (fs.isEmpty()) return;
            QString destDir = stack_.last().workDir;
            const QString sel = selectedPath();
            if (QFileInfo(sel).isDir()) destDir = sel;
            int added = 0;
            for (const QString &src : fs) {
                const QString dst = destDir + "/" + QFileInfo(src).fileName();
                const QString tmp = destDir + "/.pt-add-" + QUuid::createUuid().toString(QUuid::Id128).left(8);
                if (!QFile::copy(src, tmp) ||
                    ::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(dst).constData()) != 0) {
                    QFile::remove(tmp);
                    QMessageBox::warning(this, "Archive Explorer",
                                         pt::tr("Не вдалося додати файл: %1", "Failed to add file: %1").arg(QFileInfo(src).fileName()));
                } else {
                    ++added;
                }
            }
            if (added > 0) {
                stack_.last().dirty = true;
                refreshView();
            }
        });
        connect(extFBtn, &QPushButton::clicked, this, [this] {
            const QString sel = selectedPath();
            if (!QFileInfo(sel).isFile()) return;
            const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Витягти файл", "Extract File"), QFileInfo(sel).fileName());
            if (dst.isEmpty()) return;
            const QString tmp = QFileInfo(dst).dir().filePath(".pt-ext-" + QUuid::createUuid().toString(QUuid::Id128).left(8));
            if (!QFile::copy(sel, tmp) ||
                ::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(dst).constData()) != 0) {
                QFile::remove(tmp);
                QMessageBox::warning(this, "Archive Explorer",
                                     pt::tr("Не вдалося витягти файл у: %1", "Failed to extract file to: %1").arg(dst));
                return;
            }
            statusLbl_->setText(pt::tr("Витягнуто: ", "Extracted: ") + dst);
        });
        connect(delFBtn, &QPushButton::clicked, this, [this] {
            const QString sel = selectedPath();
            if (sel.isEmpty() || stack_.isEmpty()) return;
            const QDir rootDir(stack_.last().workDir);
            const auto topEntries = rootDir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
            if (topEntries.size() == 1 && QFileInfo(sel).dir().canonicalPath() == rootDir.canonicalPath()) {
                QMessageBox::warning(this, "Archive Explorer",
                                     pt::tr("Не можна видалити останній елемент в архіві.", "Cannot delete the last entry in an archive."));
                return;
            }
            if (QMessageBox::question(this, pt::tr("Видалити з архіву", "Delete Entry"),
                                      pt::tr("Видалити «%1» з архіву?", "Delete \"%1\" from archive?")
                                          .arg(QFileInfo(sel).fileName())) != QMessageBox::Yes) return;
            if (!curPreviewFile_.isEmpty() && (curPreviewFile_ == sel || curPreviewFile_.startsWith(sel + "/"))) {
                clearPreview();
            }
            QFileInfo fi(sel);
            const bool removed = fi.isDir() ? QDir(sel).removeRecursively() : QFile::remove(sel);
            if (!removed) {
                QMessageBox::warning(this, "Archive Explorer",
                                     pt::tr("Не вдалося видалити елемент.", "Failed to remove entry."));
                return;
            }
            stack_.last().dirty = true;
            refreshView();
        });

        if (!initialArchive.isEmpty()) openRootArchive(initialArchive);
    }

    ~ArchiveExplorer() override { cleanupAll(); }

protected:
    void closeEvent(QCloseEvent *e) override {
        if (!confirmDiscardArchiveChanges()) {
            e->ignore();
            return;
        }
        e->accept();
    }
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
    bool endOfOpts = false;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (!endOfOpts && a == "--") { endOfOpts = true; continue; }
        if (endOfOpts || !a.startsWith("--")) { archive = a; break; }
    }
    ArchiveExplorer w(archive);
    w.show();
    return app.exec();
}

#include "main.moc"
