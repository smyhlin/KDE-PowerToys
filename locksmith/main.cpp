#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <pwd.h>
#include <signal.h>
#include <unistd.h>
#include "../ui_kit.h"

namespace {

struct LockEntry {
    pid_t pid = 0;
    QString comm;
    QString user;
    QString kind; // FD, CWD, MAP, EXE, GPU
    QString path;
    QString cmdline;
    QString cwd;
    QString exe;
    QString vram;
};

QString readSmallFile(const QString &p) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

QString readLinkPath(const QByteArray &p) {
    char buf[4096];
    const ssize_t len = ::readlink(p.constData(), buf, sizeof(buf) - 1);
    if (len <= 0) return {};
    buf[len] = '\0';
    QString out = QString::fromUtf8(buf, int(len));
    if (out.endsWith(" (deleted)")) out.chop(10);
    return out;
}

QString readProcUser(pid_t pid) {
    const QString status = readSmallFile(QString("/proc/%1/status").arg(pid));
    for (const QString &line : status.split('\n')) {
        if (line.startsWith("Uid:")) {
            const auto parts = line.split('\t', Qt::SkipEmptyParts);
            if (parts.size() >= 2) {
                bool ok = false;
                const uid_t uid = parts[1].trimmed().toUInt(&ok);
                if (ok) {
                    if (auto *pw = ::getpwuid(uid)) return QString::fromUtf8(pw->pw_name);
                    return QString::number(uid);
                }
            }
            break;
        }
    }
    return {};
}

QString readProcCmdline(pid_t pid) {
    QFile f(QString("/proc/%1/cmdline").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) return {};
    QByteArray raw = f.readAll();
    raw.replace('\0', ' ');
    return QString::fromUtf8(raw).trimmed();
}

bool isCriticalSessionProcess(pid_t pid, const QString &comm) {
    if (pid <= 1 || pid == ::getpid() || pid == ::getppid()) return true;
    static const QSet<QString> critical = {
        "systemd", "kwin_wayland", "kwin_x11", "plasmashell", "Xwayland",
        "dbus-daemon", "dbus-broker", "pipewire", "wireplumber", "sddm",
        "kde-powertoys", "xdg-desktop-portal", "xdg-desktop-portal-kde",
        "startplasma-wayland", "ksmserver", "kded6"
    };
    return critical.contains(comm);
}

QHash<pid_t, QString> queryNvidiaVram() {
    QHash<pid_t, QString> out;
    if (QStandardPaths::findExecutable("nvidia-smi").isEmpty()) return out;
    QHash<pid_t, qint64> totals;
    for (const QString &queryArg : {
             QStringLiteral("--query-compute-apps=pid,used_memory"),
             QStringLiteral("--query-graphics-apps=pid,used_memory")}) {
        QProcess p;
        p.start("nvidia-smi", {queryArg, "--format=csv,noheader,nounits"});
        if (p.waitForFinished(1500) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
            for (const QString &line : QString::fromUtf8(p.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts)) {
                const auto parts = line.split(',');
                if (parts.size() >= 2) {
                    bool pidOk = false, mbOk = false;
                    const pid_t pid = parts[0].trimmed().toInt(&pidOk);
                    const qint64 mb = parts[1].trimmed().toLongLong(&mbOk);
                    if (pidOk && pid > 0 && mbOk && mb >= 0) {
                        totals[pid] += mb;
                    }
                }
            }
        }
    }
    for (auto it = totals.cbegin(); it != totals.cend(); ++it) {
        out[it.key()] = QString::number(it.value()) + " MiB";
    }
    return out;
}

bool pathMatches(const QString &candidate, const QStringList &targets, const QList<bool> &isDirs) {
    if (candidate.isEmpty()) return false;
    for (int i = 0; i < targets.size(); ++i) {
        if (candidate == targets[i]) return true;
        if (isDirs[i]) {
            const QString prefix = targets[i].endsWith('/') ? targets[i] : (targets[i] + '/');
            if (candidate.startsWith(prefix)) return true;
        }
    }
    return false;
}

bool isGpuDevice(const QString &p) {
    return p.startsWith("/dev/nvidia") || p.startsWith("/dev/dri/renderD") ||
           p.startsWith("/dev/dri/card") || p == "/dev/kfd";
}

QList<LockEntry> scanLocks(const QStringList &rawTargets, bool gpuMode) {
    QList<LockEntry> results;
    QStringList targets;
    QList<bool> isDirs;
    if (!gpuMode) {
        for (const QString &t : rawTargets) {
            if (t.isEmpty()) continue;
            QFileInfo fi(t);
            QString canon = fi.canonicalFilePath();
            if (canon.isEmpty()) canon = fi.absoluteFilePath();
            targets << canon;
            isDirs << fi.isDir();
        }
        if (targets.isEmpty()) return results;
    }

    const QHash<pid_t, QString> vramMap = gpuMode ? queryNvidiaVram() : QHash<pid_t, QString>{};
    const pid_t selfPid = ::getpid();
    DIR *procDir = ::opendir("/proc");
    if (!procDir) return results;

    while (auto *ent = ::readdir(procDir)) {
        const char *name = ent->d_name;
        if (name[0] < '0' || name[0] > '9') continue;
        bool ok = false;
        const pid_t pid = QString::fromLatin1(name).toInt(&ok);
        if (!ok || pid <= 0 || pid == selfPid) continue;

        QSet<QString> dedupPerPid;
        QString comm, user, cmd, cwd, exe;
        auto addHit = [&](const QString &kind, const QString &matchedPath) {
            const QString key = kind + "|" + matchedPath;
            if (dedupPerPid.contains(key)) return;
            dedupPerPid.insert(key);
            if (comm.isEmpty()) {
                comm = readSmallFile(QString("/proc/%1/comm").arg(pid)).trimmed();
                user = readProcUser(pid);
                cmd = readProcCmdline(pid);
                cwd = readLinkPath(QString("/proc/%1/cwd").arg(pid).toUtf8());
                exe = readLinkPath(QString("/proc/%1/exe").arg(pid).toUtf8());
            }
            results.append({pid, comm, user, kind, matchedPath, cmd, cwd, exe, vramMap.value(pid)});
        };

        if (!gpuMode) {
            const QString procCwd = readLinkPath(QString("/proc/%1/cwd").arg(pid).toUtf8());
            if (pathMatches(procCwd, targets, isDirs)) addHit("CWD", procCwd);
            const QString procExe = readLinkPath(QString("/proc/%1/exe").arg(pid).toUtf8());
            if (pathMatches(procExe, targets, isDirs)) addHit("EXE", procExe);
        }

        const QByteArray fdDirPath = QString("/proc/%1/fd").arg(pid).toUtf8();
        if (DIR *fdDir = ::opendir(fdDirPath.constData())) {
            while (auto *fdEnt = ::readdir(fdDir)) {
                if (fdEnt->d_name[0] == '.') continue;
                const QString lp = readLinkPath(fdDirPath + "/" + fdEnt->d_name);
                if (gpuMode) {
                    if (isGpuDevice(lp)) addHit("GPU", lp);
                } else {
                    if (pathMatches(lp, targets, isDirs)) addHit("FD", lp);
                }
            }
            ::closedir(fdDir);
        }

        if (!gpuMode) {
            // /proc/<pid>/maps reports st_size == 0, so QFile::atEnd() is immediately true; readAll() works reliably.
            QFile maps(QString("/proc/%1/maps").arg(pid));
            if (maps.open(QIODevice::ReadOnly)) {
                const QByteArray raw = maps.readAll();
                for (const QByteArray &rawLine : raw.split('\n')) {
                    const QByteArray line = rawLine.trimmed();
                    const int slash = line.indexOf('/');
                    if (slash < 0) continue;
                    QString mp = QString::fromUtf8(line.mid(slash));
                    if (mp.endsWith(" (deleted)")) mp.chop(10);
                    if (pathMatches(mp, targets, isDirs)) addHit("MAP", mp);
                }
            }
        }
    }
    ::closedir(procDir);

    std::sort(results.begin(), results.end(), [](const LockEntry &a, const LockEntry &b) {
        if (a.pid != b.pid) return a.pid < b.pid;
        return a.path < b.path;
    });
    return results;
}

void copyClipboardPersistent(const QString &text) {
    if (auto *cb = QApplication::clipboard()) cb->setText(text);
    if (!QStandardPaths::findExecutable("wl-copy").isEmpty()) {
        QProcess p;
        p.setStandardOutputFile(QProcess::nullDevice());
        p.setStandardErrorFile(QProcess::nullDevice());
        p.start("wl-copy", {});
        if (p.waitForStarted(600)) {
            p.write(text.toUtf8());
            p.waitForBytesWritten(600);
            p.closeWriteChannel();
            p.waitForFinished(800);
        }
    }
}

enum class ScanMode { Path, Gpu, Mounts };

class LocksmithWindow final : public QWidget {
public:
    LocksmithWindow(const QStringList &initialPaths, bool initialGpu) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("File & GPU Locksmith · KDE PowerToys", "File & GPU Locksmith · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("object-locked"));
        resize(1040, 620);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(10);

        auto *autoCb = new QCheckBox(pt::tr("Автооновлення (2с)", "Auto-refresh (2s)"));
        auto *scanBtn = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Сканувати", "Scan Now"));
        scanBtn->setProperty("ptPrimary", true);
        root->addWidget(pt::makeHeader(
            "object-locked",
            pt::tr("File & GPU Locksmith", "File & GPU Locksmith"),
            pt::tr("Миттєвий /proc-сканер: дізнайтесь, хто тримає файл, теку, знімний диск або GPU (/dev/nvidia*), і завершіть процес",
                   "Pure /proc scanner: find which processes lock any file, folder, mounted drive, or GPU (/dev/nvidia*) and stop them safely"),
            {autoCb, scanBtn}));

        auto *topCard = pt::makeCard();
        auto *tl = new QVBoxLayout(topCard);
        tl->setContentsMargins(12, 10, 12, 10);
        tl->setSpacing(8);

        auto *chips = new QHBoxLayout;
        chips->setSpacing(6);
        auto *gpuChip = new QPushButton(QIcon::fromTheme("video-display"), pt::tr("Процеси GPU (/dev/nvidia* && DRI)", "GPU Locks (/dev/nvidia* && DRI)"));
        gpuChip->setProperty("ptChip", true);
        auto *mountsChip = new QPushButton(QIcon::fromTheme("drive-removable-media"), pt::tr("Знімні диски (/run/media, /mnt)", "Mounted Drives (/run/media, /mnt)"));
        mountsChip->setProperty("ptChip", true);
        auto *fileChip = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Вибрати файл…", "Pick File…"));
        fileChip->setProperty("ptChip", true);
        auto *dirChip = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Вибрати теку…", "Pick Folder…"));
        dirChip->setProperty("ptChip", true);
        chips->addWidget(gpuChip);
        chips->addWidget(mountsChip);
        chips->addWidget(fileChip);
        chips->addWidget(dirChip);
        chips->addStretch();
        tl->addLayout(chips);

        auto *bar = new QHBoxLayout;
        pathEdit_ = new QLineEdit(initialPaths.join(" ; "));
        pathEdit_->setPlaceholderText(pt::tr("Перетягніть файл/теку сюди або введіть шлях…",
                                             "Drop a file or folder here, or enter a path…"));
        filterEdit_ = new QLineEdit;
        filterEdit_->setPlaceholderText(pt::tr("Фільтр процесів…", "Filter processes…"));
        filterEdit_->setClearButtonEnabled(true);
        filterEdit_->setMaximumWidth(230);
        bar->addWidget(pathEdit_, 1);
        bar->addWidget(filterEdit_);
        tl->addLayout(bar);
        root->addWidget(topCard);

        table_ = new QTableWidget(0, 7);
        table_->setAlternatingRowColors(true);
        table_->setHorizontalHeaderLabels({
            pt::tr("Процес", "Process"), "PID", pt::tr("Користувач", "User"),
            pt::tr("Тип", "Type"), "VRAM", pt::tr("Ресурс", "Target"), pt::tr("Команда", "Command")
        });
        table_->verticalHeader()->setVisible(false);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->setSelectionMode(QAbstractItemView::SingleSelection);
        table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Interactive);
        table_->horizontalHeader()->setSectionResizeMode(6, QHeaderView::Stretch);
        table_->setColumnWidth(5, 250);
        root->addWidget(table_, 1);

        auto *detCard = pt::makeCard(nullptr, true);
        auto *dl = new QVBoxLayout(detCard);
        dl->setContentsMargins(12, 8, 12, 8);
        detailLbl_ = new QLabel(defaultDetailText());
        detailLbl_->setProperty("ptMuted", true);
        detailLbl_->setWordWrap(true);
        detailLbl_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        dl->addWidget(detailLbl_);
        root->addWidget(detCard);

        auto *footer = new QHBoxLayout;
        status_ = new QLabel;
        status_->setProperty("ptMuted", true);
        auto *revealBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Відкрити теку", "Reveal Path"));
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати PID", "Copy PID"));
        auto *termBtn = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Завершити (SIGTERM)", "Terminate"));
        auto *killBtn = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Примусово (SIGKILL)", "Force Kill"));
        killBtn->setProperty("ptDanger", true);
        auto *termAllBtn = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Завершити всі", "Terminate All"));
        termAllBtn->setProperty("ptDanger", true);
        footer->addWidget(status_, 1);
        footer->addWidget(revealBtn);
        footer->addWidget(copyBtn);
        footer->addWidget(termBtn);
        footer->addWidget(killBtn);
        footer->addWidget(termAllBtn);
        root->addLayout(footer);

        autoTimer_.setInterval(2000);
        connect(&autoTimer_, &QTimer::timeout, this, &LocksmithWindow::refresh);
        connect(autoCb, &QCheckBox::toggled, this, [this](bool on) {
            if (on) autoTimer_.start(); else autoTimer_.stop();
        });

        connect(fileChip, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getOpenFileName(this, pt::tr("Вибрати файл", "Select File"));
            if (!p.isEmpty()) { scanMode_ = ScanMode::Path; customTargets_.clear(); pathEdit_->setText(p); refresh(); }
        });
        connect(dirChip, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getExistingDirectory(this, pt::tr("Вибрати теку", "Select Folder"));
            if (!p.isEmpty()) { scanMode_ = ScanMode::Path; customTargets_.clear(); pathEdit_->setText(p); refresh(); }
        });
        connect(gpuChip, &QPushButton::clicked, this, [this] {
            scanMode_ = ScanMode::Gpu; customTargets_.clear();
            pathEdit_->setText("/dev/nvidia* · /dev/dri/*");
            refresh();
        });
        connect(mountsChip, &QPushButton::clicked, this, [this] {
            scanMode_ = ScanMode::Mounts;
            customTargets_ = {"/run/media", "/mnt"};
            pathEdit_->setText("/run/media · /mnt");
            refresh();
        });
        connect(pathEdit_, &QLineEdit::textEdited, this, [this] {
            scanMode_ = ScanMode::Path;
            customTargets_.clear();
        });
        connect(scanBtn, &QPushButton::clicked, this, &LocksmithWindow::refresh);
        connect(pathEdit_, &QLineEdit::returnPressed, this, [this] {
            scanMode_ = ScanMode::Path; customTargets_.clear(); refresh();
        });
        connect(filterEdit_, &QLineEdit::textChanged, this, &LocksmithWindow::renderTable);
        connect(table_, &QTableWidget::currentCellChanged, this, [this](int row) {
            updateDetailForRow(row);
        });
        connect(revealBtn, &QPushButton::clicked, this, [this] {
            const int r = table_->currentRow();
            if (r >= 0 && r < visibleHits_.size()) pt::revealInDolphin(visibleHits_[r].path);
        });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            const int r = table_->currentRow();
            if (r >= 0 && r < visibleHits_.size()) {
                const pid_t pid = visibleHits_[r].pid;
                copyClipboardPersistent(QString::number(pid));
                status_->setText(pt::tr("Скопійовано PID %1", "Copied PID %1").arg(pid));
            }
        });
        connect(termBtn, &QPushButton::clicked, this, [this] { sendSignal(SIGTERM); });
        connect(killBtn, &QPushButton::clicked, this, [this] { sendSignal(SIGKILL); });
        connect(termAllBtn, &QPushButton::clicked, this, [this] { terminateAll(); });

        if (initialGpu) {
            scanMode_ = ScanMode::Gpu;
            pathEdit_->setText("/dev/nvidia* · /dev/dri/*");
            refresh();
        } else if (!initialPaths.isEmpty()) {
            scanMode_ = ScanMode::Path;
            if (initialPaths.size() > 1) customTargets_ = initialPaths;
            refresh();
        } else {
            scanMode_ = ScanMode::Gpu;
            pathEdit_->setText("/dev/nvidia* · /dev/dri/*");
            refresh();
        }
    }

protected:
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
    }
    void dropEvent(QDropEvent *e) override {
        QStringList dropped;
        for (const QUrl &u : e->mimeData()->urls()) {
            if (u.isLocalFile()) dropped << u.toLocalFile();
        }
        if (!dropped.isEmpty()) {
            scanMode_ = ScanMode::Path;
            customTargets_ = (dropped.size() > 1) ? dropped : QStringList{};
            pathEdit_->setText(dropped.join(" ; "));
            refresh();
        }
        e->acceptProposedAction();
    }

private:
    static QString defaultDetailText() {
        return pt::tr("Оберіть рядок у таблиці, щоб побачити повний шлях і команду процесу.",
                      "Select a process row to inspect its executable path, CWD, and full command line.");
    }

    void updateDetailForRow(int row) {
        if (row < 0 || row >= visibleHits_.size()) {
            detailLbl_->setText(defaultDetailText());
            return;
        }
        const auto &h = visibleHits_[row];
        detailLbl_->setText(QString("<b>%1</b> (PID %2 · %3)<br><b>EXE:</b> %4<br><b>CWD:</b> %5<br><b>CMD:</b> %6")
                                .arg(h.comm.toHtmlEscaped(), QString::number(h.pid), h.user.toHtmlEscaped(),
                                     h.exe.toHtmlEscaped(), h.cwd.toHtmlEscaped(), h.cmdline.toHtmlEscaped()));
    }

    void sendSignal(int sig) {
        const int r = table_->currentRow();
        if (r < 0 || r >= visibleHits_.size()) return;
        const LockEntry h = visibleHits_[r]; // copy by value before modal dialog
        if (h.pid <= 1 || h.pid == ::getpid()) {
            QMessageBox::warning(this, pt::tr("Захищений процес", "Protected Process"),
                                 pt::tr("Неможливо надіслати сигнал системному PID %1.", "Cannot signal protected PID %1.").arg(h.pid));
            return;
        }

        const bool wasAuto = autoTimer_.isActive();
        autoTimer_.stop();

        const QString sigName = (sig == SIGKILL) ? "SIGKILL" : "SIGTERM";
        QString msg = pt::tr("Надіслати %1 процесу «%2» (PID %3)?", "Send %1 to \"%2\" (PID %3)?")
                          .arg(sigName, h.comm, QString::number(h.pid));
        if (isCriticalSessionProcess(h.pid, h.comm)) {
            msg += "\n\n" + pt::tr("УВАГА: Це критичний процес сеансу Plasma/Wayland! Його завершення може негайно закрити робочий стіл.",
                                   "WARNING: This is a critical Plasma/Wayland desktop process! Terminating it may immediately end your session.");
        }
        const auto ans = QMessageBox::question(this, pt::tr("Підтвердження", "Confirm Signal"), msg,
                                               QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (wasAuto) autoTimer_.start();
        if (ans != QMessageBox::Yes) return;

        // Re-verify process identity to mitigate PID reuse
        const QString liveComm = readSmallFile(QString("/proc/%1/comm").arg(h.pid)).trimmed();
        if (liveComm.isEmpty() || liveComm != h.comm) {
            status_->setText(pt::tr("Процес PID %1 вже завершився або змінився.", "Process PID %1 already exited or changed.").arg(h.pid));
            refresh();
            return;
        }

        if (::kill(h.pid, sig) == 0) {
            status_->setText(pt::tr("Надіслано %1 процесу PID %2.", "Sent %1 to PID %2.").arg(sigName, QString::number(h.pid)));
            QTimer::singleShot(300, this, &LocksmithWindow::refresh);
        } else {
            const QString errStr = QString::fromLocal8Bit(std::strerror(errno));
            QMessageBox::warning(this, pt::tr("Помилка", "Error"),
                                 pt::tr("Не вдалося надіслати сигнал: %1", "Failed to send signal: %1").arg(errStr));
        }
    }

    void terminateAll() {
        QHash<pid_t, QString> targets;
        int skippedProtected = 0;
        QSet<pid_t> seenProtected;
        for (const auto &h : visibleHits_) {
            if (isCriticalSessionProcess(h.pid, h.comm)) {
                if (!seenProtected.contains(h.pid)) {
                    seenProtected.insert(h.pid);
                    ++skippedProtected;
                }
                continue;
            }
            targets.insert(h.pid, h.comm);
        }
        if (targets.isEmpty()) {
            status_->setText(skippedProtected > 0
                ? pt::tr("Усі знайдені процеси (%1) є критичними системними і захищені від масового завершення.",
                         "All %1 matching process(es) are critical session processes and protected from Terminate All.").arg(skippedProtected)
                : pt::tr("Немає процесів для завершення.", "No processes to terminate."));
            return;
        }

        const bool wasAuto = autoTimer_.isActive();
        autoTimer_.stop();
        QString prompt = pt::tr("Надіслати SIGTERM усім знайденим користувацьким процесам (%1)?",
                                "Send SIGTERM to all %1 matching user process(es)?").arg(targets.size());
        if (skippedProtected > 0) {
            prompt += "\n" + pt::tr("(Захищені процеси сеансу, пропущено: %1)",
                                    "(Protected desktop session processes skipped: %1)").arg(skippedProtected);
        }
        const auto ans = QMessageBox::question(this, pt::tr("Завершити всі процеси", "Terminate All"),
                                               prompt, QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (wasAuto) autoTimer_.start();
        if (ans != QMessageBox::Yes) return;

        int ok = 0;
        for (auto it = targets.cbegin(); it != targets.cend(); ++it) {
            const QString liveComm = readSmallFile(QString("/proc/%1/comm").arg(it.key())).trimmed();
            if (!liveComm.isEmpty() && liveComm == it.value() && ::kill(it.key(), SIGTERM) == 0) ++ok;
        }
        status_->setText(pt::tr("Надіслано SIGTERM %1 процесам.", "Sent SIGTERM to %1 process(es).").arg(ok));
        QTimer::singleShot(350, this, &LocksmithWindow::refresh);
    }

    void refresh() {
        const bool isGpu = (scanMode_ == ScanMode::Gpu);
        const QStringList tgts = (scanMode_ == ScanMode::Mounts || !customTargets_.isEmpty())
                                     ? customTargets_
                                     : QStringList{pathEdit_->text().trimmed()};
        allHits_ = scanLocks(tgts, isGpu);
        table_->setColumnHidden(4, !isGpu);
        renderTable();
    }

    void renderTable() {
        pid_t prevPid = 0;
        if (const int cur = table_->currentRow(); cur >= 0 && cur < visibleHits_.size()) {
            prevPid = visibleHits_[cur].pid;
        }
        visibleHits_.clear();
        const QString f = filterEdit_->text().trimmed().toLower();
        for (const auto &h : allHits_) {
            if (!f.isEmpty() && !h.comm.toLower().contains(f) && !h.path.toLower().contains(f) &&
                !h.cmdline.toLower().contains(f) && !QString::number(h.pid).contains(f)) continue;
            visibleHits_.append(h);
        }
        table_->setRowCount(visibleHits_.size());
        int restoreRow = -1;
        for (int i = 0; i < visibleHits_.size(); ++i) {
            const auto &h = visibleHits_[i];
            if (prevPid > 0 && h.pid == prevPid && restoreRow < 0) restoreRow = i;
            auto *procItem = new QTableWidgetItem(QIcon::fromTheme("application-x-executable"), h.comm);
            QFont bf = procItem->font(); bf.setBold(true); procItem->setFont(bf);
            auto *kindItem = new QTableWidgetItem(h.kind);
            kindItem->setForeground(h.kind == "GPU" ? QColor("#9b59b6")
                                  : h.kind == "FD" ? QColor("#3daee9")
                                  : QColor("#f39c12"));
            table_->setItem(i, 0, procItem);
            table_->setItem(i, 1, new QTableWidgetItem(QString::number(h.pid)));
            table_->setItem(i, 2, new QTableWidgetItem(h.user));
            table_->setItem(i, 3, kindItem);
            table_->setItem(i, 4, new QTableWidgetItem(h.vram.isEmpty() ? "—" : h.vram));
            table_->setItem(i, 5, new QTableWidgetItem(h.path));
            table_->setItem(i, 6, new QTableWidgetItem(h.cmdline));
        }
        if (restoreRow >= 0) {
            table_->selectRow(restoreRow);
            updateDetailForRow(restoreRow);
        } else {
            updateDetailForRow(-1);
        }
        status_->setText(visibleHits_.isEmpty()
            ? pt::tr("Активних блокувань не знайдено.", "No active locks found for this target.")
            : pt::tr("Знайдено блокувань: %1", "Found %1 active lock(s).").arg(visibleHits_.size()));
    }

    ScanMode scanMode_ = ScanMode::Path;
    QStringList customTargets_;
    QList<LockEntry> allHits_, visibleHits_;
    QTimer autoTimer_;
    QLineEdit *pathEdit_ = nullptr, *filterEdit_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *detailLbl_ = nullptr, *status_ = nullptr;
};

} // namespace

int main(int argc, char **argv) {
    bool gpuMode = false;
    bool cliMode = false;
    bool endOfOpts = false;
    QStringList targets;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (!endOfOpts && a == "--") { endOfOpts = true; continue; }
        if (!endOfOpts && a == "--gpu") { gpuMode = true; continue; }
        if (!endOfOpts && a == "--cli") { cliMode = true; continue; }
        if (endOfOpts || !a.startsWith("--")) targets << a;
    }

    if (cliMode) {
        QCoreApplication app(argc, argv);
        app.setApplicationName("pt-locksmith");
        if (!gpuMode && targets.isEmpty()) {
            QTextStream(stderr) << "Usage: pt-locksmith --cli [--gpu | <path>...]\n";
            return 2;
        }
        const auto hits = scanLocks(targets, gpuMode);
        QJsonArray arr;
        for (const auto &h : hits) {
            arr.append(QJsonObject{
                {"pid", int(h.pid)}, {"comm", h.comm}, {"user", h.user},
                {"kind", h.kind}, {"path", h.path}, {"cmdline", h.cmdline}, {"vram", h.vram}
            });
        }
        QTextStream(stdout) << QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
        return 0;
    }

    QApplication app(argc, argv);
    app.setApplicationName("pt-locksmith");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    LocksmithWindow w(targets, gpuMode);
    w.show();
    return app.exec();
}
