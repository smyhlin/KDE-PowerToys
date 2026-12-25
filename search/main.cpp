#include <QtWidgets>
#include <QtDBus>
#include <QtSql>
#include <QRegularExpression>
#include <KZip>
#include <algorithm>
#include "../ui_kit.h"

struct RunnerAction { QString id, text, iconName; };
struct RunnerMatch { QString id, text, iconName; int categoryRelevance; double relevance; QVariantMap properties; };

Q_DECLARE_METATYPE(RunnerAction)
Q_DECLARE_METATYPE(QList<RunnerAction>)
Q_DECLARE_METATYPE(RunnerMatch)
Q_DECLARE_METATYPE(QList<RunnerMatch>)

QDBusArgument &operator<<(QDBusArgument &arg, const RunnerAction &a) {
    arg.beginStructure(); arg << a.id << a.text << a.iconName; arg.endStructure(); return arg;
}
const QDBusArgument &operator>>(const QDBusArgument &arg, RunnerAction &a) {
    arg.beginStructure(); arg >> a.id >> a.text >> a.iconName; arg.endStructure(); return arg;
}
QDBusArgument &operator<<(QDBusArgument &arg, const RunnerMatch &m) {
    arg.beginStructure(); arg << m.id << m.text << m.iconName << m.categoryRelevance << m.relevance << m.properties; arg.endStructure(); return arg;
}
const QDBusArgument &operator>>(const QDBusArgument &arg, RunnerMatch &m) {
    arg.beginStructure(); arg >> m.id >> m.text >> m.iconName >> m.categoryRelevance >> m.relevance >> m.properties; arg.endStructure(); return arg;
}

namespace {

QString dbPath() {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/kde-powertoys/search";
    QDir().mkpath(dir);
    return dir + "/index.sqlite";
}

QSqlDatabase openDb(const QString &connName = QStringLiteral("ptsearch")) {
    auto db = QSqlDatabase::contains(connName) ? QSqlDatabase::database(connName)
                                               : QSqlDatabase::addDatabase("QSQLITE", connName);
    if (!db.isOpen()) {
        db.setDatabaseName(dbPath());
        if (db.open()) {
            QSqlQuery q(db);
            q.exec("PRAGMA journal_mode=WAL");
            q.exec("PRAGMA busy_timeout=5000");
            q.exec("CREATE TABLE IF NOT EXISTS folders (path TEXT PRIMARY KEY)");
            q.exec("CREATE TABLE IF NOT EXISTS files (path TEXT PRIMARY KEY, mtime INTEGER, size INTEGER)");
            q.exec("CREATE VIRTUAL TABLE IF NOT EXISTS docs USING fts5(path UNINDEXED, title, body)");
        }
    }
    return db;
}

QString stripHtml(QString html) {
    static const QRegularExpression scriptRe("<(script|style)[^>]*>.*?</\\1>",
                                             QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression tagRe("<[^>]+>");
    html.replace(scriptRe, " ");
    html.replace(tagRe, " ");
    return html.simplified();
}

QString extractText(const QString &path) {
    QFileInfo fi(path);
    if (!fi.isFile() || fi.size() > 32 * 1024 * 1024) return {};
    const auto ext = fi.suffix().toLower();
    if (ext == "epub") {
        KZip zip(path);
        if (!zip.open(QIODevice::ReadOnly)) return {};
        const auto *root = zip.directory();
        if (!root) return {};
        QStringList parts;
        constexpr qint64 kMaxUncompressed = 16 * 1024 * 1024;
        qint64 total = 0;
        bool limitHit = false;
        std::function<void(const KArchiveDirectory *)> walk = [&](const KArchiveDirectory *dir) {
            if (!dir || limitHit) return;
            for (const auto &name : dir->entries()) {
                if (limitHit) return;
                const auto *e = dir->entry(name);
                if (!e) continue;
                if (e->isDirectory()) {
                    walk(static_cast<const KArchiveDirectory *>(e));
                } else if (e->isFile()) {
                    const auto l = name.toLower();
                    if (l.endsWith(".xhtml") || l.endsWith(".html") || l.endsWith(".htm")) {
                        const auto *af = static_cast<const KArchiveFile *>(e);
                        const qint64 sz = af->size();
                        if (sz < 0 || sz > kMaxUncompressed - total) {
                            limitHit = true;
                            return;
                        }
                        const auto data = af->data();
                        total += data.size();
                        if (total > kMaxUncompressed) {
                            limitHit = true;
                            return;
                        }
                        parts << stripHtml(QString::fromUtf8(data));
                    }
                }
            }
        };
        walk(root);
        return parts.join('\n');
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray raw = f.read(2 * 1024 * 1024);
    if (raw.contains('\0')) return {};
    const QString text = QString::fromUtf8(raw);
    return (ext == "html" || ext == "htm" || ext == "xhtml" || ext == "fb2" || ext == "xml") ? stripHtml(text) : text;
}

bool isSupportedExt(const QString &ext) {
    static const QSet<QString> ok{"epub", "txt", "md", "rst", "csv", "log", "json", "xml", "fb2", "tex", "html", "htm", "xhtml"};
    return ok.contains(ext.toLower());
}

struct Hit { QString path, title, snippet; };

QList<Hit> queryDb(const QString &term) {
    QList<Hit> out;
    const QString cleaned = term.trimmed();
    if (cleaned.size() < 2) return out;
    QStringList tokens;
    for (const auto &w : cleaned.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts)) {
        QString esc = w;
        esc.remove('"');
        esc = esc.trimmed();
        const bool hasAlnum = std::any_of(esc.cbegin(), esc.cend(), [](QChar c) { return c.isLetterOrNumber(); });
        if (hasAlnum) tokens << ("\"" + esc + "\"*");
    }
    if (tokens.isEmpty()) return out;
    auto db = openDb();
    if (!db.isOpen()) return out;
    QSqlQuery q(db);
    q.prepare("SELECT path, title, snippet(docs, 2, '[', ']', '…', 18) FROM docs WHERE docs MATCH ? ORDER BY rank LIMIT 25");
    q.addBindValue(tokens.join(" AND "));
    if (q.exec()) {
        while (q.next()) out << Hit{q.value(0).toString(), q.value(1).toString(), q.value(2).toString()};
    }
    return out;
}

int reindexAll(QSqlDatabase &db, std::function<bool()> shouldStop = {}) {
    if (!db.isOpen()) return -1;
    QStringList folders;
    {
        QSqlQuery q(db);
        if (!q.exec("SELECT path FROM folders")) return -1;
        while (q.next()) folders << q.value(0).toString();
    }
    if (!db.transaction()) return -1;
    QSet<QString> seen;
    int indexed = 0;
    for (const auto &root : folders) {
        if (shouldStop && shouldStop()) { db.rollback(); return -1; }
        QDirIterator it(root, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            if (shouldStop && shouldStop()) { db.rollback(); return -1; }
            it.next();
            const QFileInfo fi = it.fileInfo();
            if (!isSupportedExt(fi.suffix())) continue;
            const QString p = fi.absoluteFilePath();
            seen.insert(p);
            const qint64 mtime = fi.lastModified().toSecsSinceEpoch();
            QSqlQuery chk(db);
            chk.prepare("SELECT mtime, size FROM files WHERE path=?");
            chk.addBindValue(p);
            if (chk.exec() && chk.next() && chk.value(0).toLongLong() == mtime && chk.value(1).toLongLong() == fi.size())
                continue;
            const QString body = extractText(p);
            QSqlQuery del(db);
            del.prepare("DELETE FROM docs WHERE rowid IN (SELECT rowid FROM docs WHERE path=?)");
            del.addBindValue(p);
            del.exec();
            QSqlQuery ins(db);
            ins.prepare("INSERT INTO docs(path, title, body) VALUES(?, ?, ?)");
            ins.addBindValue(p); ins.addBindValue(fi.fileName()); ins.addBindValue(body);
            if (!ins.exec()) continue;
            QSqlQuery up(db);
            up.prepare("INSERT OR REPLACE INTO files(path, mtime, size) VALUES(?, ?, ?)");
            up.addBindValue(p); up.addBindValue(mtime); up.addBindValue(fi.size());
            up.exec();
            ++indexed;
        }
    }
    QSqlQuery all(db);
    if (all.exec("SELECT path FROM files")) {
        QStringList stale;
        while (all.next()) {
            const QString p = all.value(0).toString();
            if (!seen.contains(p)) stale << p;
        }
        for (const auto &s : stale) {
            QSqlQuery d1(db);
            d1.prepare("DELETE FROM docs WHERE rowid IN (SELECT rowid FROM docs WHERE path=?)");
            d1.addBindValue(s); d1.exec();
            QSqlQuery d2(db);
            d2.prepare("DELETE FROM files WHERE path=?");
            d2.addBindValue(s); d2.exec();
        }
    }
    if (!db.commit()) {
        db.rollback();
        return -1;
    }
    return indexed;
}

class ReindexWorker : public QThread {
    Q_OBJECT
protected:
    void run() override {
        const QString connName = QStringLiteral("ptsearch-worker-%1").arg(quintptr(QThread::currentThreadId()));
        int count = -1;
        {
            auto db = openDb(connName);
            count = reindexAll(db, [this] { return isInterruptionRequested(); });
            db.close();
        }
        QSqlDatabase::removeDatabase(connName);
        emit done(count);
    }
signals:
    void done(int indexedCount);
};

class Runner : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.krunner1")
public slots:
    Q_SCRIPTABLE QList<RunnerAction> Actions() {
        return {{"folder", pt::tr("Відкрити теку", "Open Folder"), "folder-open"}};
    }
    Q_SCRIPTABLE QList<RunnerMatch> Match(const QString &query) {
        QList<RunnerMatch> out;
        double rel = 0.95;
        for (const auto &h : queryDb(query)) {
            QVariantMap props;
            props["subtext"] = h.snippet.isEmpty() ? h.path : (h.snippet + " · " + QFileInfo(h.path).path());
            props["category"] = "PowerToys";
            out << RunnerMatch{h.path, h.title, h.path.endsWith(".epub", Qt::CaseInsensitive) ? "application-epub+zip" : "text-x-generic", 100, rel, props};
            rel = qMax(0.2, rel - 0.04);
        }
        return out;
    }
    Q_SCRIPTABLE void Run(const QString &matchId, const QString &actionId) {
        const QString target = (actionId == "folder") ? QFileInfo(matchId).absolutePath() : matchId;
        QProcess::startDetached("kde-open", {target});
        qunsetenv("XDG_ACTIVATION_TOKEN");
    }
    Q_SCRIPTABLE void SetActivationToken(const QString &token) {
        if (!token.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
    }
    Q_SCRIPTABLE void Teardown() {}
};

class SearchWindow : public QWidget {
    Q_OBJECT
    QSqlDatabase db_;
    QLineEdit *queryEdit_ = nullptr;
    QListWidget *folderList_ = nullptr;
    QListWidget *resultList_ = nullptr;
    QLabel *status_ = nullptr;
    QPushButton *addDir_ = nullptr, *remDir_ = nullptr, *reindexBtn_ = nullptr;
    QPointer<ReindexWorker> worker_;

    void loadFolders() {
        folderList_->clear();
        QSqlQuery q(db_);
        if (q.exec("SELECT path FROM folders ORDER BY path")) {
            while (q.next()) folderList_->addItem(q.value(0).toString());
        }
    }

    void doSearch() {
        resultList_->clear();
        for (const auto &h : queryDb(queryEdit_->text())) {
            auto *item = new QListWidgetItem(
                QIcon::fromTheme(h.path.endsWith(".epub", Qt::CaseInsensitive) ? "application-epub+zip" : "text-x-generic"),
                h.title + "\n" + h.snippet);
            item->setData(Qt::UserRole, h.path);
            item->setToolTip(h.path);
            resultList_->addItem(item);
        }
    }

    void startReindexAsync() {
        if (worker_) return;
        addDir_->setEnabled(false);
        remDir_->setEnabled(false);
        reindexBtn_->setEnabled(false);
        status_->setText(pt::tr("Індексація файлів у фоні…", "Indexing files in background…"));

        auto *w = new ReindexWorker;
        worker_ = w;
        connect(w, &ReindexWorker::done, this, [this](int count) {
            addDir_->setEnabled(true);
            remDir_->setEnabled(true);
            reindexBtn_->setEnabled(true);
            if (count < 0) {
                status_->setText(pt::tr("Не вдалося оновити індекс.", "Failed to refresh index."));
            } else {
                status_->setText(pt::tr("Оновлено індекс (нових/змінених файлів: %1).", "Index refreshed (%1 updated).").arg(count));
            }
            doSearch();
        });
        connect(w, &QThread::finished, w, &QObject::deleteLater);
        w->start();
    }

public:
    SearchWindow() : db_(openDb()) {
        setProperty("ptRoot", true);
        setWindowTitle(pt::tr("Пошук за вмістом і KRunner · KDE PowerToys", "Content Search & KRunner · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("edit-find"));
        resize(780, 540);

        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(16, 14, 16, 14);
        lay->setSpacing(10);

        auto *bar = new QHBoxLayout;
        queryEdit_ = new QLineEdit;
        queryEdit_->setPlaceholderText(pt::tr("Шукати в EPUB, Markdown, HTML, FB2, тексті…", "Search inside EPUB, Markdown, HTML, FB2, text…"));
        queryEdit_->setClearButtonEnabled(true);
        addDir_ = new QPushButton(QIcon::fromTheme("folder-new"), pt::tr("Додати теку…", "Add Folder…"));
        remDir_ = new QPushButton(QIcon::fromTheme("list-remove"), pt::tr("Прибрати теку", "Remove Folder"));
        reindexBtn_ = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Оновити індекс", "Refresh Index"));
        reindexBtn_->setProperty("ptPrimary", true);
        bar->addWidget(queryEdit_, 1);
        bar->addWidget(addDir_);
        bar->addWidget(remDir_);
        bar->addWidget(reindexBtn_);
        lay->addLayout(bar);

        auto *split = new QSplitter;
        folderList_ = new QListWidget;
        resultList_ = new QListWidget;
        split->addWidget(folderList_);
        split->addWidget(resultList_);
        split->setStretchFactor(0, 1);
        split->setStretchFactor(1, 3);
        lay->addWidget(split, 1);

        status_ = new QLabel(pt::tr("Додайте теки й оновіть індекс — результати автоматично з’являться в KRunner (Alt+Space).",
                                    "Add folders and refresh the index — matches appear automatically in KRunner (Alt+Space)."));
        status_->setProperty("ptMuted", true);
        lay->addWidget(status_);

        connect(addDir_, &QPushButton::clicked, this, [this] {
            const auto d = QFileDialog::getExistingDirectory(this, pt::tr("Виберіть теку для індексації", "Choose Folder to Index"));
            if (d.isEmpty()) return;
            QSqlQuery q(db_);
            q.prepare("INSERT OR IGNORE INTO folders(path) VALUES(?)");
            q.addBindValue(d);
            q.exec();
            loadFolders();
            startReindexAsync();
        });
        connect(remDir_, &QPushButton::clicked, this, [this] {
            auto *it = folderList_->currentItem();
            if (!it) return;
            QSqlQuery q(db_);
            q.prepare("DELETE FROM folders WHERE path=?");
            q.addBindValue(it->text());
            q.exec();
            loadFolders();
            startReindexAsync();
        });
        connect(reindexBtn_, &QPushButton::clicked, this, &SearchWindow::startReindexAsync);
        connect(queryEdit_, &QLineEdit::textChanged, this, &SearchWindow::doSearch);
        connect(resultList_, &QListWidget::itemDoubleClicked, this, [](QListWidgetItem *it) {
            if (it) QDesktopServices::openUrl(QUrl::fromLocalFile(it->data(Qt::UserRole).toString()));
        });

        loadFolders();
    }

    ~SearchWindow() override {
        if (worker_) {
            worker_->requestInterruption();
            worker_->wait(5000);
        }
    }
};

} // namespace

int main(int argc, char **argv) {
    qDBusRegisterMetaType<RunnerAction>();
    qDBusRegisterMetaType<QList<RunnerAction>>();
    qDBusRegisterMetaType<RunnerMatch>();
    qDBusRegisterMetaType<QList<RunnerMatch>>();

    QStringList raw;
    for (int i = 1; i < argc; ++i) raw << QString::fromLocal8Bit(argv[i]);
    if (raw.contains("--runner")) {
        QCoreApplication app(argc, argv);
        app.setApplicationName("pt-search");
        openDb();
        Runner runner;
        auto bus = QDBusConnection::sessionBus();
        if (!bus.registerService("org.kde.runners.ptsearch") ||
            !bus.registerObject("/runner", "org.kde.krunner1", &runner, QDBusConnection::ExportScriptableSlots)) {
            return 1;
        }
        return app.exec();
    }

    QApplication app(argc, argv);
    app.setApplicationName("pt-search");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    SearchWindow win;
    win.show();
    return app.exec();
}

#include "main.moc"
