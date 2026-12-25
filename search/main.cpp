#include <QtWidgets>
#include <QtDBus>
#include <QtSql>
#include <QRegularExpression>
#include <KZip>
#include "../theme_i18n.h"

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

QSqlDatabase openDb() {
    auto db = QSqlDatabase::contains("ptsearch") ? QSqlDatabase::database("ptsearch")
                                                 : QSqlDatabase::addDatabase("QSQLITE", "ptsearch");
    if (!db.isOpen()) {
        db.setDatabaseName(dbPath());
        db.open();
        QSqlQuery q(db);
        q.exec("CREATE TABLE IF NOT EXISTS folders (path TEXT PRIMARY KEY)");
        q.exec("CREATE TABLE IF NOT EXISTS files (path TEXT PRIMARY KEY, mtime INTEGER, size INTEGER)");
        q.exec("CREATE VIRTUAL TABLE IF NOT EXISTS docs USING fts5(path UNINDEXED, title, body)");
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
        QStringList parts;
        qint64 total = 0;
        std::function<void(const KArchiveDirectory *)> walk = [&](const KArchiveDirectory *dir) {
            for (const auto &name : dir->entries()) {
                const auto *e = dir->entry(name);
                if (e->isDirectory()) walk(static_cast<const KArchiveDirectory *>(e));
                else {
                    const auto l = name.toLower();
                    if (l.endsWith(".xhtml") || l.endsWith(".html") || l.endsWith(".htm")) {
                        const auto data = static_cast<const KArchiveFile *>(e)->data();
                        total += data.size();
                        if (total > 16 * 1024 * 1024) return;
                        parts << stripHtml(QString::fromUtf8(data));
                    }
                }
            }
        };
        walk(zip.directory());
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
        esc.replace('"', ' ');
        if (!esc.isEmpty()) tokens << ("\"" + esc + "\"*");
    }
    if (tokens.isEmpty()) return out;
    auto db = openDb();
    QSqlQuery q(db);
    q.prepare("SELECT path, title, snippet(docs, 2, '[', ']', '…', 18) FROM docs WHERE docs MATCH ? ORDER BY rank LIMIT 25");
    q.addBindValue(tokens.join(" AND "));
    if (q.exec()) {
        while (q.next()) out << Hit{q.value(0).toString(), q.value(1).toString(), q.value(2).toString()};
    }
    return out;
}

int reindexAll(QSqlDatabase &db) {
    QStringList folders;
    {
        QSqlQuery q(db);
        q.exec("SELECT path FROM folders");
        while (q.next()) folders << q.value(0).toString();
    }
    db.transaction();
    QSet<QString> seen;
    int indexed = 0;
    for (const auto &root : folders) {
        QDirIterator it(root, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (it.hasNext()) {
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
            QSqlQuery del(db); del.prepare("DELETE FROM docs WHERE path=?"); del.addBindValue(p); del.exec();
            QSqlQuery ins(db); ins.prepare("INSERT INTO docs(path, title, body) VALUES(?, ?, ?)");
            ins.addBindValue(p); ins.addBindValue(fi.fileName()); ins.addBindValue(body); ins.exec();
            QSqlQuery up(db); up.prepare("INSERT OR REPLACE INTO files(path, mtime, size) VALUES(?, ?, ?)");
            up.addBindValue(p); up.addBindValue(mtime); up.addBindValue(fi.size()); up.exec();
            ++indexed;
        }
    }
    QSqlQuery all(db);
    all.exec("SELECT path FROM files");
    QStringList stale;
    while (all.next()) if (!seen.contains(all.value(0).toString())) stale << all.value(0).toString();
    for (const auto &s : stale) {
        QSqlQuery d1(db); d1.prepare("DELETE FROM docs WHERE path=?"); d1.addBindValue(s); d1.exec();
        QSqlQuery d2(db); d2.prepare("DELETE FROM files WHERE path=?"); d2.addBindValue(s); d2.exec();
    }
    db.commit();
    return indexed;
}

class Runner : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.krunner1")
public slots:
    QList<RunnerAction> Actions() {
        return {{"folder", pt::tr("Відкрити теку", "Open Folder"), "folder-open"}};
    }
    QList<RunnerMatch> Match(const QString &query) {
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
    void Run(const QString &matchId, const QString &actionId) {
        const QString target = (actionId == "folder") ? QFileInfo(matchId).absolutePath() : matchId;
        QProcess::startDetached("kde-open", {target});
    }
    void SetActivationToken(const QString &token) {
        if (!token.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
    }
    void Teardown() {}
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
        openDb();
        Runner runner;
        auto bus = QDBusConnection::sessionBus();
        if (!bus.registerService("org.kde.runners.ptsearch") ||
            !bus.registerObject("/runner", "org.kde.krunner1", &runner, QDBusConnection::ExportAllSlots)) {
            return 1;
        }
        return app.exec();
    }

    QApplication app(argc, argv);
    pt::applyTheme(app);
    auto db = openDb();

    QWidget win;
    win.setWindowTitle(pt::tr("Пошук за вмістом і KRunner · KDE PowerToys", "Content Search & KRunner · KDE PowerToys"));
    win.resize(740, 520);
    auto *lay = new QVBoxLayout(&win);
    lay->setContentsMargins(16, 14, 16, 14);
    lay->setSpacing(10);

    auto *bar = new QHBoxLayout;
    auto *queryEdit = new QLineEdit;
    queryEdit->setPlaceholderText(pt::tr("Шукати в EPUB, Markdown, HTML, FB2, тексті…", "Search inside EPUB, Markdown, HTML, FB2, text…"));
    auto *addDir = new QPushButton(QIcon::fromTheme("folder-new"), pt::tr("Додати теку…", "Add Folder…"));
    auto *remDir = new QPushButton(QIcon::fromTheme("list-remove"), pt::tr("Прибрати теку", "Remove Folder"));
    auto *reindexBtn = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Оновити індекс", "Refresh Index"));
    bar->addWidget(queryEdit, 1);
    bar->addWidget(addDir);
    bar->addWidget(remDir);
    bar->addWidget(reindexBtn);
    lay->addLayout(bar);

    auto *split = new QSplitter;
    auto *folderList = new QListWidget;
    auto *resultList = new QListWidget;
    split->addWidget(folderList);
    split->addWidget(resultList);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 3);
    lay->addWidget(split, 1);

    auto *status = new QLabel(pt::tr("Додайте теки й оновіть індекс — результати автоматично з’являться в KRunner (Alt+Space).",
                                     "Add folders and refresh the index — matches appear automatically in KRunner (Alt+Space)."));
    lay->addWidget(status);

    auto loadFolders = [&] {
        folderList->clear();
        QSqlQuery q(db);
        q.exec("SELECT path FROM folders ORDER BY path");
        while (q.next()) folderList->addItem(q.value(0).toString());
    };
    auto doSearch = [&] {
        resultList->clear();
        for (const auto &h : queryDb(queryEdit->text())) {
            auto *item = new QListWidgetItem(QIcon::fromTheme(h.path.endsWith(".epub") ? "application-epub+zip" : "text-x-generic"),
                                             h.title + "\n" + h.snippet);
            item->setData(Qt::UserRole, h.path);
            item->setToolTip(h.path);
            resultList->addItem(item);
        }
    };

    QObject::connect(addDir, &QPushButton::clicked, &win, [&] {
        const auto d = QFileDialog::getExistingDirectory(&win, pt::tr("Виберіть теку для індексації", "Choose Folder to Index"));
        if (d.isEmpty()) return;
        QSqlQuery q(db); q.prepare("INSERT OR IGNORE INTO folders(path) VALUES(?)"); q.addBindValue(d); q.exec();
        loadFolders();
        const int n = reindexAll(db);
        status->setText(pt::tr("Проіндексовано файлів: %1", "Indexed files: %1").arg(n));
        doSearch();
    });
    QObject::connect(remDir, &QPushButton::clicked, &win, [&] {
        auto *it = folderList->currentItem();
        if (!it) return;
        QSqlQuery q(db); q.prepare("DELETE FROM folders WHERE path=?"); q.addBindValue(it->text()); q.exec();
        loadFolders();
        reindexAll(db);
        doSearch();
    });
    QObject::connect(reindexBtn, &QPushButton::clicked, &win, [&] {
        const int n = reindexAll(db);
        status->setText(pt::tr("Оновлено індекс (нових/змінених файлів: %1).", "Index refreshed (%1 updated).").arg(n));
        doSearch();
    });
    QObject::connect(queryEdit, &QLineEdit::textChanged, &win, doSearch);
    QObject::connect(resultList, &QListWidget::itemDoubleClicked, &win, [](QListWidgetItem *it) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(it->data(Qt::UserRole).toString()));
    });

    loadFolders();
    win.show();
    return app.exec();
}

#include "main.moc"
