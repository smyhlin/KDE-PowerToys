#include <QtWidgets>
#include <QtNetwork>
#include <QCryptographicHash>
#include <QMimeDatabase>
#include <QDateTime>
#include "../ui_kit.h"

namespace {

QString hashFile(const QString &path, QCryptographicHash::Algorithm alg) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(alg);
    if (!h.addData(&f)) return {};
    return QString::fromLatin1(h.result().toHex());
}

struct DupGroup {
    qint64 fileSize = 0;
    QString sha256;
    QStringList paths;
};

class DupScanner : public QThread {
    Q_OBJECT
public:
    QStringList roots;
signals:
    void progressText(const QString &txt);
    void finishedGroups(const QList<DupGroup> &groups);
protected:
    void run() override {
        QHash<qint64, QStringList> bySize;
        int scanned = 0;
        for (const QString &r : roots) {
            if (isInterruptionRequested()) return;
            QFileInfo rfi(r);
            if (rfi.isFile()) { bySize[rfi.size()] << rfi.absoluteFilePath(); ++scanned; continue; }
            QDirIterator it(r, QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                if (isInterruptionRequested()) return;
                it.next();
                const QFileInfo fi = it.fileInfo();
                if (fi.size() > 0) bySize[fi.size()] << fi.absoluteFilePath();
                if (++scanned % 250 == 0) emit progressText(pt::tr("Проскановано файлів: %1…", "Scanned %1 files…").arg(scanned));
            }
        }
        QList<DupGroup> groups;
        for (auto it = bySize.cbegin(); it != bySize.cend(); ++it) {
            if (isInterruptionRequested()) return;
            if (it.value().size() < 2) continue;
            QHash<QString, QStringList> byHash;
            for (const QString &p : it.value()) {
                const QString h = hashFile(p, QCryptographicHash::Sha256);
                if (!h.isEmpty()) byHash[h] << p;
            }
            for (auto hit = byHash.cbegin(); hit != byHash.cend(); ++hit) {
                if (hit.value().size() >= 2) groups.append({it.key(), hit.key(), hit.value()});
            }
        }
        std::sort(groups.begin(), groups.end(), [](const DupGroup &a, const DupGroup &b) {
            return a.fileSize * (a.paths.size() - 1) > b.fileSize * (b.paths.size() - 1);
        });
        emit finishedGroups(groups);
    }
};

class FileHubWindow : public QWidget {
    Q_OBJECT
    QStringList targets_;
    QTcpServer server_;
    QString shareToken_;
    int downloads_ = 0;
    DupScanner *scanner_ = nullptr;

    QLabel *targetSummary_ = nullptr, *statusLbl_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    // Tab 0: Checksums
    QLabel *infoMeta_ = nullptr, *verifyBadge_ = nullptr;
    QLineEdit *md5Ed_ = nullptr, *sha1Ed_ = nullptr, *sha256Ed_ = nullptr, *sha512Ed_ = nullptr, *verifyEd_ = nullptr;

    // Tab 1: LAN Share + QR
    QComboBox *ifaceBox_ = nullptr;
    QSpinBox *portSpin_ = nullptr;
    QCheckBox *oneTimeCb_ = nullptr;
    QPushButton *shareToggleBtn_ = nullptr;
    QLineEdit *shareUrlEd_ = nullptr;
    QLabel *qrLbl_ = nullptr, *dlCountLbl_ = nullptr;
    QPlainTextEdit *shareLog_ = nullptr;

    // Tab 2: Duplicates
    QTreeWidget *dupTree_ = nullptr;
    QLabel *dupSummary_ = nullptr;
    QPushButton *dupScanBtn_ = nullptr;

    // Tab 3: Quick Send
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
                                           "<b>%1 items selected</b>  ·  Total: %2").arg(targets_.size()).arg(pt::formatBytes(total)));
        }

        // Refresh Send list
        sendList_->clear();
        QFileIconProvider ip;
        for (const QString &p : targets_) {
            QFileInfo fi(p);
            auto *it = new QListWidgetItem(ip.icon(fi), QString("%1  (%2)  —  %3").arg(fi.fileName(), pt::formatBytes(fi.size()), fi.absolutePath()));
            it->setData(Qt::UserRole, p);
            sendList_->addItem(it);
        }

        computeChecksums();
    }

    void computeChecksums() {
        const QString p = primaryFile();
        QFileInfo fi(p);
        if (!fi.isFile()) {
            infoMeta_->setText(pt::tr("Оберіть файл для обчислення контрольних сум.", "Pick a file to compute MD5 / SHA-1 / SHA-256 / SHA-512 checksums."));
            for (auto *ed : {md5Ed_, sha1Ed_, sha256Ed_, sha512Ed_}) ed->clear();
            return;
        }
        QMimeDatabase mdb;
        const QString mime = mdb.mimeTypeForFile(fi).name();
        infoMeta_->setText(QString("<b>%1</b>  ·  %2  ·  %3  ·  %4")
                               .arg(fi.fileName().toHtmlEscaped(), pt::formatBytes(fi.size()), mime,
                                    fi.lastModified().toString("yyyy-MM-dd HH:mm")));
        md5Ed_->setText(hashFile(p, QCryptographicHash::Md5));
        sha1Ed_->setText(hashFile(p, QCryptographicHash::Sha1));
        sha256Ed_->setText(hashFile(p, QCryptographicHash::Sha256));
        sha512Ed_->setText(hashFile(p, QCryptographicHash::Sha512));
        checkVerify();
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

    void toggleShareServer() {
        if (server_.isListening()) {
            server_.close();
            shareToggleBtn_->setText(pt::tr("Запустити сервер", "Start LAN Server"));
            shareUrlEd_->clear();
            qrLbl_->setText(pt::tr("Сервер зупинено", "Server stopped"));
            return;
        }
        const QString p = primaryFile();
        if (!QFileInfo(p).isFile()) {
            statusLbl_->setText(pt::tr("Оберіть файл для поширення.", "Pick a file to share first."));
            return;
        }
        shareToken_ = QUuid::createUuid().toString(QUuid::Id128).left(14);
        downloads_ = 0;
        dlCountLbl_->setText(pt::tr("Завантажень: 0", "Downloads: 0"));
        const QString host = ifaceBox_->currentData().toString();
        if (!server_.listen(QHostAddress(host), quint16(portSpin_->value()))) {
            statusLbl_->setText(server_.errorString());
            return;
        }
        const QString url = QString("http://%1:%2/%3/%4")
            .arg(host).arg(server_.serverPort()).arg(shareToken_, QString::fromUtf8(QUrl::toPercentEncoding(QFileInfo(p).fileName())));
        shareUrlEd_->setText(url);
        shareToggleBtn_->setText(pt::tr("Зупинити сервер", "Stop Server"));

        QProcess qr;
        qr.start("qrencode", {"-t", "PNG", "-s", "7", "-m", "2", "-o", "-", url});
        if (qr.waitForFinished(3000) && qr.exitCode() == 0) {
            QPixmap px;
            if (px.loadFromData(qr.readAllStandardOutput(), "PNG"))
                qrLbl_->setPixmap(px.scaled(220, 220, Qt::KeepAspectRatio, Qt::SmoothTransformation));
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
        scanner_ = new DupScanner;
        scanner_->roots = roots;
        connect(scanner_, &DupScanner::progressText, this, [this](const QString &t) { dupSummary_->setText(t); });
        connect(scanner_, &DupScanner::finishedGroups, this, [this](const QList<DupGroup> &groups) {
            dupTree_->clear();
            qint64 reclaimable = 0;
            for (const auto &g : groups) {
                reclaimable += g.fileSize * (g.paths.size() - 1);
                auto *top = new QTreeWidgetItem(dupTree_, {
                    QString("%1 (%2 copies)").arg(QFileInfo(g.paths.first()).fileName()).arg(g.paths.size()),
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
                      .arg(groups.size()).arg(pt::formatBytes(reclaimable)));
            dupScanBtn_->setText(pt::tr("Сканувати дублікати", "Scan Duplicates"));
            scanner_->deleteLater();
            scanner_ = nullptr;
        });
        scanner_->start();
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

        // === Tab 0: Checksums & Verifier ===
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

        // === Tab 1: LAN Share & QR ===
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

        // === Tab 2: Duplicate Finder ===
        auto *t2 = new QWidget;
        auto *l2 = new QVBoxLayout(t2);
        l2->setContentsMargins(14, 12, 14, 12);
        l2->setSpacing(8);
        auto *dTop = new QHBoxLayout;
        dupScanBtn_ = new QPushButton(QIcon::fromTheme("edit-find"), pt::tr("Сканувати дублікати", "Scan Duplicates"));
        dupScanBtn_->setProperty("ptPrimary", true);
        auto *trashBtn = new QPushButton(QIcon::fromTheme("user-trash"), pt::tr("Перемістити позначені в кошик", "Move Checked to Trash"));
        trashBtn->setProperty("ptDanger", true);
        dupSummary_ = new QLabel(pt::tr("Оберіть теку і натисніть «Сканувати дублікати».", "Pick a folder and click Scan Duplicates."));
        dupSummary_->setProperty("ptMuted", true);
        dTop->addWidget(dupScanBtn_); dTop->addWidget(trashBtn); dTop->addWidget(dupSummary_, 1);
        l2->addLayout(dTop);

        dupTree_ = new QTreeWidget;
        dupTree_->setHeaderLabels({pt::tr("Файл / Група", "File / Group"), pt::tr("Розмір", "Size"),
                                   pt::tr("Змінено / Втрати", "Modified / Wasted"), "SHA-256"});
        dupTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        l2->addWidget(dupTree_, 1);
        connect(dupScanBtn_, &QPushButton::clicked, this, &FileHubWindow::startDupScan);
        connect(trashBtn, &QPushButton::clicked, this, [this] {
            QStringList toTrash;
            for (int i = 0; i < dupTree_->topLevelItemCount(); ++i) {
                auto *top = dupTree_->topLevelItem(i);
                for (int j = 0; j < top->childCount(); ++j) {
                    auto *ch = top->child(j);
                    if (ch->checkState(0) == Qt::Checked) toTrash << ch->data(0, Qt::UserRole).toString();
                }
            }
            if (toTrash.isEmpty()) return;
            if (QMessageBox::question(this, pt::tr("У кошик", "Move to Trash"),
                                      pt::tr("Перемістити %1 дублікатів у кошик?", "Move %1 checked duplicate(s) to Trash?").arg(toTrash.size())) != QMessageBox::Yes) return;
            int moved = 0;
            for (const QString &p : toTrash) if (QFile::moveToTrash(p)) ++moved;
            statusLbl_->setText(pt::tr("Переміщено в кошик: %1", "Moved %1 file(s) to Trash.").arg(moved));
            startDupScan();
        });
        tabs_->addTab(t2, QIcon::fromTheme("edit-find"), pt::tr("Дублікати", "Duplicates"));

        // === Tab 3: Quick Send & Handoff ===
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
            for (const QString &p : targets_) data += QUrl::fromLocalFile(p).toEncoded() + "\r\n";
            QProcess cp; cp.start("wl-copy", {"--type", "text/uri-list"}); cp.write(data); cp.closeWriteChannel(); cp.waitForFinished(2000);
            QProcess::startDetached("telegram-desktop", {});
            statusLbl_->setText(pt::tr("Файли скопійовано — натисніть Ctrl+V у Telegram.", "Files copied — press Ctrl+V in Telegram."));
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
        root->addWidget(tabs_, 1);

        statusLbl_ = new QLabel(pt::tr("Готово · перетягуйте файли або теки в це вікно.", "Ready · drop files or folders anywhere."));
        statusLbl_->setProperty("ptMuted", true);
        root->addWidget(statusLbl_);

        // HTTP Server handler
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            while (auto *sock = server_.nextPendingConnection()) {
                connect(sock, &QTcpSocket::readyRead, sock, [this, sock] {
                    const auto req = sock->readAll();
                    const auto parts = req.split('\n').value(0).split(' ');
                    const QString p = primaryFile();
                    const bool ok = parts.size() >= 2 && parts[0] == "GET" && parts[1].startsWith("/" + shareToken_.toUtf8() + "/");
                    QFile f(p);
                    if (!ok || !f.open(QIODevice::ReadOnly)) {
                        sock->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 9\r\n\r\nNot Found");
                        sock->disconnectFromHost();
                        return;
                    }
                    const QByteArray hdr = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=\"" +
                        QFileInfo(p).fileName().replace('"', '_').toUtf8() + "\"\r\nContent-Length: " +
                        QByteArray::number(f.size()) + "\r\nConnection: close\r\n\r\n";
                    sock->write(hdr);
                    char buf[65536];
                    while (!f.atEnd()) { const qint64 n = f.read(buf, sizeof(buf)); if (n > 0) sock->write(buf, n); }
                    sock->disconnectFromHost();
                    ++downloads_;
                    dlCountLbl_->setText(pt::tr("Завантажень: %1", "Downloads: %1").arg(downloads_));
                    shareLog_->appendPlainText(QString("[%1] 200 OK → %2").arg(QTime::currentTime().toString("HH:mm:ss"), sock->peerAddress().toString()));
                    if (oneTimeCb_->isChecked()) QTimer::singleShot(400, this, &FileHubWindow::toggleShareServer);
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

protected:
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
    QStringList paths;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == "--sha256") tab = 0;
        else if (a == "--share") tab = 1;
        else if (a == "--duplicates") tab = 2;
        else if (a == "--telegram") tab = 3;
        else if (!a.startsWith("--")) paths << a;
    }

    FileHubWindow w(paths, tab);
    w.show();
    return app.exec();
}

#include "main.moc"
