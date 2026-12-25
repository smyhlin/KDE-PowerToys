#include <QtWidgets>
#include <QtNetwork>
#include <QCryptographicHash>
#include "../theme_i18n.h"

namespace {

QString sha256File(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) return {};
    return QString::fromLatin1(h.result().toHex());
}

class ShareDialog : public QDialog {
    QTcpServer server;
    QString filePath, token;
    QLabel *urlLabel = new QLabel;
    QLabel *qrLabel = new QLabel;
    QComboBox *ifaceBox = new QComboBox;

    void refreshUrl() {
        const QString host = ifaceBox->currentData().toString();
        const QString url = QString("http://%1:%2/%3/%4")
            .arg(host).arg(server.serverPort()).arg(token, QString::fromUtf8(QUrl::toPercentEncoding(QFileInfo(filePath).fileName())));
        urlLabel->setText(url);
        QProcess qr;
        qr.start("qrencode", {"-t", "PNG", "-s", "6", "-o", "-", url});
        if (qr.waitForFinished(3000) && qr.exitCode() == 0) {
            QPixmap pix;
            if (pix.loadFromData(qr.readAllStandardOutput(), "PNG"))
                qrLabel->setPixmap(pix.scaled(220, 220, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
    }

public:
    explicit ShareDialog(const QString &path, QWidget *parent = nullptr) : QDialog(parent), filePath(path) {
        setWindowTitle(pt::tr("Поширити через локальний HTTP + QR", "Share via Local HTTP + QR"));
        token = QUuid::createUuid().toString(QUuid::Id128).left(16);
        auto *lay = new QVBoxLayout(this);
        lay->addWidget(new QLabel(QFileInfo(path).fileName()));

        ifaceBox->addItem("127.0.0.1 (localhost)", "127.0.0.1");
        for (const auto &iface : QNetworkInterface::allInterfaces()) {
            if (!(iface.flags() & QNetworkInterface::IsUp) || (iface.flags() & QNetworkInterface::IsLoopBack)) continue;
            for (const auto &e : iface.addressEntries()) {
                if (e.ip().protocol() == QAbstractSocket::IPv4Protocol)
                    ifaceBox->addItem(iface.humanReadableName() + " (" + e.ip().toString() + ")", e.ip().toString());
            }
        }
        lay->addWidget(ifaceBox);
        urlLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        lay->addWidget(urlLabel);
        qrLabel->setAlignment(Qt::AlignCenter);
        qrLabel->setMinimumSize(230, 230);
        lay->addWidget(qrLabel);

        auto *btns = new QHBoxLayout;
        auto *copy = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати посилання", "Copy URL"));
        auto *stop = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Зупинити сервер", "Stop Server"));
        btns->addWidget(copy);
        btns->addWidget(stop);
        lay->addLayout(btns);

        connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(urlLabel->text()); });
        connect(stop, &QPushButton::clicked, this, &QDialog::accept);

        auto startServer = [this] {
            server.close();
            const QHostAddress addr(ifaceBox->currentData().toString());
            if (!server.listen(addr, 0)) {
                urlLabel->setText(server.errorString());
                return;
            }
            refreshUrl();
        };
        connect(ifaceBox, &QComboBox::currentIndexChanged, this, startServer);
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (auto *sock = server.nextPendingConnection()) {
                connect(sock, &QTcpSocket::readyRead, sock, [this, sock] {
                    const auto req = sock->readAll();
                    const auto firstLine = req.split('\n').value(0);
                    const auto parts = firstLine.split(' ');
                    const bool okPath = parts.size() >= 2 && parts[0] == "GET" && parts[1].startsWith("/" + token.toUtf8() + "/");
                    QFile f(filePath);
                    if (!okPath || !f.open(QIODevice::ReadOnly)) {
                        sock->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 9\r\n\r\nNot Found");
                        sock->disconnectFromHost();
                        return;
                    }
                    const QByteArray hdr =
                        "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                        "Content-Disposition: attachment; filename=\"" +
                        QFileInfo(filePath).fileName().replace('"', '_').toUtf8() + "\"\r\n"
                        "Content-Length: " + QByteArray::number(f.size()) + "\r\nConnection: close\r\n\r\n";
                    sock->write(hdr);
                    char buf[65536];
                    while (!f.atEnd()) {
                        const qint64 n = f.read(buf, sizeof(buf));
                        if (n > 0) sock->write(buf, n);
                    }
                    sock->disconnectFromHost();
                });
                connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });
        if (ifaceBox->count() > 1) ifaceBox->setCurrentIndex(1);
        startServer();
    }
};

class DupWorker : public QThread {
    Q_OBJECT
public:
    QStringList roots;
signals:
    void finishedReport(const QString &text);
    void progress(const QString &msg);
protected:
    void run() override {
        QHash<qint64, QStringList> bySize;
        for (const auto &r : roots) {
            QFileInfo info(r);
            if (info.isFile()) bySize[info.size()] << info.absoluteFilePath();
            else if (info.isDir()) {
                QDirIterator it(r, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
                while (it.hasNext() && !isInterruptionRequested()) {
                    it.next();
                    bySize[it.fileInfo().size()] << it.filePath();
                }
            }
        }
        QHash<QString, QStringList> byHash;
        for (auto it = bySize.begin(); it != bySize.end(); ++it) {
            if (it.value().size() < 2) continue;
            for (const auto &p : it.value()) {
                if (isInterruptionRequested()) return;
                const auto h = sha256File(p);
                if (!h.isEmpty()) byHash[h] << p;
            }
        }
        QStringList out;
        int groups = 0;
        for (auto it = byHash.begin(); it != byHash.end(); ++it) {
            if (it.value().size() < 2) continue;
            ++groups;
            out << QString("[%1] (%2)").arg(it.key().left(12)).arg(it.value().size());
            for (const auto &p : it.value()) out << "  " + p;
        }
        emit finishedReport(groups ? out.join('\n') : pt::tr("Дублікатів не знайдено.", "No duplicates found."));
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyTheme(app);
    QStringList args = app.arguments().mid(1);
    QString action;
    if (!args.isEmpty() && args.first().startsWith("--")) action = args.takeFirst().mid(2);

    QStringList targets;
    for (const auto &a : args) targets << QFileInfo(a).absoluteFilePath();

    QWidget win;
    win.setWindowTitle(pt::tr("Дії з файлами · KDE PowerToys", "File Actions · KDE PowerToys"));
    win.resize(640, 440);
    auto *lay = new QVBoxLayout(&win);
    lay->setContentsMargins(16, 14, 16, 14);
    lay->setSpacing(10);

    auto *pickRow = new QHBoxLayout;
    auto *pickFiles = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Вибрати файли…", "Choose Files…"));
    auto *pickDir = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Вибрати теку…", "Choose Folder…"));
    pickRow->addWidget(pickFiles);
    pickRow->addWidget(pickDir);
    pickRow->addStretch();
    lay->addLayout(pickRow);

    auto *grid = new QGridLayout;
    auto *tgBtn = new QPushButton(QIcon::fromTheme("telegram"), pt::tr("Надіслати в Telegram…", "Send via Telegram…"));
    auto *shaBtn = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Скопіювати SHA-256", "Copy SHA-256"));
    auto *qrBtn = new QPushButton(QIcon::fromTheme("network-wireless"), pt::tr("Поширити HTTP + QR…", "Share HTTP + QR…"));
    auto *dupBtn = new QPushButton(QIcon::fromTheme("edit-find"), pt::tr("Знайти дублікати", "Find Duplicates"));
    grid->addWidget(tgBtn, 0, 0); grid->addWidget(shaBtn, 0, 1);
    grid->addWidget(qrBtn, 1, 0); grid->addWidget(dupBtn, 1, 1);
    lay->addLayout(grid);

    auto *out = new QPlainTextEdit;
    out->setReadOnly(true);
    lay->addWidget(out, 1);

    auto syncList = [&] { out->setPlainText(targets.join('\n')); };
    QObject::connect(pickFiles, &QPushButton::clicked, &win, [&] {
        const auto f = QFileDialog::getOpenFileNames(&win, pt::tr("Файли", "Files"));
        if (!f.isEmpty()) { targets = f; syncList(); }
    });
    QObject::connect(pickDir, &QPushButton::clicked, &win, [&] {
        const auto d = QFileDialog::getExistingDirectory(&win, pt::tr("Тека", "Folder"));
        if (!d.isEmpty()) { targets = {d}; syncList(); }
    });

    auto doSha = [&] {
        QStringList lines;
        for (const auto &p : targets) {
            if (!QFileInfo(p).isFile()) continue;
            const auto h = sha256File(p);
            if (!h.isEmpty()) lines << (h + "  " + QFileInfo(p).fileName());
        }
        if (lines.isEmpty()) { out->setPlainText(pt::tr("Оберіть файли.", "Select files first.")); return; }
        const QString text = lines.size() == 1 ? lines.first().section(' ', 0, 0) : lines.join('\n');
        QApplication::clipboard()->setText(text);
        out->setPlainText(pt::tr("Скопійовано в буфер:\n", "Copied to clipboard:\n") + lines.join('\n'));
    };
    auto doTg = [&] {
        QStringList realFiles;
        for (const auto &p : targets) if (QFileInfo(p).isFile()) realFiles << p;
        if (realFiles.isEmpty()) { out->setPlainText(pt::tr("Оберіть файли.", "Select files first.")); return; }
        if (QMessageBox::question(&win, "Telegram",
                pt::tr("Відкрити Telegram із вибраними файлами (%1)?", "Open Telegram with %1 selected file(s)?").arg(realFiles.size())) != QMessageBox::Yes)
            return;
        QProcess::startDetached("telegram-desktop", QStringList{"-sendpath"} + realFiles);
        out->setPlainText(pt::tr("Передано в Telegram (підтвердіть чат у програмі).", "Handed off to Telegram."));
    };
    auto doQr = [&] {
        QString file;
        for (const auto &p : targets) if (QFileInfo(p).isFile()) { file = p; break; }
        if (file.isEmpty()) { out->setPlainText(pt::tr("Оберіть файл для поширення.", "Select a file to share.")); return; }
        ShareDialog dlg(file, &win);
        dlg.exec();
    };
    auto doDup = [&] {
        if (targets.isEmpty()) { out->setPlainText(pt::tr("Оберіть теку або файли.", "Select a folder or files.")); return; }
        out->setPlainText(pt::tr("Пошук дублікатів…", "Scanning for duplicates…"));
        auto *w = new DupWorker;
        w->roots = targets;
        QObject::connect(w, &DupWorker::finishedReport, out, &QPlainTextEdit::setPlainText);
        QObject::connect(w, &QThread::finished, w, &QObject::deleteLater);
        w->start();
    };

    QObject::connect(shaBtn, &QPushButton::clicked, &win, doSha);
    QObject::connect(tgBtn, &QPushButton::clicked, &win, doTg);
    QObject::connect(qrBtn, &QPushButton::clicked, &win, doQr);
    QObject::connect(dupBtn, &QPushButton::clicked, &win, doDup);

    syncList();
    win.show();
    if (action == "sha256") QTimer::singleShot(0, &win, doSha);
    else if (action == "telegram") QTimer::singleShot(0, &win, doTg);
    else if (action == "share") QTimer::singleShot(0, &win, doQr);
    else if (action == "duplicates") QTimer::singleShot(0, &win, doDup);
    return app.exec();
}

#include "main.moc"
