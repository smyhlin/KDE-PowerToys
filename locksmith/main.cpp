#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <dirent.h>
#include <pwd.h>
#include <signal.h>
#include <unistd.h>
#include "../theme_i18n.h"

namespace {

struct LockEntry {
    pid_t pid = 0;
    QString comm;
    QString user;
    QString kind; // FD, CWD, MAP, GPU
    QString path;
    QString cmdline;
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

bool pathMatches(const QString &candidate, const QString &target, bool targetIsDir) {
    if (candidate.isEmpty()) return false;
    if (candidate == target) return true;
    if (targetIsDir) {
        const QString prefix = target.endsWith('/') ? target : (target + '/');
        return candidate.startsWith(prefix);
    }
    return false;
}

bool isGpuDevice(const QString &p) {
    return p.startsWith("/dev/nvidia") || p.startsWith("/dev/dri/renderD") || p == "/dev/kfd";
}

QList<LockEntry> scanLocks(const QString &targetRaw, bool gpuMode) {
    QList<LockEntry> results;
    QString target;
    bool targetIsDir = false;
    if (!gpuMode) {
        if (targetRaw.isEmpty()) return results;
        QFileInfo fi(targetRaw);
        target = fi.canonicalFilePath();
        if (target.isEmpty()) target = fi.absoluteFilePath();
        targetIsDir = fi.isDir();
    }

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
        QString comm;
        QString user;
        QString cmd;
        auto addHit = [&](const QString &kind, const QString &matchedPath) {
            const QString key = kind + "|" + matchedPath;
            if (dedupPerPid.contains(key)) return;
            dedupPerPid.insert(key);
            if (comm.isEmpty()) {
                comm = readSmallFile(QString("/proc/%1/comm").arg(pid)).trimmed();
                user = readProcUser(pid);
                cmd = readProcCmdline(pid);
            }
            results.append({pid, comm, user, kind, matchedPath, cmd});
        };

        // 1. CWD
        if (!gpuMode) {
            const QString cwd = readLinkPath(QString("/proc/%1/cwd").arg(pid).toUtf8());
            if (pathMatches(cwd, target, targetIsDir)) addHit("CWD", cwd);
        }

        // 2. Open File Descriptors
        const QByteArray fdDirPath = QString("/proc/%1/fd").arg(pid).toUtf8();
        if (DIR *fdDir = ::opendir(fdDirPath.constData())) {
            while (auto *fdEnt = ::readdir(fdDir)) {
                if (fdEnt->d_name[0] == '.') continue;
                const QString lp = readLinkPath(fdDirPath + "/" + fdEnt->d_name);
                if (gpuMode) {
                    if (isGpuDevice(lp)) addHit("GPU", lp);
                } else {
                    if (pathMatches(lp, target, targetIsDir)) addHit("FD", lp);
                }
            }
            ::closedir(fdDir);
        }

        // 3. Memory-mapped files (/proc/<pid>/maps) for non-GPU mode
        if (!gpuMode) {
            QFile maps(QString("/proc/%1/maps").arg(pid));
            if (maps.open(QIODevice::ReadOnly)) {
                while (!maps.atEnd()) {
                    const QByteArray line = maps.readLine().trimmed();
                    const int slash = line.indexOf('/');
                    if (slash < 0) continue;
                    QString mp = QString::fromUtf8(line.mid(slash));
                    if (mp.endsWith(" (deleted)")) mp.chop(10);
                    if (pathMatches(mp, target, targetIsDir)) {
                        addHit("MAP", mp);
                    }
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
    LocksmithWindow(const QString &initialPath, bool initialGpu)
        : gpuMode_(initialGpu) {
        setWindowTitle(pt::tr("File & GPU Locksmith — Хто тримає файл", "File & GPU Locksmith — Process Locks"));
        setWindowIcon(QIcon::fromTheme("object-locked"));
        resize(920, 520);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(10);

        auto *title = new QLabel(pt::tr("File & GPU Locksmith", "File & GPU Locksmith"));
        QFont tf = title->font();
        tf.setPointSize(tf.pointSize() + 4);
        tf.setBold(true);
        title->setFont(tf);
        root->addWidget(title);

        auto *bar = new QHBoxLayout();
        pathEdit_ = new QLineEdit(initialPath);
        pathEdit_->setPlaceholderText(pt::tr("Шлях до файлу, теки або точки монтування…",
                                             "Path to file, directory, or mount point…"));
        auto *fileBtn = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Файл…", "File…"));
        auto *dirBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Тека…", "Folder…"));
        auto *gpuBtn = new QPushButton(QIcon::fromTheme("video-display"), pt::tr("Сканувати GPU", "Scan GPU"));
        auto *scanBtn = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Сканувати", "Scan"));
        scanBtn->setDefault(true);

        bar->addWidget(pathEdit_, 1);
        bar->addWidget(fileBtn);
        bar->addWidget(dirBtn);
        bar->addWidget(gpuBtn);
        bar->addWidget(scanBtn);
        root->addLayout(bar);

        table_ = new QTableWidget(0, 6);
        table_->setHorizontalHeaderLabels({
            pt::tr("Процес", "Process"),
            "PID",
            pt::tr("Користувач", "User"),
            pt::tr("Тип", "Type"),
            pt::tr("Ресурс", "Target"),
            pt::tr("Команда", "Command")
        });
        table_->verticalHeader()->setVisible(false);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->setSelectionMode(QAbstractItemView::SingleSelection);
        table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Interactive);
        table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
        table_->setColumnWidth(4, 240);
        root->addWidget(table_, 1);

        auto *footer = new QHBoxLayout();
        status_ = new QLabel();
        auto *copyBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати PID", "Copy PID"));
        auto *termBtn = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Завершити (SIGTERM)", "Terminate (SIGTERM)"));
        auto *killBtn = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Примусово (SIGKILL)", "Force Kill (SIGKILL)"));
        footer->addWidget(status_, 1);
        footer->addWidget(copyBtn);
        footer->addWidget(termBtn);
        footer->addWidget(killBtn);
        root->addLayout(footer);

        connect(fileBtn, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getOpenFileName(this, pt::tr("Вибрати файл", "Select File"));
            if (!p.isEmpty()) { gpuMode_ = false; pathEdit_->setText(p); refresh(); }
        });
        connect(dirBtn, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getExistingDirectory(this, pt::tr("Вибрати теку", "Select Folder"));
            if (!p.isEmpty()) { gpuMode_ = false; pathEdit_->setText(p); refresh(); }
        });
        connect(gpuBtn, &QPushButton::clicked, this, [this] {
            gpuMode_ = true;
            pathEdit_->setText("/dev/nvidia* · /dev/dri/renderD*");
            refresh();
        });
        connect(scanBtn, &QPushButton::clicked, this, [this] {
            if (!pathEdit_->text().startsWith("/dev/nvidia*")) gpuMode_ = false;
            refresh();
        });
        connect(pathEdit_, &QLineEdit::returnPressed, this, [this] {
            gpuMode_ = false;
            refresh();
        });
        connect(copyBtn, &QPushButton::clicked, this, [this] {
            const pid_t pid = selectedPid();
            if (pid > 0) {
                QApplication::clipboard()->setText(QString::number(pid));
                status_->setText(pt::tr("Скопійовано PID %1", "Copied PID %1").arg(pid));
            }
        });
        connect(termBtn, &QPushButton::clicked, this, [this] { sendSignal(SIGTERM); });
        connect(killBtn, &QPushButton::clicked, this, [this] { sendSignal(SIGKILL); });

        if (gpuMode_) {
            pathEdit_->setText("/dev/nvidia* · /dev/dri/renderD*");
            refresh();
        } else if (!initialPath.isEmpty()) {
            refresh();
        } else {
            status_->setText(pt::tr("Виберіть файл/теку або натисніть «Сканувати GPU».",
                                    "Pick a file/folder or click \"Scan GPU\"."));
        }
    }

private:
    pid_t selectedPid() const {
        const int row = table_->currentRow();
        if (row < 0) return 0;
        auto *item = table_->item(row, 1);
        return item ? item->text().toInt() : 0;
    }

    void sendSignal(int sig) {
        const pid_t pid = selectedPid();
        if (pid <= 0) return;
        const int row = table_->currentRow();
        const QString proc = table_->item(row, 0) ? table_->item(row, 0)->text() : QString();
        const QString sigName = (sig == SIGKILL) ? "SIGKILL" : "SIGTERM";
        const auto ans = QMessageBox::question(
            this,
            pt::tr("Підтвердження сигналу", "Confirm Signal"),
            pt::tr("Надіслати %1 процесу «%2» (PID %3)?", "Send %1 to process \"%2\" (PID %3)?")
                .arg(sigName, proc).arg(pid));
        if (ans != QMessageBox::Yes) return;

        if (::kill(pid, sig) == 0) {
            status_->setText(pt::tr("Надіслано %1 процесу PID %2.", "Sent %1 to PID %2.").arg(sigName).arg(pid));
            QTimer::singleShot(300, this, &LocksmithWindow::refresh);
        } else {
            QMessageBox::warning(this, pt::tr("Помилка", "Error"),
                                 pt::tr("Не вдалося надіслати сигнал (можливо, процес іншого користувача).",
                                        "Failed to send signal (process may belong to another user)."));
        }
    }

    void refresh() {
        const auto hits = scanLocks(pathEdit_->text().trimmed(), gpuMode_);
        table_->setRowCount(hits.size());
        for (int i = 0; i < hits.size(); ++i) {
            const auto &h = hits[i];
            table_->setItem(i, 0, new QTableWidgetItem(h.comm));
            table_->setItem(i, 1, new QTableWidgetItem(QString::number(h.pid)));
            table_->setItem(i, 2, new QTableWidgetItem(h.user));
            table_->setItem(i, 3, new QTableWidgetItem(h.kind));
            table_->setItem(i, 4, new QTableWidgetItem(h.path));
            table_->setItem(i, 5, new QTableWidgetItem(h.cmdline));
        }
        if (hits.isEmpty()) {
            status_->setText(gpuMode_
                ? pt::tr("Активних процесів на GPU не виявлено (у межах прав користувача).",
                         "No active GPU locks found (within current user permissions).")
                : pt::tr("Жоден доступний процес не тримає цей ресурс.",
                         "No accessible process is locking this path."));
        } else {
            status_->setText(pt::tr("Знайдено блокувань: %1", "Found %1 active lock(s).").arg(hits.size()));
        }
    }

    bool gpuMode_ = false;
    QLineEdit *pathEdit_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *status_ = nullptr;
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-locksmith");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyTheme(app);

    const QStringList args = app.arguments();
    const bool gpuMode = args.contains("--gpu");
    const bool cliMode = args.contains("--cli");
    QString target;
    for (int i = 1; i < args.size(); ++i) {
        if (!args[i].startsWith("--")) { target = args[i]; break; }
    }

    if (cliMode) {
        const auto hits = scanLocks(target, gpuMode);
        QJsonArray arr;
        for (const auto &h : hits) {
            arr.append(QJsonObject{
                {"pid", int(h.pid)}, {"comm", h.comm}, {"user", h.user},
                {"kind", h.kind}, {"path", h.path}, {"cmdline", h.cmdline}
            });
        }
        QTextStream(stdout) << QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
        return 0;
    }

    LocksmithWindow w(target, gpuMode);
    w.show();
    return app.exec();
}
