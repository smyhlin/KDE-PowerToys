#include <QtWidgets>
#include <QtNetwork>
#include <QCryptographicHash>
#include <QMimeDatabase>
#include <QDateTime>
#include <sys/stat.h>
#include "../ui_kit.h"

namespace {

QString hashFileInterruptible(const QString &path, QCryptographicHash::Algorithm alg, const QThread *thread) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(alg);
    char buf[65536];
    while (!f.atEnd()) {
        if (thread && thread->isInterruptionRequested()) return {};
        const qint64 n = f.read(buf, sizeof(buf));
        if (n < 0) return {};
        if (n > 0) h.addData(QByteArrayView(buf, n));
    }
    return QString::fromLatin1(h.result().toHex());
}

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
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return;
        QCryptographicHash m(QCryptographicHash::Md5);
        QCryptographicHash s1(QCryptographicHash::Sha1);
        QCryptographicHash s256(QCryptographicHash::Sha256);
        QCryptographicHash s512(QCryptographicHash::Sha512);
        char buf[65536];
        while (!f.atEnd()) {
            if (isInterruptionRequested()) return;
            const qint64 n = f.read(buf, sizeof(buf));
            if (n < 0) return;
            if (n > 0) {
                const QByteArrayView v(buf, n);
                m.addData(v); s1.addData(v); s256.addData(v); s512.addData(v);
            }
        }
        result.md5 = QString::fromLatin1(m.result().toHex());
        result.sha1 = QString::fromLatin1(s1.result().toHex());
        result.sha256 = QString::fromLatin1(s256.result().toHex());
        result.sha512 = QString::fromLatin1(s512.result().toHex());
    }
};

struct DupGroup {
    qint64 fileSize = 0;
    QString sha256;
    QStringList paths;
};

class DupScanner : public QThread {
    Q_OBJECT
public:
    QStringList roots;
    QList<DupGroup> groups;
    bool cancelled = false;
signals:
    void progressText(const QString &txt);
protected:
    void run() override {
        groups.clear();
        cancelled = false;
        QHash<qint64, QStringList> bySize;
        QSet<QString> seenPaths;
        QSet<QPair<quint64, quint64>> seenInodes;
        int scanned = 0;

        auto considerFile = [&](const QFileInfo &fi) {
            if (!fi.isFile() || fi.isSymLink() || fi.size() <= 0) return;
            const QString canon = fi.canonicalFilePath();
            if (canon.isEmpty() || seenPaths.contains(canon)) return;
            struct stat st {};
            if (::lstat(QFile::encodeName(canon).constData(), &st) == 0) {
                const QPair<quint64, quint64> devIno{quint64(st.st_dev), quint64(st.st_ino)};
                if (seenInodes.contains(devIno)) return; // skip hard links to same inode
                seenInodes.insert(devIno);
            }
            seenPaths.insert(canon);
            bySize[fi.size()] << canon;
            if (++scanned % 250 == 0) emit progressText(pt::tr("Проскановано файлів: %1…", "Scanned %1 files…").arg(scanned));
        };

        for (const QString &r : roots) {
            if (isInterruptionRequested()) { cancelled = true; return; }
            QFileInfo rfi(r);
            if (rfi.isSymLink()) continue;
            if (rfi.isFile()) { considerFile(rfi); continue; }
            QDirIterator it(r, QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                if (isInterruptionRequested()) { cancelled = true; return; }
                it.next();
                considerFile(it.fileInfo());
            }
        }
        for (auto it = bySize.cbegin(); it != bySize.cend(); ++it) {
            if (isInterruptionRequested()) { cancelled = true; return; }
            if (it.value().size() < 2) continue;
            QHash<QString, QStringList> byHash;
            for (const QString &p : it.value()) {
                if (isInterruptionRequested()) { cancelled = true; return; }
                const QString h = hashFileInterruptible(p, QCryptographicHash::Sha256, this);
                if (!h.isEmpty()) byHash[h] << p;
            }
            for (auto hit = byHash.cbegin(); hit != byHash.cend(); ++hit) {
                if (hit.value().size() >= 2) groups.append({it.key(), hit.key(), hit.value()});
            }
        }
        std::sort(groups.begin(), groups.end(), [](const DupGroup &a, const DupGroup &b) {
            return a.fileSize * (a.paths.size() - 1) > b.fileSize * (b.paths.size() - 1);
        });
    }
};

class FileHubWindow : public QWidget {
    Q_OBJECT
    QStringList targets_;
    QTcpServer server_;
    QString shareToken_;
    QString sharedFilePath_;
    bool oneTimeConsumed_ = false;
    int downloads_ = 0;
    DupScanner *scanner_ = nullptr;
    HashWorker *hashWorker_ = nullptr;
    QString hashedPath_;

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
        for (const QString &p : targets_) if (QFileInfo(p).isFile()) return p;
        return targets_.isEmpty() ? QString() : targets_.first();
    }

    void setTargets(const QStringList &paths) {
        targets_.clear();
        for (const QString &p : paths) if (QFileInfo::exists(p)) targets_ << QFileInfo(p).absoluteFilePath();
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
            auto *it = new QListWidgetItem(ip.icon(fi), QString("%1  (%2)  —  %3").arg(fi.fileName(), pt::formatBytes(fi.size()), fi.absolutePath()));
            it->setData(Qt::UserRole, p);
            sendList_->addItem(it);
        }

        hashedPath_.clear();
        if (tabs_->currentIndex() == 0) computeChecksumsAsync();
    }

    void computeChecksumsAsync() {
        const QString p = primaryFile();
        if (p == hashedPath_ && !p.isEmpty()) return;
        QFileInfo fi(p);
        if (!fi.isFile()) {
            infoMeta_->setText(pt::tr("Оберіть файл для обчислення контрольних сум.", "Pick a file to compute MD5 / SHA-1 / SHA-256 / SHA-512 checksums."));
            for (auto *ed : {md5Ed_, sha1Ed_, sha256Ed_, sha512Ed_}) ed->clear();
            checkVerify();
            return;
        }
        QMimeDatabase mdb;
        const QString mime = mdb.mimeTypeForFile(fi).name();
        infoMeta_->setText(QString("<b>%1</b>  ·  %2  ·  %3  ·  %4")
                               .arg(fi.fileName().toHtmlEscaped(), pt::formatBytes(fi.size()), mime,
                                    fi.lastModified().toString("yyyy-MM-dd HH:mm")));
        for (auto *ed : {md5Ed_, sha1Ed_, sha256Ed_, sha512Ed_}) ed->setText(pt::tr("Обчислення…", "Computing…"));

        if (hashWorker_) {
            hashWorker_->disconnect(this);
            hashWorker_->requestInterruption();
            connect(hashWorker_, &QThread::finished, hashWorker_, &QObject::deleteLater);
            hashWorker_ = nullptr;
        }
        hashedPath_ = p;
        auto *hw = new HashWorker;
        hw->path = p;
        hashWorker_ = hw;
        connect(hw, &QThread::finished, this, [this, hw] {
            if (hashWorker_ == hw && hw->result.path == primaryFile()) {
                md5Ed_->setText(hw->result.md5);
                sha1Ed_->setText(hw->result.sha1);
                sha256Ed_->setText(hw->result.sha256);
                sha512Ed_->setText(hw->result.sha512);
                checkVerify();
                hashWorker_ = nullptr;
            }
            hw->deleteLater();
        });
        hw->start();
    }

    void checkVerify() {
        const QString want = verifyEd_->text().trimmed().toLower();
        if (want.isEmpty()) { verifyBadge_->hide(); return; }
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
        shareToggleBtn_->setText(pt::tr("Запустити сервер", "Start LAN Server"));
        shareUrlEd_->clear();
        qrLbl_->setPixmap(QPixmap());
        qrLbl_->setText(pt::tr("Сервер зупинено", "Server stopped"));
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
        sharedFilePath_ = p;
        oneTimeConsumed_ = false;
        shareToken_ = QUuid::createUuid().toString(QUuid::Id128).left(14);
        downloads_ = 0;
        dlCountLbl_->setText(pt::tr("Завантажень: 0", "Downloads: 0"));
        const QString host = ifaceBox_->currentData().toString();
        if (!server_.listen(QHostAddress(host), quint16(portSpin_->value()))) {
            sharedFilePath_.clear();
            statusLbl_->setText(server_.errorString());
            return;
        }
        const QString url = QString("http://%1:%2/%3/%4")
            .arg(host, QString::number(server_.serverPort()), shareToken_,
                 QString::fromUtf8(QUrl::toPercentEncoding(QFileInfo(p).fileName())));
        shareUrlEd_->setText(url);
        shareToggleBtn_->setText(pt::tr("Зупинити сервер", "Stop Server"));

        QProcess qr;
        qr.start("qrencode", {"-t", "PNG", "-s", "7", "-m", "2", "-o", "-", url});
        if (qr.waitForFinished(3000) && qr.exitStatus() == QProcess::NormalExit && qr.exitCode() == 0) {
            QPixmap px;
            if (px.loadFromData(qr.readAllStandardOutput(), "PNG"))
                qrLbl_->setPixmap(px.scaled(220, 220, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        } else {
            qrLbl_->setPixmap(QPixmap());
            qrLbl_->setText(pt::tr("qrencode не знайдено\nСкопіюйте URL праворуч", "qrencode not installed\nCopy the URL on the right"));
        }
        shareLog_->appendPlainText(QString("[%1] Serving %2 at %3").arg(QTime::currentTime().toString("HH:mm:ss"), QFileInfo(p).fileName(), url));
    }

    void startDupScan() {
        if (scanner_) { scanner_->requestInterruption(); return; }
        QStringList roots = targets_;
        if (roots.isEmpty()) {
            const QString d = QFileDialog::getExistingDirectory(this, pt::tr("Вибрати теку для пошуку дублікатів", "Select Folder to Scan"));
            if (d.isEmpty()) return;
            roots << d;
            setTargets(roots);
        }
        dupTree_->clear();
        dupSummary_->setText(pt::tr("Сканування…", "Scanning…"));
        dupScanBtn_->setText(pt::tr("Зупинити", "Stop"));
        trashBtn_->setEnabled(false);

        scanner_ = new DupScanner;
        scanner_->roots = roots;
        connect(scanner_, &DupScanner::progressText, this, [this](const QString &t) { dupSummary_->setText(t); });
        // Always finalize on QThread::finished (handles Stop / cancellation cleanly with zero deadlocks or UAF)
        connect(scanner_, &QThread::finished, this, [this] {
            if (!scanner_) return;
            const auto groups = scanner_->groups;
            const bool cancelled = scanner_->cancelled;
            scanner_->deleteLater();
            scanner_ = nullptr;
            dupScanBtn_->setText(pt::tr("Сканувати дублікати", "Scan Duplicates"));
            trashBtn_->setEnabled(true);

            if (cancelled) {
                dupSummary_->setText(pt::tr("Сканування зупинено.", "Scan stopped."));
                return;
            }
            dupTree_->clear();
            qint64 reclaimable = 0;
            for (const auto &g : groups) {
                reclaimable += g.fileSize * (g.paths.size() - 1);
                auto *top = new QTreeWidgetItem(dupTree_, {
                    QString("%1 (%2 copies)").arg(QFileInfo(g.paths.first()).fileName(), QString::number(g.paths.size())),
                    pt::formatBytes(g.fileSize),
                    pt::formatBytes(g.fileSize * (g.paths.size() - 1)) + " wasted",
                    g.sha256.left(12) + "…"
                });
                top->setExpanded(true);
                for (int i = 0; i < g.paths.size(); ++i) {
                    QFileInfo fi(g.paths[i]);
                    auto *ch = new QTreeWidgetItem(top, {
                        fi.absoluteFilePath(), pt::formatBytes(fi.size()),
                        fi.lastModified().toString("yyyy-MM-dd HH:mm"), ""
                    });
                    ch->setCheckState(0, i == 0 ? Qt::Unchecked : Qt::Checked);
                    ch->setData(0, Qt::UserRole, g.paths[i]);
                }
            }
            dupSummary_->setText(groups.isEmpty()
                ? pt::tr("Дублікатів не знайдено!", "No duplicates found!")
                : pt::tr("Груп дублікатів: %1 · Можна звільнити: %2", "Duplicate groups: %1 · Reclaimable: %2")
                      .arg(QString::number(groups.size()), pt::formatBytes(reclaimable)));
        });
        scanner_->start();
    }

    static bool moveToTrashWithFallback(const QString &path) {
        if (QFile::moveToTrash(path)) return true;
        return QProcess::execute("kioclient", {"move", path, "trash:/"}) == 0 && !QFileInfo::exists(path);
    }

public:
    FileHubWindow(const QStringList &initialPaths, int initialTab) {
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
        root->addWidget(pt::makeHeader(
            "folder",
            pt::tr("Універсальний центр файлів", "Universal File Utility Hub"),
            pt::tr("Контрольні суми й перевірка хешів · локальний HTTP-обмін із QR · пошук дублікатів із кошиком · швидке надсилання",
                   "Checksums & hash verifier · LAN HTTP file sharing with QR · duplicate finder with Trash · Telegram & quick actions"),
            {pickFileBtn, pickDirBtn}));

        auto *barCard = pt::makeCard(nullptr, true);
        auto *bl = new QHBoxLayout(barCard);
        bl->setContentsMargins(12, 8, 12, 8);
        targetSummary_ = new QLabel;
        targetSummary_->setWordWrap(true);
        bl->addWidget(targetSummary_, 1);
        root->addWidget(barCard);

        tabs_ = new QTabWidget;

        // Tab 0: Checksums & Verifier
        auto *t0 = new QWidget;
        auto *l0 = new QVBoxLayout(t0);
        l0->setContentsMargins(16, 14, 16, 14);
        l0->setSpacing(10);
        infoMeta_ = new QLabel;
        l0->addWidget(infoMeta_);
        auto *hGrid = new QGridLayout;
        hGrid->setSpacing(8);
        auto addHashRow = [&](int r, const QString &lbl, QLineEdit *&ed) {
            hGrid->addWidget(new QLabel(lbl), r, 0);
            ed = new QLineEdit; ed->setReadOnly(true);
            auto *cp = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати", "Copy"));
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
        oneTimeCb_ = new QCheckBox(pt::tr("Одноразове завантаження (зупинити після 1-го)", "One-time download (stop after first fetch)"));
        sForm->addRow(pt::tr("Мережа:", "Interface:"), ifaceBox_);
        sForm->addRow(pt::tr("Порт:", "Port:"), portSpin_);
        sForm->addRow(oneTimeCb_);
        sRight->addLayout(sForm);

        auto *uRow = new QHBoxLayout;
        shareUrlEd_ = new QLineEdit; shareUrlEd_->setReadOnly(true);
        auto *cpUrl = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати URL", "Copy URL"));
        connect(cpUrl, &QPushButton::clicked, this, [this] {
            if (!shareUrlEd_->text().isEmpty()) QApplication::clipboard()->setText(shareUrlEd_->text());
        });
        shareToggleBtn_ = new QPushButton(QIcon::fromTheme("network-wireless"), pt::tr("Запустити сервер", "Start LAN Server"));
        shareToggleBtn_->setProperty("ptPrimary", true);
        connect(shareToggleBtn_, &QPushButton::clicked, this, &FileHubWindow::toggleShareServer);
        uRow->addWidget(shareUrlEd_, 1); uRow->addWidget(cpUrl); uRow->addWidget(shareToggleBtn_);
        sRight->addLayout(uRow);

        shareLog_ = new QPlainTextEdit; shareLog_->setReadOnly(true);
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
        dTop->addWidget(dupScanBtn_); dTop->addWidget(trashBtn_); dTop->addWidget(dupSummary_, 1);
        l2->addLayout(dTop);

        dupTree_ = new QTreeWidget;
        dupTree_->setHeaderLabels({pt::tr("Файл / Група", "File / Group"), pt::tr("Розмір", "Size"),
                                   pt::tr("Змінено / Втрати", "Modified / Wasted"), "SHA-256"});
        dupTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        l2->addWidget(dupTree_, 1);
        connect(dupScanBtn_, &QPushButton::clicked, this, &FileHubWindow::startDupScan);
        connect(trashBtn_, &QPushButton::clicked, this, [this] {
            if (scanner_) return;
            QStringList toTrash;
            bool allCheckedInGroup = false;
            for (int i = 0; i < dupTree_->topLevelItemCount(); ++i) {
                auto *top = dupTree_->topLevelItem(i);
                int checkedHere = 0;
                for (int j = 0; j < top->childCount(); ++j) {
                    auto *ch = top->child(j);
                    if (ch->checkState(0) == Qt::Checked) {
                        toTrash << ch->data(0, Qt::UserRole).toString();
                        ++checkedHere;
                    }
                }
                if (top->childCount() > 0 && checkedHere == top->childCount()) allCheckedInGroup = true;
            }
            if (toTrash.isEmpty()) return;
            if (allCheckedInGroup) {
                if (QMessageBox::warning(
                        this, pt::tr("Позначено всі копії!", "All Copies Checked!"),
                        pt::tr("У деяких групах позначено ВСІ копії файлу. Ви впевнені, що хочете перемістити %1 файлів у кошик?",
                               "Some groups have ALL copies checked. Are you sure you want to move %1 file(s) to Trash?").arg(toTrash.size()),
                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
            } else if (QMessageBox::question(
                           this, pt::tr("У кошик", "Move to Trash"),
                           pt::tr("Перемістити %1 дублікатів у кошик?", "Move %1 checked duplicate(s) to Trash?").arg(toTrash.size())) != QMessageBox::Yes) {
                return;
            }
            int moved = 0, failed = 0;
            for (const QString &p : toTrash) {
                if (moveToTrashWithFallback(p)) ++moved;
                else ++failed;
            }
            statusLbl_->setText(failed == 0
                ? pt::tr("Переміщено в кошик: %1", "Moved %1 file(s) to Trash.").arg(moved)
                : pt::tr("Переміщено: %1 · Помилок: %2", "Moved: %1 · Failed: %2").arg(moved).arg(failed));
            startDupScan();
        });
        tabs_->addTab(t2, QIcon::fromTheme("edit-find"), pt::tr("Дублікати", "Duplicates"));

        // Tab 3: Quick Send & Handoff
        auto *t3 = new QWidget;
        auto *l3 = new QVBoxLayout(t3);
        l3->setContentsMargins(14, 12, 14, 12);
        l3->setSpacing(10);
        sendList_ = new QListWidget;
        l3->addWidget(sendList_, 1);
        auto *sBtns = new QHBoxLayout;
        auto *tgBtn = new QPushButton(QIcon::fromTheme("telegram"), pt::tr("Надіслати в Telegram", "Send via Telegram"));
        tgBtn->setProperty("ptPrimary", true);
        auto *prBtn = new QPushButton(QIcon::fromTheme("edit-rename"), "PowerRename");
        auto *lkBtn = new QPushButton(QIcon::fromTheme("object-locked"), "Locksmith");
        auto *shBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("На полицю (Shelf)", "Send to Shelf"));
        sBtns->addWidget(tgBtn); sBtns->addWidget(prBtn); sBtns->addWidget(lkBtn); sBtns->addWidget(shBtn); sBtns->addStretch();
        l3->addLayout(sBtns);
        connect(tgBtn, &QPushButton::clicked, this, [this] {
            if (targets_.isEmpty()) return;
            QByteArray data;
            QList<QUrl> urls;
            for (const QString &p : targets_) {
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
        connect(prBtn, &QPushButton::clicked, this, [this] {
            if (!targets_.isEmpty()) QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-rename", targets_);
        });
        connect(lkBtn, &QPushButton::clicked, this, [this] {
            if (!targets_.isEmpty()) QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-locksmith", {targets_.first()});
        });
        connect(shBtn, &QPushButton::clicked, this, [this] {
            if (!targets_.isEmpty()) QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-shelf", targets_);
        });
        tabs_->addTab(t3, QIcon::fromTheme("telegram"), pt::tr("Швидке надсилання", "Quick Send"));

        tabs_->setCurrentIndex(qBound(0, initialTab, tabs_->count() - 1));
        connect(tabs_, &QTabWidget::currentChanged, this, [this](int idx) {
            if (idx == 0) computeChecksumsAsync();
        });
        root->addWidget(tabs_, 1);

        statusLbl_ = new QLabel(pt::tr("Готово · перетягуйте файли або теки в це вікно.", "Ready · drop files or folders anywhere."));
        statusLbl_->setProperty("ptMuted", true);
        root->addWidget(statusLbl_);

        // Streaming HTTP server with full header buffering, RFC 6266 filenames, HEAD support, and idle timeout
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            while (auto *sock = server_.nextPendingConnection()) {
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
                    if (!tokenOk || (oneTimeCb_->isChecked() && oneTimeConsumed_)) {
                        sock->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 9\r\n\r\nNot Found");
                        sock->disconnectFromHost();
                        return;
                    }
                    auto *file = new QFile(p, sock);
                    if (!file->open(QIODevice::ReadOnly)) {
                        sock->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 9\r\n\r\nNot Found");
                        sock->disconnectFromHost();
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
                        "Content-Length: " + QByteArray::number(file->size()) + "\r\n"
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
                    }

                    ++downloads_;
                    dlCountLbl_->setText(pt::tr("Завантажень: %1", "Downloads: %1").arg(downloads_));
                    shareLog_->appendPlainText(QString("[%1] 200 OK → %2").arg(QTime::currentTime().toString("HH:mm:ss"), sock->peerAddress().toString()));

                    auto pump = [sock, file, idle] {
                        idle->start(30000);
                        char buf[65536];
                        while (sock->bytesToWrite() < 512 * 1024 && !file->atEnd()) {
                            const qint64 n = file->read(buf, sizeof(buf));
                            if (n <= 0) break;
                            sock->write(buf, n);
                        }
                        if (file->atEnd()) {
                            sock->disconnectFromHost();
                        }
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
        if (initialTab == 1 && !primaryFile().isEmpty()) QTimer::singleShot(100, this, &FileHubWindow::toggleShareServer);
        if (initialTab == 2 && !targets_.isEmpty()) QTimer::singleShot(100, this, &FileHubWindow::startDupScan);
    }

    ~FileHubWindow() override {
        stopShareServer();
        if (scanner_) {
            scanner_->disconnect(this);
            scanner_->requestInterruption();
            scanner_->wait(5000);
            delete scanner_;
            scanner_ = nullptr;
        }
        if (hashWorker_) {
            hashWorker_->disconnect(this);
            hashWorker_->requestInterruption();
            hashWorker_->wait(5000);
            delete hashWorker_;
            hashWorker_ = nullptr;
        }
    }

protected:
    void closeEvent(QCloseEvent *e) override {
        if (scanner_) { scanner_->requestInterruption(); scanner_->wait(5000); }
        if (hashWorker_) { hashWorker_->requestInterruption(); hashWorker_->wait(5000); }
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
    bool endOpts = false;
    QStringList paths;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (!endOpts && a == "--") { endOpts = true; continue; }
        if (!endOpts && a == "--sha256") tab = 0;
        else if (!endOpts && a == "--share") tab = 1;
        else if (!endOpts && a == "--duplicates") tab = 2;
        else if (!endOpts && a == "--telegram") tab = 3;
        else if (endOpts || !a.startsWith("--")) paths << a;
    }

    FileHubWindow w(paths, tab);
    w.show();
    return app.exec();
}

#include "main.moc"
