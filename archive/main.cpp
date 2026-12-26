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

bool canRepack(const QString &path, QString &err) {
    if (isArchiveName(path)) return true;
    err = pt::tr("Непідтримуваний формат для перепакування: %1", "Unsupported format for repacking: %1")
              .arg(QFileInfo(path).fileName());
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
    if (mtFile.exists()) {
        if (mtFile.open(QIODevice::ReadOnly)) mtBytes = mtFile.readAll();
        if (mtFile.error() != QFileDevice::NoError) {
            err = mtFile.errorString();
            dst.close();
            QFile::remove(tmpOut);
            return false;
        }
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
                const QByteArray bytes = f.readAll();
                if (f.error() != QFileDevice::NoError || !dst.writeFile(rel, bytes)) {
                    err = f.error() != QFileDevice::NoError ? f.errorString() : dst.errorString();
                    ok = false;
                    return;
                }
            }
        }
    };
    walk(srcDir, {});
    if (!dst.close() || !ok) {
        if (err.isEmpty()) err = dst.errorString();
        QFile::remove(tmpOut);
        return false;
    }
    return true;
}

bool repackDir(const QString &srcDir, const QString &targetArchive, QString &err, QString *backupPath = nullptr) {
    if (!canRepack(targetArchive, err)) return false;
    const auto top = QDir(srcDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden, QDir::Name);
    if (top.isEmpty()) {
        err = pt::tr("Архів не може бути порожнім.", "Archive cannot be empty.");
        return false;
    }

    QFileInfo fi(targetArchive);
    const QString tmpOut = fi.dir().filePath(".pt-archive-tmp-" + QUuid::createUuid().toString(QUuid::Id128));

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

    if (fi.exists() && !QFile::setPermissions(tmpOut, fi.permissions())) {
        QFile::remove(tmpOut);
        err = pt::tr("Не вдалося зберегти права доступу до архіву.", "Failed to preserve archive permissions.");
        return false;
    }

    if (backupPath && fi.exists()) {
        const QString base = targetArchive + ".bak";
        QString backup = base;
        for (int n = 1; QFileInfo::exists(backup) || QFileInfo(backup).isSymLink(); ++n)
            backup = base + "." + QString::number(n);
        // QFile::copy refuses to overwrite a destination created after the name check.
        QFile original(targetArchive);
        if (!original.copy(backup)) {
            QFile::remove(tmpOut);
            err = pt::tr("Не вдалося створити резервну копію — оригінал не змінено: %1",
                         "Failed to create backup — original untouched: %1").arg(original.errorString());
            return false;
        }
        *backupPath = backup;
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
    QByteArray previewBytes_;
    QFileSystemWatcher externalEdits_;
    QString appliedFilter_;
    bool switchingItem_ = false;

    QStackedWidget *mainStack_ = nullptr;
    QLabel *crumbLbl_ = nullptr, *dirtyBadge_ = nullptr, *previewTitle_ = nullptr, *statusLbl_ = nullptr;
    QLineEdit *filterEd_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QStackedWidget *previewStack_ = nullptr;
    QPlainTextEdit *textEd_ = nullptr;
    QLabel *imgLbl_ = nullptr;
    QPushButton *upBtn_ = nullptr, *saveFileBtn_ = nullptr, *repackBtn_ = nullptr;
    QPushButton *extractBtn_ = nullptr, *deleteBtn_ = nullptr, *kateBtn_ = nullptr;

    bool hasUnsavedText() const {
        return !curPreviewFile_.isEmpty() && !textEd_->isReadOnly() && textEd_->document()->isModified();
    }

    bool anyDirtyLevel() const {
        for (const auto &l : stack_) if (l.dirty) return true;
        return false;
    }

    bool saveCurrentTextToStaging() {
        if (!hasUnsavedText()) return true;
        // Kate can update the staging file while this editor still shows an older version.
        QFile current(curPreviewFile_);
        if (!current.open(QIODevice::ReadOnly) || current.size() != previewBytes_.size() ||
            current.readAll() != previewBytes_ || current.error() != QFileDevice::NoError) {
            if (QMessageBox::question(this, pt::tr("Файл змінено", "File Changed"),
                    pt::tr("Файл у тимчасовій копії змінено або видалено. Замінити його текстом з редактора?",
                           "The staged file was changed or removed. Replace it with the text in this editor?"),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return false;
        }
        QSaveFile f(curPreviewFile_);
        if (!f.open(QIODevice::WriteOnly)) {
            QMessageBox::warning(this, "Archive Explorer",
                                 pt::tr("Не вдалося відкрити файл для запису: %1", "Failed to open file for writing: %1")
                                     .arg(f.errorString()));
            return false;
        }
        QString text = textEd_->document()->toRawText();
        text.replace(QChar::ParagraphSeparator, '\n');
        if (previewBytes_.contains("\r\n")) text.replace("\n", "\r\n");
        QByteArray data = text.toUtf8();
        if (previewBytes_.startsWith("\xef\xbb\xbf")) data.prepend("\xef\xbb\xbf");
        const bool watched = externalEdits_.files().contains(curPreviewFile_);
        if (watched) externalEdits_.removePath(curPreviewFile_);
        const bool saved = f.write(data) == data.size() && f.commit();
        if (watched) externalEdits_.addPath(curPreviewFile_);
        if (!saved) {
            QMessageBox::warning(this, "Archive Explorer",
                                 pt::tr("Не вдалося зберегти файл: %1", "Failed to save file: %1").arg(f.errorString()));
            return false;
        }
        previewBytes_ = data;
        textEd_->document()->setModified(false);
        stack_.last().dirty = true;
        if (auto *item = tree_->currentItem(); item && item->data(0, Qt::UserRole).toString() == curPreviewFile_)
            item->setText(1, pt::formatBytes(data.size()));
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
        if (ans == QMessageBox::Save) return saveCurrentTextToStaging();
        // Only the successful navigation clears the editor; a failed repack leaves edits recoverable.
        return ans == QMessageBox::Discard;
    }

    void clearPreview() {
        curPreviewFile_.clear();
        previewBytes_.clear();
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
        return ans == QMessageBox::Discard;
    }

    void openRootArchive(const QString &path) {
        if (path.isEmpty()) return;
        if (!QFileInfo(path).isFile()) {
            statusLbl_->setText(pt::tr("Файл архіву недоступний: %1", "Archive file unavailable: %1").arg(path));
            return;
        }
        drillInto(QFileInfo(path).absoluteFilePath(), true);
    }

    void drillInto(const QString &archivePath, bool replaceRoot = false) {
        QString err;
        if (!canRepack(archivePath, err)) {
            QMessageBox::warning(this, "Archive Explorer", err);
            return;
        }
        if (replaceRoot ? !confirmDiscardArchiveChanges() : !ensureInlineTextHandled(false)) return;
        QTemporaryDir td(QDir::tempPath() + "/pt-arc-XXXXXX");
        if (!td.isValid()) {
            QMessageBox::warning(this, "Archive Explorer", td.errorString());
            return;
        }
        if (!safeExtract(archivePath, td.path(), err)) {
            QMessageBox::warning(this, "Archive Explorer", err);
            return;
        }
        // Keep the previous archive and its editor intact until extraction succeeds.
        if (replaceRoot) cleanupAll();
        else clearPreview();
        td.setAutoRemove(false);
        stack_.append({archivePath, td.path(), false});
        const QSignalBlocker blockFilter(filterEd_);
        filterEd_->clear();
        refreshView();
        mainStack_->setCurrentIndex(1);
        tree_->setFocus();
        statusLbl_->setText(pt::tr("Виберіть файл для перегляду. Enter відкриває вкладений архів.",
                                   "Select a file to preview it. Press Enter to open a nested archive."));
    }

    void goUpLevel() {
        if (stack_.size() <= 1) return;
        if (!ensureInlineTextHandled(false)) return;
        const auto &top = stack_.last();
        if (top.dirty) {
            QString err;
            if (!repackDir(top.workDir, top.archiveFile, err)) {
                QMessageBox::warning(this, "Archive Explorer", err);
                return;
            }
            stack_[stack_.size() - 2].dirty = true;
        }
        clearPreview();
        const auto previous = stack_.takeLast();
        QDir(previous.workDir).removeRecursively();
        const QSignalBlocker blockFilter(filterEd_);
        filterEd_->clear();
        refreshView(previous.archiveFile);
        tree_->setFocus();
        statusLbl_->clear();
    }

    bool saveAndRepackAll() {
        if (stack_.isEmpty()) return false;
        if (!ensureInlineTextHandled(true)) return false;
        QString backup;
        for (qsizetype i = stack_.size() - 1; i >= 0; --i) {
            if (!stack_[i].dirty) continue;
            QString err;
            if (!repackDir(stack_[i].workDir, stack_[i].archiveFile, err, i == 0 ? &backup : nullptr)) {
                updateDirtyBadge();
                QMessageBox::warning(this, "Archive Explorer", err);
                return false;
            }
            if (i > 0) stack_[i - 1].dirty = true;
        }
        // Nested writes only update staging; the root replacement commits the whole stack.
        for (auto &level : stack_) level.dirty = false;
        updateDirtyBadge();
        statusLbl_->setText(backup.isEmpty()
            ? pt::tr("Архів збережено.", "Archive saved.")
            : pt::tr("Архів збережено. Резервна копія: %1", "Archive saved. Backup: %1").arg(backup));
        return true;
    }

    void updateDirtyBadge() {
        const bool dirty = anyDirtyLevel() || hasUnsavedText();
        dirtyBadge_->setVisible(dirty);
        repackBtn_->setEnabled(dirty);
        saveFileBtn_->setEnabled(hasUnsavedText());
    }

    void updateEntryActions() {
        const QString path = selectedPath();
        const bool isFile = !path.isEmpty() && QFileInfo(path).isFile();
        kateBtn_->setEnabled(isFile);
        extractBtn_->setEnabled(isFile);
        deleteBtn_->setEnabled(!path.isEmpty());
    }

    void refreshView(const QString &restore = {}) {
        if (stack_.isEmpty()) return;
        QStringList crumbs;
        for (const auto &l : stack_) crumbs << QFileInfo(l.archiveFile).fileName();
        crumbLbl_->setText(crumbs.join("  ›  "));
        crumbLbl_->setToolTip(crumbLbl_->text().toHtmlEscaped());
        upBtn_->setEnabled(stack_.size() > 1);
        updateDirtyBadge();

        const QString previous = restore.isEmpty() ? selectedPath() : restore;
        QTreeWidgetItem *match = nullptr;
        switchingItem_ = true;
        tree_->clear();
        const QString rootDir = stack_.last().workDir;
        appliedFilter_ = filterEd_->text();
        const QString filter = appliedFilter_.trimmed().toLower();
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
                    else {
                        if (!filter.isEmpty()) item->setExpanded(true);
                        if (fi.absoluteFilePath() == previous) match = item;
                    }
                } else if (matches) {
                    auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
                    item->setIcon(0, isArchiveName(fi.fileName()) ? QIcon::fromTheme("package-x-generic") : ip.icon(fi));
                    item->setText(0, fi.fileName());
                    item->setText(1, pt::formatBytes(fi.size()));
                    item->setData(0, Qt::UserRole, fi.absoluteFilePath());
                    item->setToolTip(0, fi.fileName().toHtmlEscaped());
                    if (fi.absoluteFilePath() == previous) match = item;
                }
            }
        };
        populate(rootDir, nullptr);
        if (match) {
            tree_->setCurrentItem(match);
            tree_->scrollToItem(match);
            if (curPreviewFile_ != previous) previewFile(previous);
        } else {
            clearPreview();
            if (!filter.isEmpty() && !tree_->topLevelItemCount())
                previewTitle_->setText(pt::tr("Нічого не знайдено", "No matching entries"));
        }
        switchingItem_ = false;
        updateEntryActions();
    }

    QString selectedPath() const {
        auto *it = tree_->currentItem();
        return it && it->isSelected() ? it->data(0, Qt::UserRole).toString() : QString();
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
            textEd_->setPlainText(pt::tr("Натисніть Enter або двічі клацніть, щоб відкрити вкладений архів.",
                                         "Press Enter or double-click to open this nested archive."));
            textEd_->setReadOnly(true);
            previewStack_->setCurrentIndex(0);
            return;
        }
        QFile f(path);
        if (fi.size() < 2 * 1024 * 1024 && f.open(QIODevice::ReadOnly)) {
            const QByteArray raw = f.readAll();
            if (f.error() != QFileDevice::NoError || raw.size() != fi.size()) {
                textEd_->setPlainText(pt::tr("Не вдалося прочитати файл повністю.", "Could not read the entire file."));
                return;
            }
            if (!raw.contains('\0')) {
                QStringDecoder utf8Dec(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
                const QString decoded = utf8Dec.decode(raw);
                if (utf8Dec.hasError()) {
                    textEd_->setReadOnly(true);
                    textEd_->setPlainText(QString::fromLatin1(raw));
                    textEd_->document()->setModified(false);
                    statusLbl_->setText(pt::tr("Кодування не UTF-8 — відкрито лише для перегляду (скористайтесь Kate для редагування).",
                                               "Non-UTF-8 encoding — opened read-only (use Edit in Kate to preserve encoding)."));
                } else {
                    curPreviewFile_ = path;
                    previewBytes_ = raw;
                    textEd_->setReadOnly(false);
                    textEd_->setPlainText(decoded);
                    textEd_->document()->setModified(false);
                }
                previewStack_->setCurrentIndex(0);
                return;
            }
        }
        textEd_->setReadOnly(true);
        textEd_->setPlainText(pt::tr("Перегляд недоступний (%1). Відкрийте файл у Kate або витягніть його.",
                                     "Preview unavailable (%1). Open in Kate or extract the file.").arg(pt::formatBytes(fi.size())));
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
        openBtn->setShortcut(QKeySequence::Open);
        repackBtn_->setShortcut(QKeySequence::Save);
        repackBtn_->setEnabled(false);
        root->addWidget(pt::makeHeader(
            "package-x-generic",
            pt::tr("Провідник вкладених архівів", "Nested Archive Explorer & Editor"),
            pt::tr("Зміни залишаються в тимчасовій копії до перепакування. Оригінал зберігається у файлі .bak.",
                   "Edits stay in a working copy until you repack. The original is backed up as .bak."),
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
        upBtn_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Up));
        crumbLbl_ = new QLabel;
        crumbLbl_->setProperty("ptSection", true);
        crumbLbl_->setTextFormat(Qt::PlainText);
        crumbLbl_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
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
        filterEd_->setAccessibleName(pt::tr("Фільтр файлів", "Filter entries"));
        auto *find = new QShortcut(QKeySequence::Find, work);
        connect(find, &QShortcut::activated, filterEd_, [this] { filterEd_->setFocus(); filterEd_->selectAll(); });
        tree_->setAccessibleName(pt::tr("Вміст архіву", "Archive contents"));
        tree_->setTextElideMode(Qt::ElideMiddle);
        tree_->header()->setStretchLastSection(false);
        tree_->setHeaderLabels({pt::tr("Ім’я", "Name"), pt::tr("Розмір", "Size")});
        tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        tree_->setAlternatingRowColors(true);
        auto *tBtns = new QHBoxLayout;
        auto *addFBtn = new QPushButton(QIcon::fromTheme("list-add"), pt::tr("Додати…", "Add…"));
        extractBtn_ = new QPushButton(QIcon::fromTheme("archive-extract"), pt::tr("Витягти…", "Extract…"));
        deleteBtn_ = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Видалити", "Delete"));
        deleteBtn_->setProperty("ptDanger", true);
        auto *del = new QShortcut(QKeySequence::Delete, tree_);
        del->setContext(Qt::WidgetShortcut);
        connect(del, &QShortcut::activated, deleteBtn_, &QPushButton::click);
        tBtns->addWidget(addFBtn); tBtns->addWidget(extractBtn_); tBtns->addWidget(deleteBtn_);
        ll->addWidget(filterEd_); ll->addWidget(tree_, 1); ll->addLayout(tBtns);
        split->addWidget(leftCard);

        auto *rightCard = pt::makeCard();
        auto *rl = new QVBoxLayout(rightCard);
        rl->setContentsMargins(12, 10, 12, 10);
        rl->setSpacing(8);
        auto *pTop = new QHBoxLayout;
        previewTitle_ = new QLabel(pt::tr("Перегляд і редагування", "Preview & Inline Editor"));
        previewTitle_->setProperty("ptSection", true);
        previewTitle_->setTextFormat(Qt::PlainText);
        previewTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        saveFileBtn_ = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("До копії", "Stage Edits"));
        saveFileBtn_->setToolTip(pt::tr("Зберегти текст у тимчасовій копії без перепакування",
                                       "Save text to the working copy without repacking"));
        saveFileBtn_->setProperty("ptChip", true);
        saveFileBtn_->setEnabled(false);
        kateBtn_ = new QPushButton(QIcon::fromTheme("kate"), pt::tr("У Kate", "Edit in Kate"));
        kateBtn_->setProperty("ptChip", true);
        pTop->addWidget(previewTitle_, 1); pTop->addWidget(saveFileBtn_); pTop->addWidget(kateBtn_);
        rl->addLayout(pTop);

        previewStack_ = new QStackedWidget;
        textEd_ = new QPlainTextEdit;
        textEd_->setAccessibleName(previewTitle_->text());
        textEd_->setReadOnly(true);
        textEd_->setPlaceholderText(pt::tr("Виберіть файл в архіві.", "Select a file in the archive."));
        auto *imgCard = pt::makeCheckerboardPreview(imgLbl_, 180);
        auto *imageScroll = new QScrollArea;
        imageScroll->setWidgetResizable(true);
        imageScroll->setWidget(imgCard);
        imageScroll->setFrameShape(QFrame::NoFrame);
        previewStack_->addWidget(textEd_);
        previewStack_->addWidget(imageScroll);
        rl->addWidget(previewStack_, 1);
        split->addWidget(rightCard);
        split->setStretchFactor(0, 1);
        split->setStretchFactor(1, 1);
        wl->addWidget(split, 1);

        mainStack_->addWidget(work);
        root->addWidget(mainStack_, 1);

        statusLbl_ = new QLabel;
        statusLbl_->setWordWrap(true);
        statusLbl_->setTextFormat(Qt::PlainText);
        statusLbl_->setProperty("ptMuted", true);
        root->addWidget(statusLbl_);

        connect(openBtn, &QPushButton::clicked, this, [this] {
            openRootArchive(QFileDialog::getOpenFileName(this, pt::tr("Вибрати архів", "Open Archive")));
        });
        connect(upBtn_, &QPushButton::clicked, this, &ArchiveExplorer::goUpLevel);
        connect(repackBtn_, &QPushButton::clicked, this, [this] { saveAndRepackAll(); });
        connect(filterEd_, &QLineEdit::textChanged, this, [this] {
            if (!ensureInlineTextHandled(true)) {
                const QSignalBlocker blocker(filterEd_);
                filterEd_->setText(appliedFilter_);
                return;
            }
            refreshView();
        });
        connect(textEd_->document(), &QTextDocument::modificationChanged, this, [this](bool) {
            updateDirtyBadge();
        });
        connect(tree_, &QTreeWidget::itemSelectionChanged, this, &ArchiveExplorer::updateEntryActions);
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
            updateEntryActions();
        });
        connect(tree_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *it) {
            if (!it || it != tree_->currentItem() || !it->isSelected()) return;
            const QString p = it->data(0, Qt::UserRole).toString();
            if (QFileInfo(p).isFile() && isArchiveName(p)) drillInto(p);
        });
        connect(saveFileBtn_, &QPushButton::clicked, this, [this] { saveCurrentTextToStaging(); });
        connect(&externalEdits_, &QFileSystemWatcher::fileChanged, this, [this](const QString &path) {
            // A save in Kate may replace the inode and remove its watch. Keep tracking
            // the new file even after an earlier Save & Repack cleared the dirty flag.
            for (auto &level : stack_) {
                if (!path.startsWith(level.workDir + '/')) continue;
                if (QFileInfo(path).isFile() && !externalEdits_.files().contains(path)) externalEdits_.addPath(path);
                if (path == curPreviewFile_ && !hasUnsavedText() && QFileInfo(path).isFile())
                    previewFile(path);
                level.dirty = true;
                updateDirtyBadge();
                statusLbl_->setText(pt::tr("Файл у тимчасовій копії змінено: %1",
                                           "Working copy changed: %1").arg(QFileInfo(path).fileName()));
                break;
            }
        });
        connect(kateBtn_, &QPushButton::clicked, this, [this] {
            const QString p = selectedPath();
            if (!QFileInfo(p).isFile() || stack_.isEmpty()) return;
            if (hasUnsavedText() && !saveCurrentTextToStaging()) return;
            if (!QProcess::startDetached("kate", {p})) {
                statusLbl_->setText(pt::tr("Не вдалося запустити Kate.", "Could not start Kate."));
                return;
            }
            if (!externalEdits_.files().contains(p)) externalEdits_.addPath(p);
            statusLbl_->setText(pt::tr("Збережіть файл у Kate перед перепакуванням або виходом з архіву.",
                                       "Save the file in Kate before repacking or leaving this archive."));
            stack_.last().dirty = true;
            updateDirtyBadge();
        });
        connect(addFBtn, &QPushButton::clicked, this, [this] {
            if (stack_.isEmpty()) return;
            const auto fs = QFileDialog::getOpenFileNames(this, pt::tr("Додати файли в архів", "Add Files to Archive"));
            if (fs.isEmpty() || !ensureInlineTextHandled(true)) return;
            QString destDir = stack_.last().workDir;
            const QString sel = selectedPath();
            if (QFileInfo(sel).isDir()) destDir = sel;
            int added = 0;
            for (const QString &src : fs) {
                const QString dst = destDir + "/" + QFileInfo(src).fileName();
                const QFileInfo existing(dst);
                if (existing.isDir()) {
                    QMessageBox::warning(this, "Archive Explorer",
                        pt::tr("Тека «%1» вже існує.", "A folder named \"%1\" already exists.").arg(existing.fileName()));
                    continue;
                }
                const bool replace = existing.exists() || existing.isSymLink();
                if (replace) {
                    const auto answer = QMessageBox::question(
                        this, pt::tr("Замінити файл?", "Replace File?"),
                        pt::tr("Замінити «%1» в архіві файлом «%2»?", "Replace \"%1\" in the archive with \"%2\"?")
                            .arg(QDir(stack_.last().workDir).relativeFilePath(dst), src),
                        QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::No);
                    if (answer == QMessageBox::Cancel) break;
                    if (answer != QMessageBox::Yes) continue;
                }
                const QString tmp = replace ? destDir + "/.pt-add-" + QUuid::createUuid().toString(QUuid::Id128) : dst;
                bool copied = QFile::copy(src, tmp);
                if (copied && replace && ::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(dst).constData()) != 0) {
                    QFile::remove(tmp);
                    copied = false;
                }
                if (!copied) {
                    QMessageBox::warning(this, "Archive Explorer",
                                         pt::tr("Не вдалося додати файл: %1", "Failed to add file: %1").arg(QFileInfo(src).fileName()));
                    continue;
                }
                ++added;
            }
            if (added > 0) {
                stack_.last().dirty = true;
                clearPreview();
                refreshView();
                statusLbl_->setText(pt::tr("Додано файлів до тимчасової копії: %1", "Files added to the working copy: %1").arg(added));
            }
        });
        connect(extractBtn_, &QPushButton::clicked, this, [this] {
            const QString sel = selectedPath();
            if (!QFileInfo(sel).isFile()) return;
            const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Витягти файл", "Extract File"), QFileInfo(sel).fileName());
            if (dst.isEmpty()) return;
            const QFileInfo destination(dst);
            if (destination.absoluteFilePath() == stack_.first().archiveFile ||
                (destination.exists() && destination.canonicalFilePath() == QFileInfo(stack_.first().archiveFile).canonicalFilePath())) {
                QMessageBox::warning(this, "Archive Explorer", pt::tr("Не можна замінити відкритий архів. Виберіть інший файл.",
                                                                      "Cannot replace the open archive. Choose another file."));
                return;
            }
            if (!ensureInlineTextHandled(true)) return;
            const QString tmp = destination.dir().filePath(".pt-ext-" + QUuid::createUuid().toString(QUuid::Id128));
            const bool copied = QFile::copy(sel, tmp);
            if (!copied || ::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(dst).constData()) != 0) {
                if (copied) QFile::remove(tmp);
                QMessageBox::warning(this, "Archive Explorer",
                                     pt::tr("Не вдалося витягти файл у: %1", "Failed to extract file to: %1").arg(dst));
                return;
            }
            statusLbl_->setText(pt::tr("Витягнуто: ", "Extracted: ") + dst);
        });
        connect(deleteBtn_, &QPushButton::clicked, this, [this] {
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
                                      pt::tr("Видалити «%1» з архіву разом з усіма змінами?", "Delete \"%1\" and its edits from the archive?")
                                          .arg(rootDir.relativeFilePath(sel)),
                                      QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
            // Remove a directory from staging in one move, not a potentially partial recursive delete.
            QTemporaryDir removed(QDir::tempPath() + "/pt-arc-remove-XXXXXX");
            if (!removed.isValid() || !QDir().rename(sel, removed.filePath("entry"))) {
                QMessageBox::warning(this, "Archive Explorer",
                                     pt::tr("Не вдалося видалити елемент.", "Failed to remove entry."));
                return;
            }
            stack_.last().dirty = true;
            clearPreview();
            refreshView();
            statusLbl_->setText(pt::tr("Видалено з тимчасової копії: %1", "Removed from the working copy: %1").arg(rootDir.relativeFilePath(sel)));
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
