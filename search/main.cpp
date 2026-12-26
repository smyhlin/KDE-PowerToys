#include <QtWidgets>
#include <QtDBus>
#include <QtSql>
#include <QRegularExpression>
#include <KZip>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <utility>
#include <QScopeGuard>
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

QSqlDatabase openDb(const QString &connName = QStringLiteral("ptsearch"), QString *error = nullptr) {
    auto db = QSqlDatabase::contains(connName) ? QSqlDatabase::database(connName, false)
                                               : QSqlDatabase::addDatabase("QSQLITE", connName);
    if (db.isOpen()) return db;
    db.setDatabaseName(dbPath());
    if (!db.open()) {
        if (error) *error = db.lastError().text();
        return db;
    }
    QSqlQuery q(db);
    if (!q.exec("PRAGMA busy_timeout=5000") ||
        !q.exec("PRAGMA journal_mode=WAL") ||
        !q.exec("CREATE TABLE IF NOT EXISTS folders (path TEXT PRIMARY KEY)") ||
        !q.exec("CREATE TABLE IF NOT EXISTS files (path TEXT PRIMARY KEY, mtime INTEGER, size INTEGER)") ||
        !q.exec("CREATE VIRTUAL TABLE IF NOT EXISTS docs USING fts5(path UNINDEXED, title, body)")) {
        if (error) *error = q.lastError().text();
        q.finish();
        db.close();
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

// An empty document is valid; a failed or partial extraction must not replace it.
std::optional<QString> extractText(const QString &path, qint64 size) {
    const auto ext = QFileInfo(path).suffix().toLower();
    if (ext == "epub") {
        if (size > 32 * 1024 * 1024) return std::nullopt;
        KZip zip(path);
        if (!zip.open(QIODevice::ReadOnly) || !zip.directory()) return std::nullopt;
        QStringList parts;
        qint64 remaining = 16 * 1024 * 1024;
        QList<const KArchiveDirectory *> pending{zip.directory()};
        while (!pending.isEmpty()) {
            const auto *dir = pending.takeLast();
            for (const auto &name : dir->entries()) {
                if (QThread::currentThread()->isInterruptionRequested()) return std::nullopt;
                const auto *e = dir->entry(name);
                if (!e) return std::nullopt;
                if (e->isDirectory()) {
                    pending.append(static_cast<const KArchiveDirectory *>(e));
                    continue;
                }
                const auto suffix = QFileInfo(name).suffix().toLower();
                if (suffix != "xhtml" && suffix != "html" && suffix != "htm") continue;
                if (!e->isFile()) return std::nullopt;
                const auto *file = static_cast<const KArchiveFile *>(e);
                const auto bytes = file->size();
                if (bytes <= 0 || bytes > remaining) return std::nullopt;
                std::unique_ptr<QIODevice> stream(file->createDevice());
                if (!stream || !stream->isReadable()) return std::nullopt;
                const auto data = stream->read(bytes + 1);
                if (data.size() != bytes || !stream->atEnd() || data.contains('\0')) return std::nullopt;
                remaining -= bytes;
                parts << stripHtml(QString::fromUtf8(data));
            }
        }
        if (parts.isEmpty()) return std::nullopt;
        return parts.join('\n');
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    const auto wanted = qMin<qint64>(size, 2 * 1024 * 1024);
    const QByteArray raw = f.read(wanted);
    if (f.error() != QFileDevice::NoError || raw.size() != wanted || raw.contains('\0')) return std::nullopt;
    const QString text = QString::fromUtf8(raw);
    return (ext == "html" || ext == "htm" || ext == "xhtml" || ext == "fb2" || ext == "xml") ? stripHtml(text) : text;
}

bool isSupportedExt(const QString &ext) {
    static const QSet<QString> ok{"epub", "txt", "md", "rst", "csv", "log", "json", "xml", "fb2", "tex", "html", "htm", "xhtml"};
    return ok.contains(ext.toLower());
}

struct Hit { QString path, title, snippet; };

QList<Hit> queryDb(const QString &term, QString *error = nullptr, const QString &connection = QStringLiteral("ptsearch")) {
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
    auto db = openDb(connection, error);
    if (!db.isOpen()) return out;
    QSqlQuery q(db);
    if (q.prepare("SELECT path, title, substr(snippet(docs, 2, '[', ']', '…', 18), 1, 360) "
                  "FROM docs WHERE docs MATCH ? ORDER BY rank LIMIT 25")) {
        q.addBindValue(tokens.join(" AND "));
        if (q.exec()) {
            while (q.next()) out << Hit{q.value(0).toString(), q.value(1).toString(), q.value(2).toString().simplified()};
        }
    }
    if (q.lastError().isValid()) {
        if (error) *error = q.lastError().text();
        else qWarning() << q.lastError();
        return {};
    }
    return out;
}

struct ScanResult {
    int count = -1;
    QString error;
};

// Forget a folder and its matches together, even when another root is offline.
// Keep documents covered by a remaining root, using literal path boundaries
// (including for directory names containing SQL wildcard characters).
ScanResult removeFolder(QSqlDatabase &db, const QString &path) {
    if (!db.transaction()) return {-1, db.lastError().text()};
    auto rollback = qScopeGuard([&db] { db.rollback(); });
    QSqlQuery q(db);
    if (!q.prepare("DELETE FROM folders WHERE path=?")) return {-1, q.lastError().text()};
    q.addBindValue(path);
    if (!q.exec() || !q.exec(
            "DELETE FROM files WHERE NOT EXISTS (SELECT 1 FROM folders "
            "WHERE instr(files.path, rtrim(folders.path, '/') || '/') = 1 "
            "AND instr(substr(files.path, length(rtrim(folders.path, '/')) + 1), '/.') = 0)"))
        return {-1, q.lastError().text()};
    if (QThread::currentThread()->isInterruptionRequested()) return {};
    if (!q.exec("DELETE FROM docs WHERE path NOT IN (SELECT path FROM files)"))
        return {-1, q.lastError().text()};
    if (QThread::currentThread()->isInterruptionRequested()) return {};
    if (!db.commit()) return {-1, db.lastError().text()};
    rollback.dismiss();
    return {0, {}};
}

ScanResult reindexAll(QSqlDatabase &db) {
    namespace fs = std::filesystem;
    const auto stopped = [] { return QThread::currentThread()->isInterruptionRequested(); };
    if (!db.transaction()) return {-1, db.lastError().text()};
    auto rollback = qScopeGuard([&db] { db.rollback(); });
    QSqlQuery folders(db), check(db), removeDoc(db), insertDoc(db), updateFile(db), removeFile(db);
    if (!folders.exec("SELECT path FROM folders")) return {-1, folders.lastError().text()};
    QStringList roots;
    while (folders.next()) roots << folders.value(0).toString();
    if (folders.lastError().isValid()) return {-1, folders.lastError().text()};
    folders.finish();

    if (!check.prepare("SELECT mtime, size FROM files WHERE path=?")) return {-1, check.lastError().text()};
    if (!removeDoc.prepare("DELETE FROM docs WHERE path=?")) return {-1, removeDoc.lastError().text()};
    if (!insertDoc.prepare("INSERT INTO docs(path, title, body) VALUES(?, ?, ?)")) return {-1, insertDoc.lastError().text()};
    if (!updateFile.prepare("INSERT OR REPLACE INTO files(path, mtime, size) VALUES(?, ?, ?)"))
        return {-1, updateFile.lastError().text()};
    if (!removeFile.prepare("DELETE FROM files WHERE path=?")) return {-1, removeFile.lastError().text()};

    QSet<QString> seen;
    int indexed = 0;
    for (const auto &root : std::as_const(roots)) {
        if (stopped()) return {};
        // QDirIterator cannot distinguish unreadable subtrees from empty ones.
        std::error_code ec;
        const auto base = QFileInfo(root).filesystemAbsoluteFilePath();
        fs::recursive_directory_iterator it(base, ec), end;
        if (ec) return {-1, root + ": " + QString::fromStdString(ec.message())};
        for (; it != end; it.increment(ec)) {
            if (stopped()) return {};
            const auto &entry = *it;
            const auto name = entry.path().filename();
            if (name.native().front() == '.') {
                it.disable_recursion_pending();
                continue;
            }
            const auto type = entry.symlink_status(ec);
            if (ec || !fs::exists(type)) return {-1, QFileInfo(entry.path()).filePath()};
            if (!fs::is_regular_file(type)) continue;
            const QFileInfo info(entry.path());
            if (!isSupportedExt(info.suffix())) continue;
            const QString path = info.filePath();
            if (seen.contains(path)) continue;
            seen.insert(path);

            const auto modified = entry.last_write_time(ec);
            if (ec) return {-1, path};
            const qint64 mtime = std::chrono::duration_cast<std::chrono::nanoseconds>(modified.time_since_epoch()).count();
            const auto fileSize = entry.file_size(ec);
            const qint64 size = static_cast<qint64>(fileSize);
            if (ec) return {-1, path};
            check.bindValue(0, path);
            if (!check.exec()) return {-1, check.lastError().text()};
            const bool known = check.next();
            const bool unchanged = known && check.value(0).toLongLong() == mtime && check.value(1).toLongLong() == size;
            if (check.lastError().isValid()) return {-1, check.lastError().text()};
            check.finish();
            if (unchanged) continue;

            const auto body = extractText(path, size);
            if (!body || stopped() || fs::last_write_time(entry.path(), ec) != modified || ec ||
                fs::file_size(entry.path(), ec) != fileSize || ec) return {-1, path};
            // FTS5 path is UNINDEXED: don't scan the entire table for a new file.
            if (known) {
                removeDoc.bindValue(0, path);
                if (!removeDoc.exec()) return {-1, removeDoc.lastError().text()};
            }
            insertDoc.bindValue(0, path);
            insertDoc.bindValue(1, info.fileName());
            insertDoc.bindValue(2, *body);
            if (!insertDoc.exec()) return {-1, insertDoc.lastError().text()};
            updateFile.bindValue(0, path);
            updateFile.bindValue(1, mtime);
            updateFile.bindValue(2, size);
            if (!updateFile.exec()) return {-1, updateFile.lastError().text()};
            ++indexed;
        }
        if (ec) return {-1, root + ": " + QString::fromStdString(ec.message())};
        if (!fs::is_directory(base, ec)) return {-1, root};
    }

    QSqlQuery all(db);
    if (!all.exec("SELECT path FROM files")) return {-1, all.lastError().text()};
    QStringList stale;
    while (all.next()) {
        if (stopped()) return {};
        const auto path = all.value(0).toString();
        if (!seen.contains(path)) stale << path;
    }
    if (all.lastError().isValid()) return {-1, all.lastError().text()};
    all.finish();
    for (const auto &path : std::as_const(stale)) {
        if (stopped()) return {};
        removeFile.bindValue(0, path);
        if (!removeFile.exec()) return {-1, removeFile.lastError().text()};
    }
    if (!stale.isEmpty() && !all.exec("DELETE FROM docs WHERE path NOT IN (SELECT path FROM files)"))
        return {-1, all.lastError().text()};
    if (stopped()) return {};
    if (!db.commit()) return {-1, db.lastError().text()};
    rollback.dismiss();
    return {indexed, {}};
}

class ReindexWorker : public QThread {
public:
    using QThread::QThread;
    ScanResult result;
    QString removePath;
protected:
    void run() override {
        const QString connName = QStringLiteral("ptsearch-worker-%1").arg(quintptr(QThread::currentThreadId()));
        {
            auto db = openDb(connName, &result.error);
            if (db.isOpen()) result = removePath.isEmpty() ? reindexAll(db) : removeFolder(db, removePath);
            db.close();
        }
        QSqlDatabase::removeDatabase(connName);
    }
};

class Runner : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.krunner1")
    bool enabled() const {
        return QSettings("KDEPowerToys", "kde-powertoys").value("search/enabled", true).toBool();
    }
public slots:
    Q_SCRIPTABLE QList<RunnerAction> Actions() {
        return {{"folder", pt::tr("Відкрити теку", "Open Folder"), "folder-open"}};
    }
    Q_SCRIPTABLE QList<RunnerMatch> Match(const QString &query) {
        QList<RunnerMatch> out;
        if (!enabled()) return out;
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
        const auto clearToken = qScopeGuard([] { qunsetenv("XDG_ACTIVATION_TOKEN"); });
        if (!enabled() || (!actionId.isEmpty() && actionId != "folder") || !QDir::isAbsolutePath(matchId)) return;
        // A result may have been removed from the index since Match().
        QSqlQuery q(openDb());
        if (!q.prepare("SELECT 1 FROM files WHERE path=?")) return;
        q.addBindValue(matchId);
        if (!q.exec() || !q.next()) return;
        const QString target = actionId == "folder" ? QFileInfo(matchId).absolutePath() : matchId;
        if (!QProcess::startDetached("kde-open", {QUrl::fromLocalFile(target).toString(QUrl::FullyEncoded)}))
            qWarning() << pt::tr("Не вдалося запустити kde-open.", "Cannot start kde-open.");
    }
    Q_SCRIPTABLE void SetActivationToken(const QString &token) {
        if (!token.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
    }
    Q_SCRIPTABLE void Teardown() { qunsetenv("XDG_ACTIVATION_TOKEN"); }
};

class SearchWindow : public QWidget {
    Q_OBJECT
    QSqlDatabase db_;
    QLineEdit *queryEdit_ = nullptr;
    QListWidget *folderList_ = nullptr;
    QListWidget *resultList_ = nullptr;
    QSplitter *split_ = nullptr;
    QLabel *status_ = nullptr, *matches_ = nullptr;
    QPushButton *addDir_ = nullptr, *remDir_ = nullptr, *reindexBtn_ = nullptr;
    QPointer<ReindexWorker> worker_;
    bool closing_ = false, stopping_ = false, moveToResults_ = false;
    QTimer queryDelay_;
    QThread queryThread_;
    std::atomic<quint64> queryVersion_{0};

    void showError(const QString &detail) {
        status_->setText(pt::tr("Не вдалося оновити індекс. Попередній індекс збережено. Перевірте доступ і формат файлів: %1",
                                "Index update failed. Previous index kept. Check file access and format: %1").arg(detail));
    }

    void loadFolders() {
        folderList_->clear();
        QSqlQuery q(db_);
        if (!q.exec("SELECT path FROM folders ORDER BY path")) {
            showError(q.lastError().text());
            return;
        }
        while (q.next()) {
            const auto path = q.value(0).toString();
            auto *item = new QListWidgetItem(QIcon::fromTheme("folder"), path, folderList_);
            item->setToolTip("<qt>" + path.toHtmlEscaped() + "</qt>");
        }
        if (q.lastError().isValid()) showError(q.lastError().text());
        reindexBtn_->setEnabled(folderList_->count() > 0);
    }

    void scheduleSearch() {
        ++queryVersion_;
        queryDelay_.stop();
        moveToResults_ = false;
        resultList_->clear();
        const auto term = queryEdit_->text().trimmed();
        if (term.size() < 2) {
            matches_->setText(term.isEmpty() ? pt::tr("Результати", "Results")
                                            : pt::tr("Введіть принаймні 2 символи", "Enter at least 2 characters"));
            return;
        }
        matches_->setText(pt::tr("Пошук…", "Searching…"));
        queryDelay_.start();
    }

    void displayMatches(const QList<Hit> &hits, const QString &error) {
        if (!error.isEmpty()) {
            matches_->setText(pt::tr("Помилка пошуку: %1", "Search failed: %1").arg(error));
            return;
        }
        matches_->setText(hits.isEmpty() ? pt::tr("Збігів немає", "No matches")
            : hits.size() == 25 ? pt::tr("Перші 25 збігів", "Top 25 matches")
                                : pt::tr("Збігів: %1", "Matches: %1").arg(hits.size()));
        for (const auto &h : hits) {
            const auto folder = QFileInfo(h.path).absolutePath();
            auto *item = new QListWidgetItem(
                QIcon::fromTheme(h.path.endsWith(".epub", Qt::CaseInsensitive) ? "application-epub+zip" : "text-x-generic"),
                h.title + " · " + folder + (h.snippet.isEmpty() ? QString() : "\n" + h.snippet), resultList_);
            item->setData(Qt::UserRole, h.path);
            item->setToolTip("<qt>" + h.path.toHtmlEscaped() + "<br>" + h.snippet.toHtmlEscaped() + "</qt>");
        }
        if (hits.isEmpty()) return;
        if (moveToResults_ && queryEdit_->hasFocus()) resultList_->setFocus();
        if (resultList_->hasFocus()) resultList_->setCurrentRow(0);
    }

    void openResult(QListWidgetItem *item, bool folder) {
        if (!item) return;
        const QFileInfo info(item->data(Qt::UserRole).toString());
        const auto path = folder ? info.absolutePath() : info.filePath();
        if (!QFileInfo::exists(path) || !QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
            status_->setText(pt::tr("Не вдалося відкрити %1. Перевірте доступ або оновіть індекс.",
                                    "Could not open %1. Check access or refresh the index.").arg(path));
    }

    void startReindexAsync(const QString &removePath = {}) {
        if (worker_) return;
        addDir_->setEnabled(false);
        remDir_->setEnabled(false);
        stopping_ = false;
        reindexBtn_->setIcon(QIcon::fromTheme("process-stop"));
        reindexBtn_->setText(pt::tr("Скасувати", "Cancel"));
        reindexBtn_->setEnabled(true);
        status_->setText(removePath.isEmpty()
            ? pt::tr("Індексація файлів у фоні…", "Indexing files in background…")
            : pt::tr("Вилучення теки з індексу…", "Removing folder from the index…"));

        auto *w = new ReindexWorker(this);
        w->removePath = removePath;
        worker_ = w;
        connect(w, &QThread::finished, this, [this, w] {
            worker_.clear();
            w->deleteLater();
            if (closing_) {
                close();
                return;
            }
            const int count = w->result.count;
            addDir_->setEnabled(true);
            reindexBtn_->setIcon(QIcon::fromTheme("view-refresh"));
            reindexBtn_->setText(pt::tr("Оновити індекс", "Refresh Index"));
            if (count < 0 && stopping_) {
                status_->setText(pt::tr("Скасовано. Попередній індекс збережено.", "Cancelled. Previous index kept."));
            } else if (count < 0) {
                showError(w->result.error);
            } else if (!w->removePath.isEmpty()) {
                status_->setText(pt::tr("Теку вилучено з індексу. Файли не змінено.",
                                        "Folder removed from the index. Files were not changed."));
                loadFolders();
            } else {
                status_->setText(pt::tr("Оновлено індекс (нових/змінених файлів: %1).", "Index refreshed (%1 updated).").arg(count));
            }
            remDir_->setEnabled(folderList_->currentItem() != nullptr);
            reindexBtn_->setEnabled(folderList_->count() > 0);
            if (count >= 0) scheduleSearch();
        });
        w->start();
    }

    void cancelIndexing() {
        stopping_ = true;
        reindexBtn_->setEnabled(false);
        worker_->requestInterruption();
        status_->setText(pt::tr("Зупинка індексації…", "Stopping indexing…"));
    }

    void closeEvent(QCloseEvent *event) override {
        if (!worker_) return QWidget::closeEvent(event);
        closing_ = true;
        cancelIndexing();
        event->ignore();
    }

    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        split_->setOrientation(width() < fontMetrics().averageCharWidth() * 72 ? Qt::Vertical : Qt::Horizontal);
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

        queryEdit_ = new QLineEdit;
        queryEdit_->setAccessibleName(pt::tr("Пошук за вмістом", "Content Search"));
        queryEdit_->setPlaceholderText(pt::tr("Шукати в EPUB, Markdown, HTML, FB2, тексті…", "Search inside EPUB, Markdown, HTML, FB2, text…"));
        queryEdit_->setClearButtonEnabled(true);
        lay->addWidget(queryEdit_);
        auto *bar = new QHBoxLayout;
        addDir_ = new QPushButton(QIcon::fromTheme("folder-new"), pt::tr("Додати теку…", "Add Folder…"));
        remDir_ = new QPushButton(QIcon::fromTheme("list-remove"), pt::tr("Прибрати", "Remove"));
        remDir_->setToolTip(pt::tr("Прибрати вибрану теку з індексу, не видаляючи файлів",
                                   "Remove the selected folder from the index without deleting files"));
        remDir_->setAccessibleDescription(remDir_->toolTip());
        remDir_->setEnabled(false);
        reindexBtn_ = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Оновити індекс", "Refresh Index"));
        reindexBtn_->setEnabled(false);
        bar->addWidget(addDir_);
        bar->addWidget(remDir_);
        bar->addStretch();
        bar->addWidget(reindexBtn_);
        lay->addLayout(bar);

        split_ = new QSplitter;
        split_->setChildrenCollapsible(false);
        folderList_ = new QListWidget;
        folderList_->setTextElideMode(Qt::ElideMiddle);
        resultList_ = new QListWidget;
        const auto addPane = [this](QListWidget *list, QLabel *caption) {
            auto *pane = new QWidget;
            auto *column = new QVBoxLayout(pane);
            column->setContentsMargins(0, 0, 0, 0);
            caption->setProperty("ptSection", true);
            caption->setWordWrap(true);
            caption->setTextFormat(Qt::PlainText);
            list->setAccessibleName(caption->text());
            column->addWidget(caption);
            column->addWidget(list, 1);
            split_->addWidget(pane);
        };
        addPane(folderList_, new QLabel(pt::tr("Теки для пошуку", "Search folders")));
        matches_ = new QLabel(pt::tr("Результати", "Results"));
        addPane(resultList_, matches_);
        split_->setStretchFactor(0, 1);
        split_->setStretchFactor(1, 3);
        lay->addWidget(split_, 1);

        status_ = new QLabel(pt::tr("Додані теки індексуються автоматично. У KRunner (Alt+Space) введіть принаймні 3 символи.",
                                    "Adding a folder indexes it automatically. In KRunner (Alt+Space), type at least 3 characters."));
        status_->setProperty("ptMuted", true);
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        lay->addWidget(status_);

        connect(addDir_, &QPushButton::clicked, this, [this] {
            const auto d = QFileDialog::getExistingDirectory(this, pt::tr("Виберіть теку для індексації", "Choose Folder to Index"));
            if (d.isEmpty()) return;
            QSqlQuery q(db_);
            if (!q.prepare("INSERT OR IGNORE INTO folders(path) VALUES(?)")) return showError(q.lastError().text());
            q.addBindValue(d);
            if (!q.exec()) return showError(q.lastError().text());
            loadFolders();
            startReindexAsync();
        });
        connect(folderList_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
            remDir_->setEnabled(!worker_ && item);
        });
        connect(remDir_, &QPushButton::clicked, this, [this] {
            if (auto *item = folderList_->currentItem()) startReindexAsync(item->text());
        });
        connect(reindexBtn_, &QPushButton::clicked, this, [this] {
            if (worker_) cancelIndexing();
            else startReindexAsync();
        });

        // Keep one thread-local SQL connection. Superseded searches must not
        // block typing or repopulate the list after the user clears the field.
        auto *context = new QObject;
        context->moveToThread(&queryThread_);
        connect(&queryThread_, &QThread::finished, context, [] {
            QSqlDatabase::removeDatabase(QStringLiteral("ptsearch-query"));
        });
        connect(&queryThread_, &QThread::finished, context, &QObject::deleteLater);
        queryThread_.start();
        queryDelay_.setSingleShot(true);
        queryDelay_.setInterval(150);
        connect(&queryDelay_, &QTimer::timeout, this, [this, context] {
            const auto version = queryVersion_.load();
            const auto term = queryEdit_->text();
            QMetaObject::invokeMethod(context, [this, term, version] {
                if (version != queryVersion_.load()) return;
                QString error;
                auto hits = queryDb(term, &error, QStringLiteral("ptsearch-query"));
                QMetaObject::invokeMethod(this, [this, version, hits = std::move(hits), error] {
                    if (version == queryVersion_.load()) displayMatches(hits, error);
                });
            });
        });
        connect(queryEdit_, &QLineEdit::textChanged, this, &SearchWindow::scheduleSearch);
        auto *find = new QShortcut(QKeySequence::Find, this);
        connect(find, &QShortcut::activated, this, [this] {
            queryEdit_->setFocus();
            queryEdit_->selectAll();
        });
        connect(queryEdit_, &QLineEdit::returnPressed, this, [this] {
            if (!resultList_->count()) {
                moveToResults_ = true;
                return;
            }
            resultList_->setFocus();
            resultList_->setCurrentRow(0);
        });
        connect(resultList_, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
            openResult(item, false);
        });
        resultList_->setContextMenuPolicy(Qt::ActionsContextMenu);
        auto *openFolder = resultList_->addAction(QIcon::fromTheme("folder-open"), pt::tr("Відкрити теку", "Open Folder"));
        openFolder->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
        openFolder->setShortcutContext(Qt::WidgetShortcut);
        openFolder->setEnabled(false);
        connect(resultList_, &QListWidget::currentItemChanged, this, [openFolder](QListWidgetItem *item) {
            openFolder->setEnabled(item != nullptr);
        });
        connect(openFolder, &QAction::triggered, this, [this] { openResult(resultList_->currentItem(), true); });
        loadFolders();
    }

    ~SearchWindow() override {
        ++queryVersion_;
        queryThread_.quit();
        queryThread_.wait();
        if (worker_) {
            worker_->requestInterruption();
            worker_->wait();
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
