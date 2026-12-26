#include <QtWidgets>
#include <QtNetwork>
#include <QCryptographicHash>
#include <QMimeDatabase>
#include <QDateTime>
#include <QScopeGuard>
#include <utility>
#include <optional>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "../ui_kit.h"

namespace {

struct FileSnapshot {
    QString path;
    dev_t device;
    ino_t inode;
    qint64 size;
    timespec modified, changed;

    static std::optional<FileSnapshot> capture(const QString &path) {
        const auto canonical = QFileInfo(path).canonicalFilePath();
        struct stat st {};
        if (canonical.isEmpty() || ::lstat(QFile::encodeName(canonical).constData(), &st) != 0
            || !S_ISREG(st.st_mode)) return std::nullopt;
        return FileSnapshot{canonical, st.st_dev, st.st_ino, st.st_size, st.st_mtim, st.st_ctim};
    }

    bool matchesFile(const QFile &file) const {
        struct stat st {};
        return ::fstat(file.handle(), &st) == 0 && matches(st);
    }

    bool openFile(QFile &file) const {
        const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) return false;
        if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            return false;
        }
        return matchesFile(file);
    }

    bool matches(const struct stat &st) const {
        return S_ISREG(st.st_mode) && device == st.st_dev && inode == st.st_ino && size == st.st_size
            && modified.tv_sec == st.st_mtim.tv_sec && modified.tv_nsec == st.st_mtim.tv_nsec
            && changed.tv_sec == st.st_ctim.tv_sec && changed.tv_nsec == st.st_ctim.tv_nsec;
    }

    bool stillAtPath() const {
        struct stat st {};
        return ::lstat(QFile::encodeName(path).constData(), &st) == 0 && matches(st);
    }

    QByteArray digest(const QThread *thread) const {
        // Check the opened descriptor, not just the pathname. Never follow a
        // replacement symlink or wait on a FIFO swapped in during the scan.
        const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) return {};
        const auto closeFile = qScopeGuard([fd] { ::close(fd); });
        struct stat st {};
        if (::fstat(fd, &st) != 0 || !matches(st)) return {};
        QCryptographicHash hash(QCryptographicHash::Sha256);
        char buf[65536];
        qint64 bytes = 0;
        while (!thread->isInterruptionRequested()) {
            const ssize_t n = ::read(fd, buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 || n > size - bytes) return {};
            if (n == 0) {
                if (bytes != size || ::fstat(fd, &st) != 0 || !matches(st) || !stillAtPath()) return {};
                return hash.result();
            }
            hash.addData(QByteArrayView(buf, n));
            bytes += n;
        }
        return {};
    }
};

struct AllHashes {
    QString path, md5, sha1, sha256, sha512;
};

class HashWorker : public QThread {
    Q_OBJECT
public:
    QString path;
    AllHashes result;
protected:
    void run() override {
        result = {};
        result.path = path;
        const auto snapshot = FileSnapshot::capture(path);
        QFile f;
        if (!snapshot || !snapshot->openFile(f)) return;
        QCryptographicHash m(QCryptographicHash::Md5);
        QCryptographicHash s1(QCryptographicHash::Sha1);
        QCryptographicHash s256(QCryptographicHash::Sha256);
        QCryptographicHash s512(QCryptographicHash::Sha512);
        char buf[65536];
        qint64 bytes = 0;
        while (!isInterruptionRequested()) {
            const qint64 n = f.read(buf, sizeof(buf));
            if (n < 0 || n > snapshot->size - bytes) return;
            if (!n) break;
            const QByteArrayView v(buf, n);
            m.addData(v); s1.addData(v); s256.addData(v); s512.addData(v);
            bytes += n;
        }
        if (isInterruptionRequested() || bytes != snapshot->size || !snapshot->matchesFile(f)
            || !snapshot->stillAtPath() || QFileInfo(path).canonicalFilePath() != snapshot->path) return;
        result.md5 = QString::fromLatin1(m.result().toHex());
        result.sha1 = QString::fromLatin1(s1.result().toHex());
        result.sha256 = QString::fromLatin1(s256.result().toHex());
        result.sha512 = QString::fromLatin1(s512.result().toHex());
    }
};

struct DupGroup {
    qint64 fileSize = 0;
    QByteArray sha256;
    QList<FileSnapshot> files;
};

struct TrashGroup {
    QByteArray sha256;
    QList<FileSnapshot> selected, retained;
};

class TrashWorker final : public QThread {
public:
    QList<TrashGroup> plan;
    QStringList changed, failed;
    int moved = 0;

protected:
    void run() override {
        for (const auto &group : std::as_const(plan)) {
            for (const auto &file : group.selected) {
                if (isInterruptionRequested()) return;
                if (file.digest(this) != group.sha256) {
                    if (isInterruptionRequested()) return;
                    changed << file.path;
                    continue;
                }
                const auto keeper = std::find_if(group.retained.cbegin(), group.retained.cend(),
                    [&](const FileSnapshot &copy) {
                        return !isInterruptionRequested() && copy.digest(this) == group.sha256;
                    });
                if (isInterruptionRequested()) return;
                // Both contents and identities must match this scan, including
                // after hashing the other file. Never trash the last good copy.
                if (keeper == group.retained.cend() || !keeper->stillAtPath() || !file.stillAtPath()) {
                    changed << file.path;
                    continue;
                }
                if (QFile::moveToTrash(file.path)) {
                    ++moved;
                } else if (!isInterruptionRequested() && keeper->stillAtPath() && file.stillAtPath()
                           && QProcess::execute("kioclient", {"move", file.path, "trash:/"}) == 0
                           && !QFileInfo::exists(file.path)) {
                    ++moved;
                } else {
                    failed << file.path;
                }
            }
        }
    }
};

class DupScanner : public QThread {
    Q_OBJECT
public:
    QStringList roots;
    QList<DupGroup> groups;
signals:
    void progressText(const QString &txt);
protected:
    void run() override {
        groups.clear();
        QHash<qint64, QList<FileSnapshot>> bySize;
        QSet<QPair<quint64, quint64>> seenInodes;
        int scanned = 0;

        auto considerFile = [&](const QFileInfo &fi) {
            if (!fi.isFile() || fi.isSymLink()) return;
            const auto file = FileSnapshot::capture(fi.filePath());
            if (!file) return;
            const QPair<quint64, quint64> devIno{quint64(file->device), quint64(file->inode)};
            if (seenInodes.contains(devIno)) return;
            seenInodes.insert(devIno);
            bySize[file->size].append(*file);
            if (++scanned % 250 == 0) emit progressText(pt::tr("Проскановано файлів: %1…", "Scanned %1 files…").arg(scanned));
        };

        for (const QString &r : roots) {
            if (isInterruptionRequested()) return;
            QFileInfo rfi(r);
            if (rfi.isSymLink()) continue;
            if (rfi.isFile()) { considerFile(rfi); continue; }
            QDirIterator it(r, QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                if (isInterruptionRequested()) return;
                it.next();
                considerFile(it.fileInfo());
            }
        }
        for (auto it = bySize.cbegin(); it != bySize.cend(); ++it) {
            if (isInterruptionRequested()) return;
            if (it.value().size() < 2) continue;
            QHash<QByteArray, QList<FileSnapshot>> byHash;
            for (const auto &file : it.value()) {
                if (isInterruptionRequested()) return;
                const QByteArray h = file.digest(this);
                if (!h.isEmpty()) byHash[h] << file;
            }
            for (auto hit = byHash.cbegin(); hit != byHash.cend(); ++hit) {
                if (hit.value().size() >= 2) groups.append({it.key(), hit.key(), hit.value()});
            }
        }
        std::sort(groups.begin(), groups.end(), [](const DupGroup &a, const DupGroup &b) {
            return a.fileSize * (a.files.size() - 1) > b.fileSize * (b.files.size() - 1);
        });
    }
};

class FileHubWindow : public QWidget {
    Q_OBJECT
    QStringList targets_;
    QTcpServer server_;
    QString shareToken_;
    QString sharedFilePath_;
    std::optional<FileSnapshot> sharedFile_;
    bool oneTimeConsumed_ = false;
    int downloads_ = 0;
    DupScanner *scanner_ = nullptr;
    TrashWorker *trashWorker_ = nullptr;
    QList<DupGroup> dupGroups_;
    QSet<QThread *> workers_;
    quint64 revision_ = 0;
    bool closing_ = false;
    HashWorker *hashWorker_ = nullptr;
    QString hashedPath_;
    bool copyInitialHash_ = false;
    QComboBox *targetPicker_ = nullptr;

    QLabel *targetSummary_ = nullptr, *statusLbl_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    QLabel *infoMeta_ = nullptr, *verifyBadge_ = nullptr;
    QLineEdit *md5Ed_ = nullptr, *sha1Ed_ = nullptr, *sha256Ed_ = nullptr, *sha512Ed_ = nullptr, *verifyEd_ = nullptr;

    QComboBox *ifaceBox_ = nullptr;
    QSpinBox *portSpin_ = nullptr;
    QCheckBox *oneTimeCb_ = nullptr;
    QPushButton *shareToggleBtn_ = nullptr;
    QLineEdit *shareUrlEd_ = nullptr;
    QLabel *qrLbl_ = nullptr, *dlCountLbl_ = nullptr;
    QPlainTextEdit *shareLog_ = nullptr;

    QTreeWidget *dupTree_ = nullptr;
    QLabel *dupSummary_ = nullptr;
    QPushButton *dupScanBtn_ = nullptr, *trashBtn_ = nullptr;

    QListWidget *sendList_ = nullptr;

    QString primaryFile() const {
        return targetPicker_->currentData().toString();
    }

    void updateTargetPicker() {
        targetPicker_->setVisible(targets_.size() > 1 && targetPicker_->count() && tabs_->currentIndex() < 2);
        shareToggleBtn_->setEnabled(targetPicker_->count() > 0 || server_.isListening());
    }

    QStringList selectedTargets() const {
        QStringList paths;
        for (int i = 0; i < sendList_->count(); ++i)
            if (sendList_->item(i)->isSelected()) paths << sendList_->item(i)->data(Qt::UserRole).toString();
        return paths;
    }

    void launchTool(const QString &tool) {
        const auto paths = selectedTargets();
        if (paths.isEmpty()) return;
        if (!QProcess::startDetached(QCoreApplication::applicationDirPath() + "/" + tool, paths))
            statusLbl_->setText(pt::tr("Не вдалося запустити %1.", "Could not start %1.").arg(tool));
    }

    void startWorker(QThread *worker) {
        workers_.insert(worker);
        connect(worker, &QThread::finished, this, [this, worker] {
            workers_.remove(worker);
            worker->deleteLater();
            if (closing_ && workers_.isEmpty()) close();
        });
        worker->start();
    }

    void invalidateDuplicates() {
        ++revision_;
        if (scanner_) {
            scanner_->requestInterruption();
            scanner_ = nullptr;
        }
        if (trashWorker_) trashWorker_->requestInterruption();
        dupGroups_.clear();
        dupTree_->clear();
        trashBtn_->setEnabled(false);
        dupScanBtn_->setText(pt::tr("Сканувати дублікати", "Scan Duplicates"));
        dupSummary_->setText(pt::tr("Оберіть теку і натисніть «Сканувати дублікати».", "Pick a folder and click Scan Duplicates."));
    }

    void setTargets(const QStringList &paths) {
        QStringList next;
        for (const QString &p : paths) if (QFileInfo::exists(p)) next << QFileInfo(p).absoluteFilePath();
        if (!sharedFilePath_.isEmpty() || server_.findChild<QTcpSocket *>()) stopShareServer();
        targets_ = std::move(next);
        statusLbl_->clear();
        const QSignalBlocker blockPicker(targetPicker_);
        targetPicker_->clear();
        invalidateDuplicates();
        if (hashWorker_) {
            hashWorker_->requestInterruption();
            hashWorker_ = nullptr;
            copyInitialHash_ = false;
        }
        if (targets_.isEmpty()) {
            targetSummary_->setText(pt::tr("Файли не вибрано — перетягніть файли або теку сюди",
                                           "No files selected — drop files or folders anywhere"));
        } else if (targets_.size() == 1) {
            QFileInfo fi(targets_.first());
            targetSummary_->setText(QString("<b>%1</b>  ·  %2  ·  %3")
                                        .arg(fi.fileName().toHtmlEscaped(),
                                             fi.isDir() ? pt::tr("Тека", "Folder") : pt::formatBytes(fi.size()),
                                             fi.absolutePath().toHtmlEscaped()));
        } else {
            qint64 total = 0;
            for (const QString &p : targets_) total += QFileInfo(p).size();
            targetSummary_->setText(pt::tr("<b>Вибрано елементів: %1</b>  ·  Загалом: %2",
                                           "<b>%1 items selected</b>  ·  Total: %2")
                                        .arg(QString::number(targets_.size()), pt::formatBytes(total)));
        }

        sendList_->clear();
        QFileIconProvider ip;
        for (const QString &p : targets_) {
            QFileInfo fi(p);
            const auto icon = ip.icon(fi);
            if (fi.isFile()) {
                targetPicker_->addItem(icon, fi.fileName() + "  —  " + fi.absolutePath(), p);
                targetPicker_->setItemData(targetPicker_->count() - 1, p.toHtmlEscaped(), Qt::ToolTipRole);
            }
            auto *it = new QListWidgetItem(icon, QString("%1  (%2)  —  %3").arg(fi.fileName(),
                fi.isDir() ? pt::tr("Тека", "Folder") : pt::formatBytes(fi.size()), fi.absolutePath()));
            it->setData(Qt::UserRole, p);
            it->setToolTip(p.toHtmlEscaped());
            sendList_->addItem(it);
        }
        sendList_->selectAll();
        updateTargetPicker();

        hashedPath_.clear();
        if (tabs_->currentIndex() == 0) computeChecksumsAsync();
    }

    void computeChecksumsAsync() {
        const QString p = primaryFile();
        if (p == hashedPath_ && !p.isEmpty()) return;
        QFileInfo fi(p);
        if (!fi.isFile()) {
            infoMeta_->setText(pt::tr("Оберіть файл для обчислення контрольних сум.", "Pick a file to compute MD5 / SHA-1 / SHA-256 / SHA-512 checksums."));
            for (auto *ed : {md5Ed_, sha1Ed_, sha256Ed_, sha512Ed_}) {
                ed->clear();
                ed->setPlaceholderText({});
            }
            checkVerify();
            return;
        }
        QMimeDatabase mdb;
        const QString mime = mdb.mimeTypeForFile(fi).name();
        infoMeta_->setText(QString("<b>%1</b>  ·  %2  ·  %3  ·  %4")
                               .arg(fi.fileName().toHtmlEscaped(), pt::formatBytes(fi.size()), mime,
                                    fi.lastModified().toString("yyyy-MM-dd HH:mm")));
        for (auto *ed : {md5Ed_, sha1Ed_, sha256Ed_, sha512Ed_}) {
            ed->clear();
            ed->setPlaceholderText(pt::tr("Обчислення…", "Computing…"));
        }
        checkVerify();

        if (hashWorker_) hashWorker_->requestInterruption();
        hashedPath_ = p;
        auto *hw = new HashWorker;
        hw->path = p;
        hashWorker_ = hw;
        connect(hw, &QThread::finished, this, [this, hw] {
            if (hashWorker_ != hw || closing_) return;
            hashWorker_ = nullptr;
            if (hw->result.path == primaryFile()) {
                for (auto *ed : {md5Ed_, sha1Ed_, sha256Ed_, sha512Ed_}) ed->setPlaceholderText({});
                if (hw->result.sha256.isEmpty()) {
                    hashedPath_.clear();
                    copyInitialHash_ = false;
                    statusLbl_->setText(pt::tr("Файл змінився або не читається. Виберіть його знову.",
                                               "File changed or could not be read. Select it again."));
                    return;
                }
                if (std::exchange(copyInitialHash_, false)) {
                    QApplication::clipboard()->setText(hw->result.sha256);
                    statusLbl_->setText(pt::tr("Скопійовано SHA-256.", "Copied SHA-256."));
                }
                md5Ed_->setText(hw->result.md5);
                sha1Ed_->setText(hw->result.sha1);
                sha256Ed_->setText(hw->result.sha256);
                sha512Ed_->setText(hw->result.sha512);
                checkVerify();
            }
        });
        startWorker(hw);
    }

    void checkVerify() {
        const QString want = verifyEd_->text().trimmed().toLower();
        if (want.isEmpty() || sha256Ed_->text().isEmpty()) { verifyBadge_->hide(); return; }
        verifyBadge_->show();
        const bool match = (want == md5Ed_->text().toLower() || want == sha1Ed_->text().toLower() ||
                            want == sha256Ed_->text().toLower() || want == sha512Ed_->text().toLower());
        verifyBadge_->setProperty("ptBadgeOk", match);
        verifyBadge_->setProperty("ptBadgeErr", !match);
        verifyBadge_->setText(match ? pt::tr("✓ ЗБІГАЄТЬСЯ", "✓ MATCH") : pt::tr("✗ НЕ ЗБІГАЄТЬСЯ", "✗ MISMATCH"));
        verifyBadge_->style()->unpolish(verifyBadge_);
        verifyBadge_->style()->polish(verifyBadge_);
    }

    void stopShareServer() {
        if (server_.isListening()) server_.close();
        sharedFilePath_.clear();
        sharedFile_.reset();
        shareToken_.clear();
        ifaceBox_->setEnabled(true);
        portSpin_->setEnabled(true);
        oneTimeCb_->setEnabled(true);
        // Closing the listener alone leaves accepted and streaming sockets live.
        for (auto *socket : server_.findChildren<QTcpSocket *>(QString(), Qt::FindDirectChildrenOnly))
            socket->abort();
        shareToggleBtn_->setText(pt::tr("Запустити сервер", "Start LAN Server"));
        shareUrlEd_->clear();
        qrLbl_->setPixmap(QPixmap());
        qrLbl_->setText(pt::tr("Сервер зупинено", "Server stopped"));
        statusLbl_->setText(pt::tr("Поширення зупинено.", "Sharing stopped."));
    }

    void toggleShareServer() {
        if (server_.isListening()) {
            stopShareServer();
            return;
        }
        const QString p = primaryFile();
        if (!QFileInfo(p).isFile()) {
            statusLbl_->setText(pt::tr("Оберіть файл для поширення.", "Pick a file to share first."));
            return;
        }
        sharedFile_ = FileSnapshot::capture(p);
        QFile probe;
        if (!sharedFile_ || !sharedFile_->openFile(probe)) {
            sharedFile_.reset();
            statusLbl_->setText(pt::tr("Не вдалося відкрити файл для поширення.", "Cannot open the file for sharing."));
            return;
        }
        sharedFilePath_ = p;
        oneTimeConsumed_ = false;
        shareToken_ = QUuid::createUuid().toString(QUuid::Id128);
        downloads_ = 0;
        dlCountLbl_->setText(pt::tr("Завантажень: 0", "Downloads: 0"));
        const QString host = ifaceBox_->currentData().toString();
        if (!server_.listen(QHostAddress(host), quint16(portSpin_->value()))) {
            sharedFilePath_.clear();
            sharedFile_.reset();
            statusLbl_->setText(server_.errorString());
            return;
        }
        const QString url = QString("http://%1:%2/%3/%4")
            .arg(host, QString::number(server_.serverPort()), shareToken_,
                 QString::fromUtf8(QUrl::toPercentEncoding(QFileInfo(p).fileName())));
        shareUrlEd_->setText(url);
        shareUrlEd_->setCursorPosition(0);
        ifaceBox_->setEnabled(false);
        portSpin_->setEnabled(false);
        oneTimeCb_->setEnabled(false);
        statusLbl_->setText(pt::tr("Поширюється: %1", "Sharing: %1").arg(p));
        shareToggleBtn_->setText(pt::tr("Зупинити сервер", "Stop Server"));

        qrLbl_->setText(pt::tr("Створення QR-коду…", "Generating QR code…"));
        auto *qr = new QProcess(this);
        auto finishQr = [this, qr, url] {
            qr->deleteLater();
            if (shareUrlEd_->text() != url) return;
            QPixmap px;
            if (qr->exitStatus() == QProcess::NormalExit && qr->exitCode() == 0 &&
                px.loadFromData(qr->readAllStandardOutput(), "PNG"))
                qrLbl_->setPixmap(px.scaled(220, 220, Qt::KeepAspectRatio, Qt::FastTransformation));
            else
                qrLbl_->setText(pt::tr("QR-код недоступний. Скопіюйте посилання або встановіть qrencode.",
                                       "QR unavailable. Copy the URL or install qrencode."));
        };
        connect(qr, &QProcess::finished, this, finishQr);
        connect(qr, &QProcess::errorOccurred, this, [finishQr](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) finishQr();
        });
        QTimer::singleShot(3000, qr, &QProcess::kill);
        qr->start("qrencode", {"-t", "PNG", "-s", "7", "-m", "2", "-o", "-", url});
        shareLog_->appendPlainText(pt::tr("[%1] Поширюється: %2", "[%1] Sharing: %2")
                                       .arg(QTime::currentTime().toString("HH:mm:ss"), QFileInfo(p).fileName()));
    }

    void startDupScan() {
        if (closing_ || trashWorker_) return;
        if (scanner_) {
            invalidateDuplicates();
            dupSummary_->setText(pt::tr("Сканування зупинено.", "Scan stopped."));
            return;
        }
        QStringList roots = targets_;
        if (roots.isEmpty()) {
            const QString d = QFileDialog::getExistingDirectory(this, pt::tr("Вибрати теку для пошуку дублікатів", "Select Folder to Scan"));
            if (d.isEmpty()) return;
            roots << d;
            setTargets(roots);
        }
        invalidateDuplicates();
        dupSummary_->setText(pt::tr("Сканування…", "Scanning…"));
        dupScanBtn_->setText(pt::tr("Зупинити", "Stop"));

        auto *scan = new DupScanner;
        scanner_ = scan;
        scan->roots = roots;
        connect(scan, &DupScanner::progressText, this, [this, scan](const QString &t) {
            if (scanner_ == scan) dupSummary_->setText(t);
        });
        connect(scan, &QThread::finished, this, [this, scan] {
            if (scanner_ != scan || closing_) return;
            scanner_ = nullptr;
            dupScanBtn_->setText(pt::tr("Сканувати дублікати", "Scan Duplicates"));
            dupGroups_ = std::move(scan->groups);
            const QSignalBlocker blockTree(dupTree_);
            for (const auto &g : std::as_const(dupGroups_)) {
                const qint64 wasted = g.fileSize * (g.files.size() - 1);
                auto *top = new QTreeWidgetItem(dupTree_, {
                    pt::tr("%1 (копій: %2)", "%1 (%2 copies)").arg(QFileInfo(g.files.first().path).fileName(), QString::number(g.files.size())),
                    pt::formatBytes(g.fileSize),
                    pt::tr("Втрати: %1", "%1 wasted").arg(pt::formatBytes(wasted)),
                    QString::fromLatin1(g.sha256.first(6).toHex()) + "…"
                });
                top->setExpanded(true);
                for (int i = 0; i < g.files.size(); ++i) {
                    const auto &file = g.files[i];
                    auto *ch = new QTreeWidgetItem(top, {
                        file.path, pt::formatBytes(file.size),
                        QDateTime::fromSecsSinceEpoch(file.modified.tv_sec).toString("yyyy-MM-dd HH:mm"), ""
                    });
                    ch->setCheckState(0, i == 0 ? Qt::Unchecked : Qt::Checked);
                    ch->setToolTip(0, file.path.toHtmlEscaped());
                }
            }
            if (dupGroups_.isEmpty()) dupSummary_->setText(pt::tr("Дублікатів не знайдено.", "No duplicates found."));
            else updateDuplicateSelection();
        });
        startWorker(scan);
    }

    void updateDuplicateSelection() {
        qint64 bytes = 0;
        qsizetype count = 0;
        for (int i = 0; i < dupTree_->topLevelItemCount(); ++i) {
            const auto *top = dupTree_->topLevelItem(i);
            int checked = 0;
            for (int j = 0; j < top->childCount(); ++j)
                if (top->child(j)->checkState(0) == Qt::Checked) ++checked;
            if (checked == top->childCount()) {
                dupSummary_->setText(pt::tr("Залиште хоча б одну копію в кожній групі непозначеною.",
                                            "Leave at least one copy unchecked in every group."));
                trashBtn_->setEnabled(false);
                return;
            }
            count += checked;
            bytes += checked * dupGroups_.at(i).fileSize;
        }
        trashBtn_->setEnabled(count > 0);
        dupSummary_->setText(pt::tr("Груп: %1 · Позначено: %2 (%3)", "Groups: %1 · Checked: %2 (%3)")
                                 .arg(dupGroups_.size()).arg(count).arg(pt::formatBytes(bytes)));
    }

    void trashDuplicates() {
        if (scanner_ || trashWorker_ || closing_) return;
        const auto revision = revision_;
        QList<TrashGroup> plan;
        qsizetype count = 0;
        for (int i = 0; i < dupGroups_.size(); ++i) {
            const auto &group = dupGroups_.at(i);
            const auto *top = dupTree_->topLevelItem(i);
            TrashGroup batch;
            batch.sha256 = group.sha256;
            for (int j = 0; j < group.files.size(); ++j) {
                const bool checked = top->child(j)->checkState(0) == Qt::Checked;
                (checked ? batch.selected : batch.retained).append(group.files[j]);
            }
            if (batch.retained.isEmpty()) {
                QMessageBox::warning(this, pt::tr("Позначено всі копії!", "All Copies Checked!"),
                    pt::tr("Залиште хоча б одну непозначену копію в кожній групі.",
                           "Leave at least one copy unchecked in every group."));
                return;
            }
            if (batch.selected.isEmpty()) continue;
            count += batch.selected.size();
            plan.append(std::move(batch));
        }
        if (!count || QMessageBox::question(this, pt::tr("У кошик", "Move to Trash"),
                pt::tr("Перемістити %1 дублікатів у кошик?", "Move %1 checked duplicate(s) to Trash?").arg(count),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes
            || revision != revision_ || closing_) return;

        trashBtn_->setEnabled(false);
        dupScanBtn_->setEnabled(false);
        dupTree_->setEnabled(false);
        dupSummary_->setText(pt::tr("Перевірка копій перед переміщенням…", "Checking copies before moving…"));
        auto *worker = new TrashWorker;
        trashWorker_ = worker;
        worker->plan = std::move(plan);
        connect(worker, &QThread::finished, this, [this, worker, revision] {
            trashWorker_ = nullptr;
            if (closing_) return;
            dupScanBtn_->setEnabled(true);
            dupTree_->setEnabled(true);
            const QString summary = pt::tr("Переміщено: %1 · Змінені або недоступні копії: %2 · Помилки: %3",
                                           "Moved: %1 · Changed or unavailable copies: %2 · Failed: %3")
                                        .arg(worker->moved).arg(worker->changed.size()).arg(worker->failed.size());
            statusLbl_->setText(summary);
            if (revision == revision_) startDupScan();
            if (!worker->changed.isEmpty() || !worker->failed.isEmpty()) {
                auto *report = new QMessageBox(QMessageBox::Warning, pt::tr("Пропущені файли", "Skipped files"),
                    summary + "\n" + pt::tr("Якщо вибраний файл або збережена копія змінилися чи недоступні, файл пропущено.",
                                            "Files were skipped if the selected file or its retained copy changed or could not be read."),
                    QMessageBox::Ok, this);
                report->setAttribute(Qt::WA_DeleteOnClose);
                report->setDetailedText((worker->changed + worker->failed).join('\n'));
                report->open();
            }
        });
        startWorker(worker);
    }

public:
    FileHubWindow(const QStringList &initialPaths, int initialTab, bool copyInitialHash) {
        copyInitialHash_ = copyInitialHash && initialPaths.size() == 1 && QFileInfo(initialPaths.first()).isFile();
        if (copyInitialHash_) {
            connect(QApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
                copyInitialHash_ = false;
            }, Qt::SingleShotConnection);
        }
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("Центр файлів · KDE PowerToys", "Universal File Hub · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("folder"));
        resize(1000, 650);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(10);

        auto *pickFileBtn = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Файли…", "Files…"));
        auto *pickDirBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Тека…", "Folder…"));
        pickFileBtn->setShortcut(QKeySequence::Open);
        root->addWidget(pt::makeHeader(
            "folder",
            pt::tr("Універсальний центр файлів", "Universal File Utility Hub"),
            {},
            {pickFileBtn, pickDirBtn}));

        auto *barCard = pt::makeCard(nullptr, true);
        auto *bl = new QHBoxLayout(barCard);
        bl->setContentsMargins(12, 8, 12, 8);
        targetSummary_ = new QLabel;
        targetSummary_->setWordWrap(true);
        bl->addWidget(targetSummary_, 1);
        targetPicker_ = new QComboBox;
        targetPicker_->setAccessibleName(pt::tr("Активний файл", "Active file"));
        targetPicker_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        targetPicker_->setMinimumContentsLength(12);
        targetPicker_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        bl->addWidget(targetPicker_, 2);
        root->addWidget(barCard);

        tabs_ = new QTabWidget;

        // Tab 0: Checksums & Verifier
        auto *t0 = new QWidget;
        auto *l0 = new QVBoxLayout(t0);
        l0->setContentsMargins(16, 14, 16, 14);
        l0->setSpacing(10);
        infoMeta_ = new QLabel;
        infoMeta_->setWordWrap(true);
        l0->addWidget(infoMeta_);
        auto *hGrid = new QGridLayout;
        hGrid->setSpacing(8);
        auto addHashRow = [&](int r, const QString &lbl, QLineEdit *&ed) {
            hGrid->addWidget(new QLabel(lbl), r, 0);
            ed = new QLineEdit; ed->setReadOnly(true);
            auto *cp = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати", "Copy"));
            ed->setAccessibleName(lbl);
            cp->setAccessibleName(pt::tr("Копіювати %1", "Copy %1").arg(lbl));
            cp->setEnabled(false);
            connect(ed, &QLineEdit::textChanged, cp, [cp](const QString &text) { cp->setEnabled(!text.isEmpty()); });
            connect(cp, &QPushButton::clicked, this, [this, ed, lbl] {
                if (!ed->text().isEmpty()) {
                    QApplication::clipboard()->setText(ed->text());
                    statusLbl_->setText(pt::tr("Скопійовано %1.", "Copied %1.").arg(lbl));
                }
            });
            hGrid->addWidget(ed, r, 1);
            hGrid->addWidget(cp, r, 2);
        };
        addHashRow(0, "MD5", md5Ed_);
        addHashRow(1, "SHA-1", sha1Ed_);
        addHashRow(2, "SHA-256", sha256Ed_);
        addHashRow(3, "SHA-512", sha512Ed_);
        l0->addLayout(hGrid);

        auto *vRow = new QHBoxLayout;
        verifyEd_ = new QLineEdit;
        verifyEd_->setAccessibleName(pt::tr("Очікувана контрольна сума", "Expected checksum"));
        verifyEd_->setClearButtonEnabled(true);
        verifyEd_->setPlaceholderText(pt::tr("Вставте очікуваний хеш (MD5/SHA1/SHA256/SHA512) для перевірки…",
                                             "Paste expected hash (MD5/SHA1/SHA256/SHA512) to verify…"));
        verifyBadge_ = pt::makeBadge("");
        verifyBadge_->hide();
        connect(verifyEd_, &QLineEdit::textChanged, this, &FileHubWindow::checkVerify);
        vRow->addWidget(new QLabel(pt::tr("Перевірити:", "Verify:")));
        vRow->addWidget(verifyEd_, 1);
        vRow->addWidget(verifyBadge_);
        l0->addLayout(vRow);
        l0->addStretch();
        tabs_->addTab(t0, QIcon::fromTheme("document-encrypt"), pt::tr("Хеші та інфо", "Checksums && Info"));

        // Tab 1: LAN Share & QR
        auto *t1 = new QWidget;
        auto *l1 = new QHBoxLayout(t1);
        l1->setContentsMargins(16, 14, 16, 14);
        l1->setSpacing(16);

        auto *qrCard = pt::makeCard(nullptr, true);
        qrCard->setFixedWidth(250);
        auto *qrl = new QVBoxLayout(qrCard);
        qrl->setAlignment(Qt::AlignCenter);
        qrLbl_ = new QLabel(pt::tr("Натисніть «Запустити сервер»", "Click “Start LAN Server”"));
        qrLbl_->setAlignment(Qt::AlignCenter);
        qrLbl_->setWordWrap(true);
        qrLbl_->setMinimumSize(220, 220);
        dlCountLbl_ = pt::makeBadge(pt::tr("Завантажень: 0", "Downloads: 0"), "ptBadgeAccent");
        qrl->addWidget(qrLbl_);
        qrl->addWidget(dlCountLbl_, 0, Qt::AlignCenter);
        l1->addWidget(qrCard);

        auto *sRight = new QVBoxLayout;
        auto *sForm = new QFormLayout;
        sForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
        auto *shareInfo = new QLabel(pt::tr("Кожен, хто має посилання й доступ до цієї мережі, може завантажити файл через незашифрований HTTP.",
                                            "Anyone on this network with the link can download the file over unencrypted HTTP."));
        shareInfo->setWordWrap(true);
        sRight->addWidget(shareInfo);
        ifaceBox_ = new QComboBox;
        for (const auto &iface : QNetworkInterface::allInterfaces()) {
            if (!(iface.flags() & QNetworkInterface::IsUp) || (iface.flags() & QNetworkInterface::IsLoopBack)) continue;
            for (const auto &e : iface.addressEntries())
                if (e.ip().protocol() == QAbstractSocket::IPv4Protocol)
                    ifaceBox_->addItem(iface.humanReadableName() + " (" + e.ip().toString() + ")", e.ip().toString());
        }
        ifaceBox_->addItem("127.0.0.1 (localhost)", "127.0.0.1");
        portSpin_ = new QSpinBox; portSpin_->setRange(0, 65535); portSpin_->setValue(0);
        portSpin_->setSpecialValueText(pt::tr("Авто (випадковий)", "Auto (random)"));
        oneTimeCb_ = new QCheckBox(pt::tr("Лише одне завантаження", "One download only"));
        sForm->addRow(pt::tr("Мережа:", "Interface:"), ifaceBox_);
        sForm->addRow(pt::tr("Порт:", "Port:"), portSpin_);
        sForm->addRow(oneTimeCb_);
        sRight->addLayout(sForm);

        auto *uRow = new QHBoxLayout;
        shareUrlEd_ = new QLineEdit; shareUrlEd_->setReadOnly(true);
        auto *cpUrl = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати URL", "Copy URL"));
        shareUrlEd_->setAccessibleName(pt::tr("Посилання на файл", "Download URL"));
        cpUrl->setEnabled(false);
        connect(shareUrlEd_, &QLineEdit::textChanged, cpUrl, [cpUrl](const QString &url) { cpUrl->setEnabled(!url.isEmpty()); });
        connect(cpUrl, &QPushButton::clicked, this, [this] {
            QApplication::clipboard()->setText(shareUrlEd_->text());
            statusLbl_->setText(pt::tr("Посилання скопійовано.", "Download URL copied."));
        });
        shareToggleBtn_ = new QPushButton(QIcon::fromTheme("network-wireless"), pt::tr("Запустити сервер", "Start LAN Server"));
        shareToggleBtn_->setProperty("ptPrimary", true);
        connect(shareToggleBtn_, &QPushButton::clicked, this, &FileHubWindow::toggleShareServer);
        uRow->addWidget(shareUrlEd_, 1); uRow->addWidget(cpUrl);
        sRight->addWidget(shareToggleBtn_, 0, Qt::AlignLeft);
        sRight->addLayout(uRow);

        shareLog_ = new QPlainTextEdit; shareLog_->setReadOnly(true);
        shareLog_->setAccessibleName(pt::tr("Журнал завантажень", "Download log"));
        shareLog_->setMaximumBlockCount(200);
        sRight->addWidget(shareLog_, 1);
        l1->addLayout(sRight, 1);
        tabs_->addTab(t1, QIcon::fromTheme("network-wireless"), pt::tr("Поширити через QR", "LAN Share && QR"));

        // Tab 2: Duplicate Finder
        auto *t2 = new QWidget;
        auto *l2 = new QVBoxLayout(t2);
        l2->setContentsMargins(14, 12, 14, 12);
        l2->setSpacing(8);
        auto *dTop = new QHBoxLayout;
        dupScanBtn_ = new QPushButton(QIcon::fromTheme("edit-find"), pt::tr("Сканувати дублікати", "Scan Duplicates"));
        dupScanBtn_->setProperty("ptPrimary", true);
        trashBtn_ = new QPushButton(QIcon::fromTheme("user-trash"), pt::tr("Перемістити позначені в кошик", "Move Checked to Trash"));
        trashBtn_->setProperty("ptDanger", true);
        dupSummary_ = new QLabel(pt::tr("Оберіть теку і натисніть «Сканувати дублікати».", "Pick a folder and click Scan Duplicates."));
        dupSummary_->setProperty("ptMuted", true);
        dupSummary_->setWordWrap(true);
        dTop->addWidget(dupScanBtn_); dTop->addWidget(trashBtn_); dTop->addWidget(dupSummary_, 1);
        l2->addLayout(dTop);

        dupTree_ = new QTreeWidget;
        dupTree_->setHeaderLabels({pt::tr("Файл / Група", "File / Group"), pt::tr("Розмір", "Size"),
                                   pt::tr("Змінено / Втрати", "Modified / Wasted"), "SHA-256"});
        dupTree_->setTextElideMode(Qt::ElideMiddle);
        dupTree_->header()->setStretchLastSection(false);
        dupTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        l2->addWidget(dupTree_, 1);
        connect(dupTree_, &QTreeWidget::itemChanged, this, &FileHubWindow::updateDuplicateSelection);
        connect(dupScanBtn_, &QPushButton::clicked, this, &FileHubWindow::startDupScan);
        connect(trashBtn_, &QPushButton::clicked, this, &FileHubWindow::trashDuplicates);
        tabs_->addTab(t2, QIcon::fromTheme("edit-find"), pt::tr("Дублікати", "Duplicates"));

        // Tab 3: Quick Send & Handoff
        auto *t3 = new QWidget;
        auto *l3 = new QVBoxLayout(t3);
        l3->setContentsMargins(14, 12, 14, 12);
        l3->setSpacing(10);
        sendList_ = new QListWidget;
        sendList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        sendList_->setAccessibleName(pt::tr("Елементи для надсилання", "Items to send"));
        l3->addWidget(sendList_, 1);
        auto *sBtns = new QHBoxLayout;
        auto *tgBtn = new QPushButton(QIcon::fromTheme("telegram"), pt::tr("Надіслати в Telegram", "Send via Telegram"));
        auto *prBtn = new QPushButton(QIcon::fromTheme("edit-rename"), "PowerRename");
        auto *lkBtn = new QPushButton(QIcon::fromTheme("object-locked"), "Locksmith");
        auto *shBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("На полицю (Shelf)", "Send to Shelf"));
        sBtns->addWidget(tgBtn); sBtns->addWidget(prBtn); sBtns->addWidget(lkBtn); sBtns->addWidget(shBtn); sBtns->addStretch();
        l3->addLayout(sBtns);
        auto updateSendActions = [this, tgBtn, prBtn, lkBtn, shBtn] {
            const auto n = sendList_->selectionModel()->selectedRows().size();
            for (auto *button : {tgBtn, prBtn, shBtn}) button->setEnabled(n > 0);
            lkBtn->setEnabled(n == 1);
        };
        lkBtn->setToolTip(pt::tr("Виберіть один елемент.", "Select a single item."));
        connect(sendList_, &QListWidget::itemSelectionChanged, this, updateSendActions);
        updateSendActions();
        connect(tgBtn, &QPushButton::clicked, this, [this] {
            const auto paths = selectedTargets();
            if (paths.isEmpty()) return;
            QByteArray data;
            QList<QUrl> urls;
            for (const QString &p : paths) {
                const QUrl u = QUrl::fromLocalFile(p);
                urls << u;
                data += u.toEncoded() + "\r\n";
            }
            bool copied = false;
            QProcess cp;
            cp.setStandardOutputFile(QProcess::nullDevice());
            cp.setStandardErrorFile(QProcess::nullDevice());
            cp.start("wl-copy", {"--type", "text/uri-list"});
            if (cp.waitForStarted(1000)) {
                cp.write(data);
                cp.waitForBytesWritten(1000);
                cp.closeWriteChannel();
                copied = cp.waitForFinished(2000) && cp.exitStatus() == QProcess::NormalExit && cp.exitCode() == 0;
            }
            if (!copied) {
                auto *md = new QMimeData;
                md->setUrls(urls);
                QApplication::clipboard()->setMimeData(md);
            }
            const bool tgOk = QProcess::startDetached("telegram-desktop", {});
            statusLbl_->setText(tgOk
                ? pt::tr("Файли скопійовано — натисніть Ctrl+V у Telegram.", "Files copied — press Ctrl+V in Telegram.")
                : pt::tr("Файли скопійовано (telegram-desktop не знайдено — відкрийте Telegram вручну і натисніть Ctrl+V).",
                         "Files copied (telegram-desktop not found — open Telegram manually and press Ctrl+V)."));
        });
        connect(prBtn, &QPushButton::clicked, this, [this] { launchTool("pt-rename"); });
        connect(lkBtn, &QPushButton::clicked, this, [this] { launchTool("pt-locksmith"); });
        connect(shBtn, &QPushButton::clicked, this, [this] { launchTool("pt-shelf"); });
        tabs_->addTab(t3, QIcon::fromTheme("telegram"), pt::tr("Швидке надсилання", "Quick Send"));

        tabs_->setCurrentIndex(qBound(0, initialTab, tabs_->count() - 1));
        connect(tabs_, &QTabWidget::currentChanged, this, [this](int idx) {
            updateTargetPicker();
            if (idx == 0) computeChecksumsAsync();
        });
        connect(targetPicker_, &QComboBox::currentIndexChanged, this, [this] {
            statusLbl_->clear();
            if (!sharedFilePath_.isEmpty()) stopShareServer();
            if (hashWorker_) {
                hashWorker_->requestInterruption();
                hashWorker_ = nullptr;
            }
            hashedPath_.clear();
            if (tabs_->currentIndex() == 0) computeChecksumsAsync();
        });
        root->addWidget(tabs_, 1);

        statusLbl_ = new QLabel;
        statusLbl_->setWordWrap(true);
        statusLbl_->setTextFormat(Qt::PlainText);
        statusLbl_->setProperty("ptMuted", true);
        root->addWidget(statusLbl_);

        // Streaming HTTP server with full header buffering, RFC 6266 filenames, HEAD support, and idle timeout
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            while (auto *sock = server_.nextPendingConnection()) {
                sock->setReadBufferSize(8192);
                auto reqBuf = std::make_shared<QByteArray>();
                auto handled = std::make_shared<bool>(false);
                auto *idle = new QTimer(sock);
                idle->setSingleShot(true);
                connect(idle, &QTimer::timeout, sock, &QTcpSocket::disconnectFromHost);
                idle->start(20000);

                connect(sock, &QTcpSocket::readyRead, sock, [this, sock, reqBuf, handled, idle] {
                    if (*handled) return;
                    idle->start(20000);
                    reqBuf->append(sock->read(8192 - reqBuf->size()));
                    if (reqBuf->size() >= 8192 && !reqBuf->contains("\r\n\r\n")) {
                        *handled = true;
                        sock->write("HTTP/1.1 413 Payload Too Large\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
                        sock->disconnectFromHost();
                        return;
                    }
                    if (!reqBuf->contains("\r\n\r\n")) return;
                    *handled = true;
                    const QByteArray firstLine = reqBuf->left(reqBuf->indexOf("\r\n"));
                    const auto parts = firstLine.split(' ');
                    const bool isGet = parts.size() >= 2 && parts[0] == "GET";
                    const bool isHead = parts.size() >= 2 && parts[0] == "HEAD";
                    const QString p = sharedFilePath_;
                    const bool tokenOk = (isGet || isHead) && !p.isEmpty() &&
                                         parts[1].startsWith("/" + shareToken_.toUtf8() + "/");
                    if (!tokenOk || oneTimeConsumed_) {
                        sock->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 9\r\n\r\nNot Found");
                        sock->disconnectFromHost();
                        return;
                    }
                    auto *file = new QFile(sock);
                    if (!sharedFile_ || !sharedFile_->openFile(*file)) {
                        sock->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 9\r\n\r\nNot Found");
                        sock->disconnectFromHost();
                        statusLbl_->setText(pt::tr("Файл змінився або недоступний. Перезапустіть поширення.",
                                                   "File changed or unavailable. Restart sharing."));
                        return;
                    }
                    const QString origName = QFileInfo(p).fileName();
                    QString asciiSafe = origName;
                    asciiSafe.remove('\r').remove('\n').replace('"', '_').replace('\\', '_');
                    for (QChar &c : asciiSafe) if (c.unicode() < 32 || c.unicode() > 126) c = '_';
                    const QByteArray utf8Enc = QUrl::toPercentEncoding(origName);
                    const QByteArray hdr =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/octet-stream\r\n"
                        "Content-Disposition: attachment; filename=\"" + asciiSafe.toLatin1() +
                        "\"; filename*=UTF-8''" + utf8Enc + "\r\n"
                        "Content-Length: " + QByteArray::number(sharedFile_->size) + "\r\n"
                        "Connection: close\r\n\r\n";
                    sock->write(hdr);

                    if (isHead) {
                        sock->disconnectFromHost();
                        return;
                    }

                    if (oneTimeCb_->isChecked()) {
                        oneTimeConsumed_ = true;
                        if (server_.isListening()) server_.close();
                        shareToggleBtn_->setText(pt::tr("Запустити сервер", "Start LAN Server"));
                        shareUrlEd_->clear();
                        qrLbl_->setPixmap(QPixmap());
                        qrLbl_->setText(pt::tr("Одноразове посилання використано", "One-time link consumed"));
                        ifaceBox_->setEnabled(true);
                        portSpin_->setEnabled(true);
                        oneTimeCb_->setEnabled(true);
                        statusLbl_->setText(pt::tr("Одноразове посилання використано.", "One-time link consumed."));
                    }

                    ++downloads_;
                    dlCountLbl_->setText(pt::tr("Завантажень: %1", "Downloads: %1").arg(downloads_));
                    shareLog_->appendPlainText(QString("[%1] 200 OK → %2").arg(QTime::currentTime().toString("HH:mm:ss"), sock->peerAddress().toString()));

                    auto pump = [this, sock, file, idle, snapshot = *sharedFile_] {
                        idle->start(30000);
                        char buf[65536];
                        while (sock->bytesToWrite() < 512 * 1024 && file->pos() < snapshot.size) {
                            const qint64 n = file->read(buf, qMin<qint64>(sizeof(buf), snapshot.size - file->pos()));
                            if (n <= 0 || !snapshot.matchesFile(*file)) {
                                sock->abort();
                                statusLbl_->setText(pt::tr("Передачу перервано: файл змінився або не читається.",
                                                           "Transfer stopped: file changed or could not be read."));
                                return;
                            }
                            sock->write(buf, n);
                        }
                        if (file->pos() == snapshot.size) sock->disconnectFromHost();
                    };
                    connect(sock, &QTcpSocket::bytesWritten, sock, [pump](qint64) { pump(); });
                    pump();
                });
                connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });

        connect(pickFileBtn, &QPushButton::clicked, this, [this] {
            const auto fs = QFileDialog::getOpenFileNames(this, pt::tr("Вибрати файли", "Select Files"));
            if (!fs.isEmpty()) setTargets(fs);
        });
        connect(pickDirBtn, &QPushButton::clicked, this, [this] {
            const QString d = QFileDialog::getExistingDirectory(this, pt::tr("Вибрати теку", "Select Folder"));
            if (!d.isEmpty()) setTargets({d});
        });

        setTargets(initialPaths);
        if (!targets_.isEmpty() && ((initialTab == 1 && initialPaths.size() == 1 && !primaryFile().isEmpty()) || initialTab == 2)) {
            QTimer::singleShot(0, this, [this, initialTab, revision = revision_] {
                if (closing_ || revision != revision_) return;
                if (initialTab == 1) toggleShareServer();
                else startDupScan();
            });
        }
    }

protected:
    void closeEvent(QCloseEvent *e) override {
        closing_ = true;
        stopShareServer();
        if (!workers_.isEmpty()) {
            setEnabled(false);
            for (auto *worker : std::as_const(workers_)) worker->requestInterruption();
            e->ignore();
            return;
        }
        QWidget::closeEvent(e);
    }
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override {
        QStringList ps;
        for (const QUrl &u : e->mimeData()->urls()) if (u.isLocalFile()) ps << u.toLocalFile();
        if (!ps.isEmpty()) setTargets(ps);
        e->acceptProposedAction();
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-files");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    int tab = 0;
    bool copyHash = false;
    bool endOpts = false;
    QStringList paths;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (!endOpts && a == "--") { endOpts = true; continue; }
        if (!endOpts && a == "--sha256") { tab = 0; copyHash = true; }
        else if (!endOpts && a == "--share") tab = 1;
        else if (!endOpts && a == "--duplicates") tab = 2;
        else if (!endOpts && a == "--telegram") tab = 3;
        else if (endOpts || !a.startsWith("--")) paths << a;
    }

    FileHubWindow w(paths, tab, tab == 0 && copyHash);
    w.show();
    return app.exec();
}

#include "main.moc"
