#include <QtWidgets>
#include <QCryptographicHash>
#include "../theme_i18n.h"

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

bool listArchive(const QString &path, QStringList &entries, QString &err) {
    QProcess p;
    p.start("bsdtar", {"-tf", path});
    if (!p.waitForFinished(30000) || p.exitCode() != 0) {
        err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        return false;
    }
    const auto lines = QString::fromUtf8(p.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts);
    for (const auto &line : lines) {
        if (line.startsWith('/') || line.contains("../") || line == ".." || line.contains('\\')) {
            err = pt::tr("Виявлено небезпечний шлях в архіві: ", "Unsafe archive path detected: ") + line;
            return false;
        }
        entries << line;
    }
    return true;
}

bool safeExtract(const QString &archive, const QString &destDir, QString &err) {
    QProcess p;
    p.start("bsdtar", {"-xf", archive, "-C", destDir});
    if (!p.waitForFinished(60000) || p.exitCode() != 0) {
        err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        return false;
    }
    QDirIterator it(destDir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        if (it.fileInfo().isSymLink()) {
            err = pt::tr("Символічні посилання всередині архіву заборонені з міркувань безпеки.",
                         "Symbolic links inside archives are rejected for safety.");
            return false;
        }
    }
    return true;
}

bool repackDir(const QString &srcDir, const QString &targetArchive, QString &err) {
    QFileInfo fi(targetArchive);
    const QString backup = targetArchive + ".bak";
    const QString tmpOut = fi.dir().filePath(".pt-archive-tmp-" + QUuid::createUuid().toString(QUuid::Id128) + "-" + fi.fileName());
    QStringList args{"-cf", tmpOut};
    args << tarFormatArgs(targetArchive);
    args << "-C" << srcDir;
    const auto top = QDir(srcDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden);
    if (top.isEmpty()) { err = "Empty archive"; return false; }
    for (const auto &e : top) args << e;

    QProcess p;
    p.start("bsdtar", args);
    if (!p.waitForFinished(120000) || p.exitCode() != 0) {
        QFile::remove(tmpOut);
        err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        return false;
    }
    QFile::remove(backup);
    if (!QFile::copy(targetArchive, backup)) {
        QFile::remove(tmpOut);
        err = pt::tr("Не вдалося створити резервну копію: ", "Backup failed: ") + backup;
        return false;
    }
    if (::rename(tmpOut.toLocal8Bit().constData(), targetArchive.toLocal8Bit().constData()) != 0) {
        QFile::remove(tmpOut);
        err = pt::tr("Не вдалося замінити архів атомарно.", "Atomic replace failed.");
        return false;
    }
    return true;
}

QByteArray fileHash(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    return h.result();
}

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyTheme(app);
    QString archivePath = app.arguments().value(1);

    QWidget win;
    win.setWindowTitle(pt::tr("Вкладені архіви · KDE PowerToys", "Nested Archive Editor · KDE PowerToys"));
    win.resize(620, 440);
    auto *lay = new QVBoxLayout(&win);
    lay->setContentsMargins(16, 14, 16, 14);
    lay->setSpacing(10);

    auto *top = new QHBoxLayout;
    auto *pathEdit = new QLineEdit(archivePath);
    auto *browse = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Вибрати архів…", "Choose Archive…"));
    top->addWidget(pathEdit, 1);
    top->addWidget(browse);
    lay->addLayout(top);

    auto *list = new QListWidget;
    lay->addWidget(list, 1);

    auto *btns = new QHBoxLayout;
    auto *editBtn = new QPushButton(QIcon::fromTheme("document-edit"), pt::tr("Редагувати вибране (Kate) і перепакувати", "Edit Selected (Kate) & Repack"));
    auto *arkBtn = new QPushButton(QIcon::fromTheme("ark"), pt::tr("Відкрити в Ark", "Open in Ark"));
    btns->addWidget(editBtn);
    btns->addWidget(arkBtn);
    lay->addLayout(btns);

    auto *status = new QLabel(pt::tr("Підтримуються ZIP, EPUB, TAR, TAR.GZ, TAR.XZ, TAR.ZST. Перед перезаписом створюється .bak.",
                                     "Supports ZIP, EPUB, TAR, TAR.GZ, TAR.XZ, TAR.ZST. A .bak backup is created before repacking."));
    status->setWordWrap(true);
    lay->addWidget(status);

    auto loadList = [&] {
        list->clear();
        const QString p = pathEdit->text().trimmed();
        if (p.isEmpty() || !QFileInfo::exists(p)) return;
        QStringList entries;
        QString err;
        if (!listArchive(p, entries, err)) {
            status->setText(pt::tr("Помилка: ", "Error: ") + err);
            return;
        }
        for (const auto &e : entries) if (!e.endsWith('/')) list->addItem(e);
        status->setText(pt::tr("Файлів в архіві: %1", "Files in archive: %1").arg(list->count()));
    };

    QObject::connect(browse, &QPushButton::clicked, &win, [&] {
        const auto f = QFileDialog::getOpenFileName(&win, pt::tr("Архів", "Archive"), {},
            "Archives (*.zip *.epub *.tar *.tar.gz *.tgz *.tar.xz *.txz *.tar.bz2 *.tar.zst);;All (*)");
        if (!f.isEmpty()) { pathEdit->setText(f); loadList(); }
    });
    QObject::connect(arkBtn, &QPushButton::clicked, &win, [&] {
        if (QFileInfo::exists(pathEdit->text())) QProcess::startDetached("/usr/bin/ark", {pathEdit->text()});
    });

    std::function<bool(const QString &, const QString &)> editNested = [&](const QString &arch, const QString &member) -> bool {
        QTemporaryDir tmp(QDir::tempPath() + "/pt-arch-XXXXXX");
        if (!tmp.isValid()) return false;
        QString err;
        if (!safeExtract(arch, tmp.path(), err)) {
            QMessageBox::warning(&win, win.windowTitle(), err);
            return false;
        }
        const QString full = tmp.filePath(member);
        if (!QFileInfo::exists(full)) return false;
        const QByteArray before = fileHash(full);
        if (isArchiveName(full)) {
            QStringList inner;
            if (!listArchive(full, inner, err)) { QMessageBox::warning(&win, win.windowTitle(), err); return false; }
            QStringList filesOnly;
            for (const auto &e : inner) if (!e.endsWith('/')) filesOnly << e;
            bool ok = false;
            const auto chosen = QInputDialog::getItem(&win, pt::tr("Вкладений архів", "Nested Archive"),
                                                      QFileInfo(full).fileName() + ":", filesOnly, 0, false, &ok);
            if (!ok || chosen.isEmpty()) return false;
            if (!editNested(full, chosen)) return false;
        } else {
            QProcess editor;
            editor.start("kate", {"-b", full});
            editor.waitForFinished(-1);
        }
        if (fileHash(full) == before) {
            status->setText(pt::tr("Змін не виявлено — архів не змінено.", "No changes detected — archive unchanged."));
            return false;
        }
        if (!repackDir(tmp.path(), arch, err)) {
            QMessageBox::warning(&win, win.windowTitle(), err);
            return false;
        }
        status->setText(pt::tr("Перепаковано успішно (резервна копія: .bak): ", "Repacked safely (.bak created): ") + arch);
        return true;
    };

    QObject::connect(editBtn, &QPushButton::clicked, &win, [&] {
        auto *item = list->currentItem();
        if (!item) return;
        win.setEnabled(false);
        editNested(pathEdit->text().trimmed(), item->text());
        win.setEnabled(true);
        loadList();
    });
    QObject::connect(list, &QListWidget::itemDoubleClicked, &win, [&](QListWidgetItem *) { editBtn->click(); });

    loadList();
    win.show();
    return app.exec();
}
