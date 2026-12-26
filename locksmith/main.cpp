#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <pwd.h>
#include <poll.h>
#include <sys/syscall.h>
#include <signal.h>
#include <unistd.h>
#include <utility>
#include "../ui_kit.h"

namespace {

// Acquire the pidfd before inspecting /proc and keep it across refreshes and
// confirmation dialogs. A recycled numeric PID can never retarget this handle.
class ProcessHandle final {
    Q_DISABLE_COPY(ProcessHandle)
    int fd_ = -1;
public:
    explicit ProcessHandle(pid_t pid) {
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
        fd_ = int(::syscall(SYS_pidfd_open, pid, 0u));
#else
        Q_UNUSED(pid);
#endif
    }
    ProcessHandle(ProcessHandle &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    ~ProcessHandle() { if (fd_ >= 0) ::close(fd_); }

    bool valid() const { return fd_ >= 0; }
    bool running() const {
        pollfd pfd{fd_, POLLIN, 0};
        return valid() && ::poll(&pfd, 1, 0) == 0;
    }
    int send(int sig) const {
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
        if (::syscall(SYS_pidfd_send_signal, fd_, sig, nullptr, 0u) == 0) return 0;
        return errno;
#else
        Q_UNUSED(sig);
        return ENOSYS;
#endif
    }
};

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
    QSharedPointer<ProcessHandle> process;
};

struct LockScan {
    QList<LockEntry> hits;
    bool incomplete = false;
    bool readOnlyHits = false;
};

QString incompleteWarning() {
    return pt::tr("Сканування неповне: частина /proc недоступна. Через обмеження доступу деякі блокування можуть не відображатися.",
                  "Incomplete scan: parts of /proc are inaccessible. Permission restrictions may hide locks.");
}

void noteProcError(bool &incomplete, int error) {
    // Processes and their descriptors routinely disappear during enumeration.
    if (error != ENOENT && error != ESRCH) incomplete = true;
}

dirent *nextEntry(DIR *dir, bool &incomplete) {
    errno = 0;
    auto *entry = ::readdir(dir);
    if (!entry && errno) noteProcError(incomplete, errno);
    return entry;
}

QString readSmallFile(const QString &p) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

QString readLinkPath(const QByteArray &p, bool &incomplete) {
    char buf[4096];
    const ssize_t len = ::readlink(p.constData(), buf, sizeof(buf) - 1);
    if (len < 0) {
        noteProcError(incomplete, errno);
        return {};
    }
    if (len == sizeof(buf) - 1) incomplete = true;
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
    // Linux truncates /proc/<pid>/comm to 15 bytes on older kernels.
    if (critical.contains(comm)) return true;
    if (comm.size() == 15) {
        for (const auto &name : critical)
            if (name.startsWith(comm)) return true;
    }
    return false;
}

QHash<pid_t, QString> queryNvidiaVram() {
    QHash<pid_t, QString> out;
    if (QStandardPaths::findExecutable("nvidia-smi").isEmpty()) return out;
    QHash<pid_t, qint64> totals;
    for (const QString &queryArg : {
             QStringLiteral("--query-compute-apps=pid,used_memory"),
             QStringLiteral("--query-graphics-apps=pid,used_memory")}) {
        if (QThread::currentThread()->isInterruptionRequested()) break;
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

LockScan scanLocks(const QStringList &rawTargets, bool gpuMode) {
    LockScan scan;
    auto &results = scan.hits;
    auto &incomplete = scan.incomplete;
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
        if (targets.isEmpty()) return scan;
    }

    const QHash<pid_t, QString> vramMap = gpuMode ? queryNvidiaVram() : QHash<pid_t, QString>{};
    const pid_t selfPid = ::getpid();
    DIR *procDir = ::opendir("/proc");
    if (!procDir) {
        incomplete = true;
        return scan;
    }
    // hidepid can suppress entire directory entries without an access error.
    for (const auto &line : readSmallFile("/proc/self/mounts").split('\n')) {
        const auto fields = line.split(' ');
        if (fields.size() < 4 || fields[1] != "/proc" || fields[2] != "proc") continue;
        for (const auto &option : fields[3].split(',')) {
            if (option.startsWith("hidepid=") && option != "hidepid=0" && option != "hidepid=off")
                incomplete = true;
        }
    }

    while (auto *ent = nextEntry(procDir, incomplete)) {
        if (QThread::currentThread()->isInterruptionRequested()) break;
        const char *name = ent->d_name;
        if (name[0] < '0' || name[0] > '9') continue;
        bool ok = false;
        const pid_t pid = QString::fromLatin1(name).toInt(&ok);
        if (!ok || pid <= 0 || pid == selfPid) continue;

        ProcessHandle candidate(pid);
        QSharedPointer<ProcessHandle> process;
        const auto firstHit = results.size();
        QSet<QString> dedupPerPid;
        QString comm, user, cmd, cwd, exe;
        if (!gpuMode) {
            cwd = readLinkPath(QString("/proc/%1/cwd").arg(pid).toUtf8(), incomplete);
            exe = readLinkPath(QString("/proc/%1/exe").arg(pid).toUtf8(), incomplete);
        }
        auto addHit = [&](const QString &kind, const QString &matchedPath) {
            const QString key = kind + "|" + matchedPath;
            if (dedupPerPid.contains(key)) return;
            dedupPerPid.insert(key);
            if (results.size() == firstHit) {
                process = QSharedPointer<ProcessHandle>::create(std::move(candidate));
                comm = readSmallFile(QString("/proc/%1/comm").arg(pid)).trimmed();
                user = readProcUser(pid);
                cmd = readProcCmdline(pid);
                if (gpuMode) {
                    cwd = readLinkPath(QString("/proc/%1/cwd").arg(pid).toUtf8(), incomplete);
                    exe = readLinkPath(QString("/proc/%1/exe").arg(pid).toUtf8(), incomplete);
                }
            }
            results.append({pid, comm, user, kind, matchedPath, cmd, cwd, exe, vramMap.value(pid), process});
        };

        if (!gpuMode) {
            if (pathMatches(cwd, targets, isDirs)) addHit("CWD", cwd);
            if (pathMatches(exe, targets, isDirs)) addHit("EXE", exe);
        }

        const QByteArray fdDirPath = QString("/proc/%1/fd").arg(pid).toUtf8();
        if (DIR *fdDir = ::opendir(fdDirPath.constData())) {
            while (auto *fdEnt = nextEntry(fdDir, incomplete)) {
                if (QThread::currentThread()->isInterruptionRequested()) break;
                if (fdEnt->d_name[0] == '.') continue;
                const QString lp = readLinkPath(fdDirPath + "/" + fdEnt->d_name, incomplete);
                if (gpuMode) {
                    if (isGpuDevice(lp)) addHit("GPU", lp);
                } else {
                    if (pathMatches(lp, targets, isDirs)) addHit("FD", lp);
                }
            }
            ::closedir(fdDir);
        } else {
            noteProcError(incomplete, errno);
        }

        if (!gpuMode) {
            // /proc/<pid>/maps reports st_size == 0, so QFile::atEnd() is immediately true; readAll() works reliably.
            QFile maps(QString("/proc/%1/maps").arg(pid));
            if (maps.open(QIODevice::ReadOnly)) {
                const QByteArray raw = maps.readAll();
                if (maps.error() != QFileDevice::NoError) incomplete = true;
                for (const QByteArray &rawLine : raw.split('\n')) {
                    if (QThread::currentThread()->isInterruptionRequested()) break;
                    const QByteArray line = rawLine.trimmed();
                    const int slash = line.indexOf('/');
                    if (slash < 0) continue;
                    QString mp = QString::fromUtf8(line.mid(slash));
                    if (mp.endsWith(" (deleted)")) mp.chop(10);
                    if (pathMatches(mp, targets, isDirs)) addHit("MAP", mp);
                }
            } else if (maps.error() == QFileDevice::PermissionsError || QFileInfo::exists(QString("/proc/%1").arg(pid))) {
                incomplete = true;
            }
        }
        if (results.size() != firstHit) {
            if (process->valid() && !process->running()) {
                // The PID may now belong to a different process than the one inspected.
                results.resize(firstHit);
            } else if (!process->valid() || comm.isEmpty()) {
                scan.readOnlyHits = true;
            }
        }
    }
    ::closedir(procDir);

    std::sort(results.begin(), results.end(), [](const LockEntry &a, const LockEntry &b) {
        if (a.pid != b.pid) return a.pid < b.pid;
        return a.path < b.path;
    });
    return scan;
}

class ScanWorker final : public QThread {
public:
    QStringList targets;
    bool gpu = false;
    LockScan result;
    void run() override { result = scanLocks(targets, gpu); }
};

int signalProcess(const LockEntry &hit, int sig) {
    if (!hit.process->valid() || hit.comm.isEmpty()) return ENOTSUP;
    if (!hit.process->running() || readSmallFile(QString("/proc/%1/comm").arg(hit.pid)).trimmed() != hit.comm)
        return ESRCH;
    return hit.process->send(sig);
}

void copyPid(const QString &pid) {
    QApplication::clipboard()->setText(pid);
    // Keep the selection available after closing without waiting on Wayland.
    if (QGuiApplication::platformName().startsWith("wayland") && !QStandardPaths::findExecutable("wl-copy").isEmpty())
        QProcess::startDetached("wl-copy", {pid});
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

        autoCb_ = new QCheckBox(pt::tr("Автооновлення (2 с)", "Auto-refresh (2 s)"));
        scanBtn_ = new QPushButton;
        scanBtn_->setProperty("ptPrimary", true);
        root->addWidget(pt::makeHeader(
            "object-locked",
            pt::tr("File & GPU Locksmith", "File & GPU Locksmith"),
            pt::tr("Знайдіть процеси, які використовують файл, теку, диск або GPU.",
                   "Find processes using a file, folder, drive or GPU."),
            {autoCb_, scanBtn_}));

        auto *topCard = pt::makeCard();
        auto *tl = new QVBoxLayout(topCard);
        tl->setContentsMargins(12, 10, 12, 10);
        tl->setSpacing(8);

        auto *chips = new QHBoxLayout;
        chips->setSpacing(6);
        gpuChip_ = new QPushButton(QIcon::fromTheme("video-display"), "GPU");
        gpuChip_->setProperty("ptChip", true);
        gpuChip_->setCheckable(true);
        mountsChip_ = new QPushButton(QIcon::fromTheme("drive-removable-media"), pt::tr("Диски", "Drives"));
        mountsChip_->setProperty("ptChip", true);
        mountsChip_->setCheckable(true);
        mountsChip_->setToolTip(pt::tr("Перевірити /run/media та /mnt", "Scan /run/media and /mnt"));
        auto *fileChip = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Файл…", "File…"));
        fileChip->setProperty("ptChip", true);
        auto *dirChip = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Тека…", "Folder…"));
        dirChip->setProperty("ptChip", true);
        chips->addWidget(gpuChip_);
        chips->addWidget(mountsChip_);
        chips->addWidget(fileChip);
        chips->addWidget(dirChip);
        chips->addStretch();
        tl->addLayout(chips);

        auto *bar = new QHBoxLayout;
        pathEdit_ = new QLineEdit;
        pathEdit_->setAcceptDrops(false);
        pathEdit_->setClearButtonEnabled(true);
        pathEdit_->setAccessibleName(pt::tr("Шлях для сканування", "Path to scan"));
        connect(new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_L), this), &QShortcut::activated, this, [this] {
            pathEdit_->setFocus();
            pathEdit_->selectAll();
        });
        filterEdit_ = new QLineEdit;
        filterEdit_->setPlaceholderText(pt::tr("Фільтр процесів…", "Filter processes…"));
        filterEdit_->setClearButtonEnabled(true);
        filterEdit_->setAcceptDrops(false);
        filterEdit_->setAccessibleName(pt::tr("Фільтр процесів", "Filter processes"));
        auto *find = new QShortcut(QKeySequence::Find, this);
        connect(find, &QShortcut::activated, this, [this] {
            filterEdit_->setFocus();
            filterEdit_->selectAll();
        });
        filterEdit_->setMaximumWidth(230);
        bar->addWidget(pathEdit_, 1);
        bar->addWidget(filterEdit_);
        tl->addLayout(bar);
        root->addWidget(topCard);

        table_ = new QTableWidget(0, 7);
        table_->setAlternatingRowColors(true);
        table_->setAccessibleName(pt::tr("Знайдені процеси", "Matching processes"));
        table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        table_->setTabKeyNavigation(false);
        table_->setShowGrid(false);
        table_->verticalHeader()->setDefaultSectionSize(table_->fontMetrics().height() + 16);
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

        detail_ = new QPlainTextEdit;
        detail_->setReadOnly(true);
        detail_->setTabChangesFocus(true);
        detail_->setAccessibleName(pt::tr("Відомості про процес", "Process details"));
        detail_->setPlaceholderText(pt::tr("Виберіть процес, щоб переглянути шлях і команду.",
                                           "Select a process to inspect its path and command."));
        detail_->setMaximumHeight(6 * detail_->fontMetrics().lineSpacing() + 24);
        root->addWidget(detail_);

        warning_ = new QLabel;
        warning_->setWordWrap(true);
        warning_->hide();
        root->addWidget(warning_);

        status_ = new QLabel;
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        status_->setProperty("ptMuted", true);
        root->addWidget(status_);
        auto *footer = new QHBoxLayout;
        revealBtn_ = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Відкрити теку", "Reveal Path"));
        copyBtn_ = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати PID", "Copy PID"));
        actions_ = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Завершити", "End Process"));
        auto *menu = new QMenu(actions_);
        term_ = menu->addAction(pt::tr("Завершити процес (SIGTERM)…", "Terminate Process (SIGTERM)…"));
        kill_ = menu->addAction(pt::tr("Примусово завершити (SIGKILL)…", "Force Kill (SIGKILL)…"));
        menu->addSeparator();
        termAll_ = menu->addAction(pt::tr("Завершити всі показані процеси…", "Terminate All Shown Processes…"));
        actions_->setMenu(menu);
        footer->addWidget(revealBtn_);
        footer->addWidget(copyBtn_);
        footer->addStretch();
        footer->addWidget(actions_);
        root->addLayout(footer);

        autoTimer_.setInterval(2000);
        connect(&autoTimer_, &QTimer::timeout, this, [this] {
            if (!QApplication::activeModalWidget() && !QApplication::activePopupWidget()) refresh();
        });
        connect(autoCb_, &QCheckBox::toggled, this, [this](bool on) {
            if (on) autoTimer_.start(); else autoTimer_.stop();
        });

        connect(fileChip, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getOpenFileName(this, pt::tr("Вибрати файл", "Select File"));
            if (!p.isEmpty()) setTargets(ScanMode::Path, {p});
        });
        connect(dirChip, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getExistingDirectory(this, pt::tr("Вибрати теку", "Select Folder"));
            if (!p.isEmpty()) setTargets(ScanMode::Path, {p});
        });
        connect(gpuChip_, &QPushButton::clicked, this, [this] { setTargets(ScanMode::Gpu); });
        connect(mountsChip_, &QPushButton::clicked, this, [this] { setTargets(ScanMode::Mounts, {"/run/media", "/mnt"}); });
        connect(pathEdit_, &QLineEdit::textEdited, this, [this] {
            scanMode_ = ScanMode::Path;
            gpuChip_->setChecked(false);
            mountsChip_->setChecked(false);
            pathEdit_->setPlaceholderText(pathHint());
            customTargets_.clear();
            invalidateScan();
        });
        connect(scanBtn_, &QPushButton::clicked, this, [this] {
            if (!worker_ || stale_) return refresh();
            autoCb_->setChecked(false);
            worker_->requestInterruption();
            stale_ = true;
            status_->setText(pt::tr("Сканування скасовано.", "Scan canceled."));
            updateActions();
        });
        connect(new QShortcut(QKeySequence::Refresh, this), &QShortcut::activated, this, &LocksmithWindow::refresh);
        connect(pathEdit_, &QLineEdit::returnPressed, this, &LocksmithWindow::refresh);
        connect(filterEdit_, &QLineEdit::textChanged, this, &LocksmithWindow::renderTable);
        connect(table_, &QTableWidget::itemSelectionChanged, this, &LocksmithWindow::updateSelection);
        connect(table_, &QTableWidget::currentCellChanged, this, &LocksmithWindow::updateSelection);
        connect(revealBtn_, &QPushButton::clicked, this, [this] {
            if (const int r = selectedRow(); r >= 0) pt::revealInDolphin(visibleHits_.at(r).path);
        });
        connect(copyBtn_, &QPushButton::clicked, this, [this] {
            if (const int r = selectedRow(); r >= 0) {
                const pid_t pid = visibleHits_[r].pid;
                copyPid(QString::number(pid));
                status_->setText(pt::tr("Скопійовано PID %1", "Copied PID %1").arg(pid));
            }
        });
        connect(term_, &QAction::triggered, this, [this] { sendSignal(SIGTERM); });
        connect(kill_, &QAction::triggered, this, [this] { sendSignal(SIGKILL); });
        connect(termAll_, &QAction::triggered, this, &LocksmithWindow::terminateAll);

        if (initialGpu || initialPaths.isEmpty()) setTargets(ScanMode::Gpu);
        else setTargets(ScanMode::Path, initialPaths);
    }

protected:
    void closeEvent(QCloseEvent *e) override {
        autoTimer_.stop();
        if (worker_) {
            closing_ = true;
            setEnabled(false);
            worker_->requestInterruption();
            e->ignore();
            return;
        }
        QWidget::closeEvent(e);
    }

    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
    }
    void dropEvent(QDropEvent *e) override {
        QStringList dropped;
        for (const QUrl &u : e->mimeData()->urls()) {
            if (u.isLocalFile()) dropped << u.toLocalFile();
        }
        if (dropped.isEmpty()) return;
        setTargets(ScanMode::Path, dropped);
        e->acceptProposedAction();
    }

private:
    static QString pathHint() {
        return pt::tr("Перетягніть файл або теку сюди чи введіть шлях…",
                      "Drop a file or folder here, or enter a path…");
    }

    void setTargets(ScanMode mode, const QStringList &targets = {}) {
        scanMode_ = mode;
        customTargets_ = targets;
        gpuChip_->setChecked(mode == ScanMode::Gpu);
        mountsChip_->setChecked(mode == ScanMode::Mounts);
        pathEdit_->setPlaceholderText(mode == ScanMode::Gpu ? QStringLiteral("/dev/nvidia* · /dev/dri/* · /dev/kfd")
                                      : mode == ScanMode::Mounts ? targets.join(" · ") : pathHint());
        pathEdit_->setText(mode == ScanMode::Path ? targets.join(" ; ") : QString{});
        pathEdit_->setCursorPosition(0);
        refresh();
    }

    int selectedRow() const {
        const int r = table_->currentRow();
        return r >= 0 && r < visibleHits_.size() && table_->selectionModel()->isSelected(table_->currentIndex()) ? r : -1;
    }

    void updateActions() {
        const bool busy = worker_ && !stale_;
        scanBtn_->setText(busy ? pt::tr("Скасувати", "Cancel") : pt::tr("Сканувати", "Scan Now"));
        scanBtn_->setIcon(QIcon::fromTheme(busy ? "process-stop" : "view-refresh"));
        scanBtn_->setEnabled(busy || scanMode_ != ScanMode::Path || !pathEdit_->text().trimmed().isEmpty());
        const int row = selectedRow();
        revealBtn_->setEnabled(row >= 0);
        copyBtn_->setEnabled(row >= 0);
        const bool canSignal = !worker_ && !stale_ && row >= 0 && visibleHits_.at(row).pid > 1 &&
            visibleHits_.at(row).process->valid() && !visibleHits_.at(row).comm.isEmpty();
        term_->setEnabled(canSignal);
        kill_->setEnabled(canSignal);
        termAll_->setEnabled(!worker_ && !stale_ && hasBulkTargets_);
        actions_->setEnabled(canSignal || termAll_->isEnabled());
    }

    void updateSelection() {
        updateActions();
        const int row = selectedRow();
        if (row < 0) {
            detail_->clear();
            return;
        }
        const auto &h = visibleHits_.at(row);
        const auto text = pt::tr("%1 (PID %2 · %3)\nРесурс: %4\nПрограма: %5\nРобоча тека: %6\nКоманда: %7",
                                 "%1 (PID %2 · %3)\nTarget: %4\nExecutable: %5\nWorking folder: %6\nCommand: %7")
                              .arg(h.comm, QString::number(h.pid), h.user, h.path, h.exe, h.cwd, h.cmdline);
        if (detail_->toPlainText() != text) detail_->setPlainText(text);
    }

    bool confirmSignal(const QString &action, const QString &message, const QString &details = {}) {
        QMessageBox prompt(QMessageBox::Warning, pt::tr("Завершення процесів", "End Processes"),
                           message, QMessageBox::Cancel, this);
        prompt.setTextFormat(Qt::PlainText);
        prompt.setInformativeText(pt::tr("Незбережені дані може бути втрачено.", "Unsaved work may be lost."));
        if (!details.isEmpty()) prompt.setDetailedText(details);
        auto *proceed = prompt.addButton(action, QMessageBox::DestructiveRole);
        prompt.setDefaultButton(QMessageBox::Cancel);
        prompt.exec();
        return prompt.clickedButton() == proceed;
    }

    void sendSignal(int sig) {
        const int r = selectedRow();
        if (worker_ || stale_ || r < 0) return;
        const LockEntry h = visibleHits_[r]; // copy by value before modal dialog
        if (!h.process->valid() || h.comm.isEmpty()) {
            QMessageBox::warning(this, pt::tr("Сигнал недоступний", "Signal unavailable"),
                pt::tr("Не вдалося підтвердити процес через pidfd. Сигнал не надіслано.",
                       "Cannot verify this process with a pidfd. No signal was sent."));
            return;
        }
        if (h.pid <= 1 || h.pid == ::getpid()) {
            QMessageBox::warning(this, pt::tr("Захищений процес", "Protected Process"),
                                 pt::tr("Неможливо надіслати сигнал системному PID %1.", "Cannot signal protected PID %1.").arg(h.pid));
            return;
        }

        const QString sigName = (sig == SIGKILL) ? "SIGKILL" : "SIGTERM";
        QString msg = pt::tr("Надіслати %1 процесу «%2» (PID %3)?", "Send %1 to \"%2\" (PID %3)?")
                          .arg(sigName, h.comm, QString::number(h.pid));
        if (isCriticalSessionProcess(h.pid, h.comm)) {
            msg += "\n\n" + pt::tr("УВАГА: Це критичний процес сеансу Plasma/Wayland! Його завершення може негайно закрити робочий стіл.",
                                   "WARNING: This is a critical Plasma/Wayland desktop process! Terminating it may immediately end your session.");
        }
        const bool confirmed = confirmSignal(sig == SIGKILL ? pt::tr("Примусово завершити", "Force Kill")
                                                            : pt::tr("Завершити", "Terminate"), msg, h.cmdline);
        if (!confirmed) return;

        const int error = signalProcess(h, sig);
        if (error == 0) {
            notice_ = pt::tr("Надіслано %1 процесу PID %2.", "Sent %1 to PID %2.").arg(sigName, QString::number(h.pid));
            status_->setText(notice_);
            QTimer::singleShot(300, this, &LocksmithWindow::refresh);
        } else if (error == ESRCH) {
            QMessageBox::warning(this, pt::tr("Процес змінився", "Process changed"),
                pt::tr("Процес PID %1 вже завершився або змінився.", "Process PID %1 already exited or changed.").arg(h.pid));
            refresh();
        } else {
            const QString errStr = QString::fromLocal8Bit(std::strerror(error));
            QMessageBox::warning(this, pt::tr("Помилка", "Error"),
                                 pt::tr("Не вдалося надіслати сигнал: %1", "Failed to send signal: %1").arg(errStr));
        }
    }

    void terminateAll() {
        if (worker_ || stale_) return;
        QList<LockEntry> targets;
        QSet<pid_t> seen;
        int skippedProtected = 0, unavailable = 0;
        for (const auto &h : std::as_const(visibleHits_)) {
            if (seen.contains(h.pid)) continue;
            seen.insert(h.pid);
            if (isCriticalSessionProcess(h.pid, h.comm)) ++skippedProtected;
            else if (!h.process->valid() || h.comm.isEmpty()) ++unavailable;
            else targets.append(h);
        }
        if (targets.isEmpty()) {
            status_->setText(pt::tr("Немає процесів для завершення. Захищено: %1 · Не підтверджено: %2",
                                    "No processes to terminate. Protected: %1 · Unverified: %2")
                                 .arg(skippedProtected).arg(unavailable));
            return;
        }

        QString prompt = pt::tr("Надіслати SIGTERM показаним процесам (%1)? Список наведено в подробицях.",
                                "Send SIGTERM to %1 shown process(es)? See details for the list.").arg(targets.size());
        QStringList names;
        for (const auto &h : std::as_const(targets))
            names << QStringLiteral("PID %1 · %2 · %3").arg(QString::number(h.pid), h.comm, h.user);
        if (skippedProtected > 0) {
            prompt += "\n" + pt::tr("(Захищені процеси сеансу, пропущено: %1)",
                                    "(Protected desktop session processes skipped: %1)").arg(skippedProtected);
        }
        if (unavailable > 0) {
            prompt += "\n" + pt::tr("Пропущено непідтверджених процесів: %1",
                                    "Unverified processes skipped: %1").arg(unavailable);
        }
        const bool confirmed = confirmSignal(pt::tr("Завершити всі показані", "Terminate All Shown"),
                                             prompt, names.join('\n'));
        if (!confirmed) return;

        int ok = 0;
        QStringList failures;
        for (const auto &h : std::as_const(targets)) {
            const int error = signalProcess(h, SIGTERM);
            if (error == 0) ++ok;
            else failures << QString("PID %1: %2").arg(h.pid).arg(QString::fromLocal8Bit(std::strerror(error)));
        }
        notice_ = pt::tr("Надіслано SIGTERM %1 процесам.", "Sent SIGTERM to %1 process(es).").arg(ok);
        status_->setText(notice_);
        if (!failures.isEmpty()) {
            QMessageBox::warning(this, pt::tr("Сигнал не надіслано", "Signal not sent"), failures.join('\n'));
        }
        QTimer::singleShot(350, this, &LocksmithWindow::refresh);
    }

    void invalidateScan() {
        if (worker_) worker_->requestInterruption();
        stale_ = true;
        pending_ = false;
        scan_ = {};
        notice_.clear();
        visibleHits_.clear();
        table_->setRowCount(0);
        warning_->hide();
        updateSelection();
        status_->setText(scanMode_ == ScanMode::Path && pathEdit_->text().trimmed().isEmpty()
            ? pt::tr("Введіть шлях або виберіть ресурс.", "Enter a path or choose a resource.")
            : pt::tr("Натисніть Enter або «Сканувати».", "Press Enter or Scan Now."));
    }

    void refresh() {
        if (closing_) return;
        const bool isGpu = scanMode_ == ScanMode::Gpu;
        const QStringList tgts = (isGpu || !customTargets_.isEmpty())
                                     ? customTargets_ : QStringList{pathEdit_->text().trimmed()};
        if (isGpu != lastGpu_ || tgts != lastTargets_) invalidateScan();
        if (!isGpu && (tgts.isEmpty() || (tgts.size() == 1 && tgts.first().isEmpty()))) return;
        if (worker_) {
            pending_ = stale_;
            return;
        }

        lastGpu_ = isGpu;
        lastTargets_ = tgts;
        stale_ = false;
        table_->setColumnHidden(4, !isGpu);
        status_->setText(pt::tr("Сканування…", "Scanning…"));
        auto *worker = new ScanWorker;
        worker_ = worker;
        updateActions();
        worker->targets = tgts;
        worker->gpu = isGpu;
        connect(worker, &QThread::finished, this, [this, worker] {
            worker_ = nullptr;
            worker->deleteLater();
            if (closing_) {
                close();
                return;
            }
            if (pending_) {
                pending_ = false;
                refresh();
                return;
            }
            if (stale_) return;
            scan_ = std::move(worker->result);
            QStringList warnings;
            if (scan_.incomplete) warnings << incompleteWarning();
            if (scan_.readOnlyHits)
                warnings << pt::tr("Деякі процеси доступні лише для перегляду: не вдалося підтвердити їх через pidfd.",
                                   "Some processes are read-only: their identity could not be verified with a pidfd.");
            warning_->setText(warnings.join('\n'));
            warning_->setVisible(!warnings.isEmpty());
            renderTable();
            if (!notice_.isEmpty())
                status_->setText(std::exchange(notice_, QString{}) + " " + status_->text());
        });
        worker->start();
    }

    void renderTable() {
        const QSignalBlocker blocker(table_);
        pid_t prevPid = 0;
        QString prevPath, prevKind;
        if (const int cur = selectedRow(); cur >= 0) {
            const auto &previous = visibleHits_.at(cur);
            if (previous.process->running()) {
                prevPid = previous.pid;
                prevPath = previous.path;
                prevKind = previous.kind;
            }
        }
        visibleHits_.clear();
        hasBulkTargets_ = false;
        const QString f = filterEdit_->text().trimmed();
        for (const auto &h : std::as_const(scan_.hits)) {
            if (!f.isEmpty() && !h.comm.contains(f, Qt::CaseInsensitive) && !h.path.contains(f, Qt::CaseInsensitive) &&
                !h.cmdline.contains(f, Qt::CaseInsensitive) && !h.user.contains(f, Qt::CaseInsensitive) &&
                !QString::number(h.pid).contains(f)) continue;
            if (!hasBulkTargets_ && h.process->valid() && !h.comm.isEmpty() && !isCriticalSessionProcess(h.pid, h.comm))
                hasBulkTargets_ = true;
            visibleHits_.append(h);
        }
        table_->setRowCount(visibleHits_.size());
        int restoreRow = -1;
        for (int i = 0; i < visibleHits_.size(); ++i) {
            const auto &h = visibleHits_[i];
            if (h.pid == prevPid && h.path == prevPath && h.kind == prevKind) restoreRow = i;
            auto *procItem = new QTableWidgetItem(QIcon::fromTheme("application-x-executable"), h.comm);
            QFont bf = procItem->font(); bf.setBold(true); procItem->setFont(bf);
            auto *kindItem = new QTableWidgetItem(h.kind);
            kindItem->setToolTip(h.kind == "GPU" ? pt::tr("Графічний пристрій", "Graphics device")
                : h.kind == "FD" ? pt::tr("Відкритий файл", "Open file")
                : h.kind == "MAP" ? pt::tr("Відображення в пам’яті", "Memory mapping")
                : h.kind == "EXE" ? pt::tr("Виконуваний файл", "Executable")
                                  : pt::tr("Робоча тека", "Working folder"));
            table_->setItem(i, 0, procItem);
            table_->setItem(i, 1, new QTableWidgetItem(QString::number(h.pid)));
            table_->setItem(i, 2, new QTableWidgetItem(h.user));
            table_->setItem(i, 3, kindItem);
            table_->setItem(i, 4, new QTableWidgetItem(h.vram.isEmpty() ? "—" : h.vram));
            table_->setItem(i, 5, new QTableWidgetItem(h.path));
            table_->setItem(i, 6, new QTableWidgetItem(h.cmdline));
        }
        if (restoreRow >= 0) table_->selectRow(restoreRow);
        else {
            table_->clearSelection();
            table_->setCurrentCell(-1, -1);
        }
        updateSelection();
        if (stale_ || worker_) return;
        if (!visibleHits_.isEmpty())
            status_->setText(pt::tr("Показано збігів: %1 з %2", "Showing %1 of %2 matches.")
                                 .arg(visibleHits_.size()).arg(scan_.hits.size()));
        else if (!f.isEmpty())
            status_->setText(pt::tr("Немає збігів за фільтром.", "No locks match this filter."));
        else if (scan_.incomplete)
            status_->setText(pt::tr("Серед доступних процесів блокувань не знайдено.", "No locks found among accessible processes."));
        else
            status_->setText(pt::tr("Активних блокувань не знайдено.", "No active locks found for this target."));
    }

    ScanMode scanMode_ = ScanMode::Path;
    QStringList customTargets_;
    LockScan scan_;
    QList<LockEntry> visibleHits_;
    ScanWorker *worker_ = nullptr;
    QStringList lastTargets_;
    QString notice_;
    bool hasBulkTargets_ = false;
    bool lastGpu_ = false, stale_ = true, pending_ = false, closing_ = false;
    QLabel *warning_ = nullptr;
    QTimer autoTimer_;
    QLineEdit *pathEdit_ = nullptr, *filterEdit_ = nullptr;
    QTableWidget *table_ = nullptr;
    QPlainTextEdit *detail_ = nullptr;
    QLabel *status_ = nullptr;
    QCheckBox *autoCb_ = nullptr;
    QPushButton *scanBtn_ = nullptr, *gpuChip_ = nullptr, *mountsChip_ = nullptr;
    QPushButton *revealBtn_ = nullptr, *copyBtn_ = nullptr, *actions_ = nullptr;
    QAction *term_ = nullptr, *kill_ = nullptr, *termAll_ = nullptr;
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
        const auto scan = scanLocks(targets, gpuMode);
        if (scan.incomplete) QTextStream(stderr) << incompleteWarning() << '\n';
        QJsonArray arr;
        for (const auto &h : scan.hits) {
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
