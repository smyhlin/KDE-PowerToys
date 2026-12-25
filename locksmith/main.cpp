#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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
    QString kind; // FD, CWD, MAP, GPU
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

QHash<pid_t, QString> queryNvidiaVram() {
    QHash<pid_t, QString> map;
    if (QStandardPaths::findExecutable("nvidia-smi").isEmpty()) return map;
    QProcess p;
    p.start("nvidia-smi", {"--query-compute-apps=pid,used_memory", "--format=csv,noheader,nounits"});
    if (p.waitForFinished(1500) && p.exitCode() == 0) {
        for (const QString &line : QString::fromUtf8(p.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts)) {
            const auto parts = line.split(',');
            if (parts.size() >= 2) {
                const pid_t pid = parts[0].trimmed().toInt();
                const QString mb = parts[1].trimmed();
                if (pid > 0 && !mb.isEmpty()) map[pid] = mb + " MiB";
            }
        }
    }
    return map;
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
    return p.startsWith("/dev/nvidia") || p.startsWith("/dev/dri/renderD") || p == "/dev/kfd";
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
            QFile maps(QString("/proc/%1/maps").arg(pid));
            if (maps.open(QIODevice::ReadOnly)) {
                while (!maps.atEnd()) {
                    const QByteArray line = maps.readLine().trimmed();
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

class LocksmithWindow final : public QWidget {
public:
    LocksmithWindow(const QString &initialPath, bool initialGpu) : gpuMode_(initialGpu) {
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

        // Quick target chips + path input card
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
        pathEdit_ = new QLineEdit(initialPath);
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

        // Table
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

        // Selected process detail card
        auto *detCard = pt::makeCard(nullptr, true);
        auto *dl = new QVBoxLayout(detCard);
        dl->setContentsMargins(12, 8, 12, 8);
        detailLbl_ = new QLabel(pt::tr("Оберіть рядок у таблиці, щоб побачити повний шлях і команду процесу.",
                                       "Select a process row to inspect its executable path, CWD, and full command line."));
        detailLbl_->setProperty("ptMuted", true);
        detailLbl_->setWordWrap(true);
        detailLbl_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        dl->addWidget(detailLbl_);
        root->addWidget(detCard);

        // Footer Actions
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
            if (!p.isEmpty()) { gpuMode_ = false; customTargets_.clear(); pathEdit_->setText(p); refresh(); }
        });
        connect(dirChip, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getExistingDirectory(this, pt::tr("Вибрати теку", "Select Folder"));
            if (!p.isEmpty()) { gpuMode_ = false; customTargets_.clear(); pathEdit_->setText(p); refresh(); }
        });
        connect(gpuChip, &QPushButton::clicked, this, [this] {
            gpuMode_ = true; customTargets_.clear();
            pathEdit_->setText("/dev/nvidia* · /dev/dri/renderD*");
            refresh();
        });
        connect(mountsChip, &QPushButton::clicked, this, [this] {
            gpuMode_ = false;
            customTargets_ = {"/run/media", "/mnt"};
            pathEdit_->setText("/run/media · /mnt");
            refresh();
        });
        connect(scanBtn, &QPushButton::clicked, this, [this] {
            if (!pathEdit_->text().contains(" · ")) { gpuMode_ = false; customTargets_.clear(); }
            refresh();
        });
        connect(pathEdit_, &QLineEdit::returnPressed, this, [this] {
            gpuMode_ = false; customTargets_.clear(); refresh();
        });
        connect(filterEdit_, &QLineEdit::textChanged, this, &LocksmithWindow::renderTable);
        connect(table_, &QTableWidget::currentCellChanged, this, [this](int row) {
            if (row < 0 || row >= visibleHits_.size()) return;
            const auto &h = visibleHits_[row];
            detailLbl_->setText(QString("<b>%1</b> (PID %2 · %3)<br><b>EXE:</b> %4<br><b>CWD:</b> %5<br><b>CMD:</b> %6")
                                    .arg(h.comm.toHtmlEscaped()).arg(h.pid).arg(h.user.toHtmlEscaped(),
                                         h.exe.toHtmlEscaped(), h.cwd.toHtmlEscaped(), h.cmdline.toHtmlEscaped()));
        });
        connect(revealBtn, &QPushButton::clicked, this, [this] {
            const int r = table_->currentRow();
            if (r >= 0 && r < visibleHits_.size()) pt::revealInDolphin(visibleHits_[r].path);
        });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            const int r = table_->currentRow();
            if (r >= 0 && r < visibleHits_.size()) {
                QApplication::clipboard()->setText(QString::number(visibleHits_[r].pid));
                status_->setText(pt::tr("Скопійовано PID %1", "Copied PID %1").arg(visibleHits_[r].pid));
            }
        });
        connect(termBtn, &QPushButton::clicked, this, [this] { sendSignal(SIGTERM); });
        connect(killBtn, &QPushButton::clicked, this, [this] { sendSignal(SIGKILL); });
        connect(termAllBtn, &QPushButton::clicked, this, [this] { terminateAll(); });

        if (gpuMode_) {
            pathEdit_->setText("/dev/nvidia* · /dev/dri/renderD*");
            refresh();
        } else if (!initialPath.isEmpty()) {
            refresh();
        } else {
            // Default to GPU scan immediately so the user never sees a blank empty table!
            gpuMode_ = true;
            pathEdit_->setText("/dev/nvidia* · /dev/dri/renderD*");
            refresh();
        }
    }

protected:
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
    }
    void dropEvent(QDropEvent *e) override {
        for (const QUrl &u : e->mimeData()->urls()) {
            if (u.isLocalFile()) {
                gpuMode_ = false;
                customTargets_.clear();
                pathEdit_->setText(u.toLocalFile());
                refresh();
                break;
            }
        }
        e->acceptProposedAction();
    }

private:
    void sendSignal(int sig) {
        const int r = table_->currentRow();
        if (r < 0 || r >= visibleHits_.size()) return;
        const auto &h = visibleHits_[r];
        const QString sigName = (sig == SIGKILL) ? "SIGKILL" : "SIGTERM";
        if (QMessageBox::question(this, pt::tr("Підтвердження", "Confirm Signal"),
                                  pt::tr("Надіслати %1 процесу «%2» (PID %3)?", "Send %1 to \"%2\" (PID %3)?")
                                      .arg(sigName, h.comm).arg(h.pid)) != QMessageBox::Yes) return;
        if (::kill(h.pid, sig) == 0) {
            status_->setText(pt::tr("Надіслано %1 процесу PID %2.", "Sent %1 to PID %2.").arg(sigName).arg(h.pid));
            QTimer::singleShot(300, this, &LocksmithWindow::refresh);
        } else {
            QMessageBox::warning(this, pt::tr("Помилка", "Error"),
                                 pt::tr("Не вдалося надіслати сигнал (недостатньо прав).", "Failed to send signal (permission denied)."));
        }
    }

    void terminateAll() {
        QSet<pid_t> pids;
        for (const auto &h : visibleHits_) pids.insert(h.pid);
        if (pids.isEmpty()) return;
        if (QMessageBox::question(this, pt::tr("Завершити всі процеси", "Terminate All"),
                                  pt::tr("Надіслати SIGTERM усім знайденим процесам (%1)?",
                                         "Send SIGTERM to all %1 unique matching process(es)?").arg(pids.size())) != QMessageBox::Yes) return;
        int ok = 0;
        for (pid_t pid : pids) if (::kill(pid, SIGTERM) == 0) ++ok;
        status_->setText(pt::tr("Надіслано SIGTERM %1 процесам.", "Sent SIGTERM to %1 process(es).").arg(ok));
        QTimer::singleShot(350, this, &LocksmithWindow::refresh);
    }

    void refresh() {
        const QStringList tgts = customTargets_.isEmpty() ? QStringList{pathEdit_->text().trimmed()} : customTargets_;
        allHits_ = scanLocks(tgts, gpuMode_);
        table_->setColumnHidden(4, !gpuMode_);
        renderTable();
    }

    void renderTable() {
        visibleHits_.clear();
        const QString f = filterEdit_->text().trimmed().toLower();
        for (const auto &h : allHits_) {
            if (!f.isEmpty() && !h.comm.toLower().contains(f) && !h.path.toLower().contains(f) &&
                !h.cmdline.toLower().contains(f) && !QString::number(h.pid).contains(f)) continue;
            visibleHits_.append(h);
        }
        table_->setRowCount(visibleHits_.size());
        for (int i = 0; i < visibleHits_.size(); ++i) {
            const auto &h = visibleHits_[i];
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
        status_->setText(visibleHits_.isEmpty()
            ? pt::tr("Активних блокувань не знайдено.", "No active locks found for this target.")
            : pt::tr("Знайдено блокувань: %1", "Found %1 active lock(s).").arg(visibleHits_.size()));
    }

    bool gpuMode_ = false;
    QStringList customTargets_;
    QList<LockEntry> allHits_, visibleHits_;
    QTimer autoTimer_;
    QLineEdit *pathEdit_ = nullptr, *filterEdit_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *detailLbl_ = nullptr, *status_ = nullptr;
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-locksmith");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    const QStringList args = app.arguments();
    const bool gpuMode = args.contains("--gpu");
    const bool cliMode = args.contains("--cli");
    QString target;
    for (int i = 1; i < args.size(); ++i) {
        if (!args[i].startsWith("--")) { target = args[i]; break; }
    }

    if (cliMode) {
        const auto hits = scanLocks({target}, gpuMode);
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

    LocksmithWindow w(target, gpuMode);
    w.show();
    return app.exec();
}
