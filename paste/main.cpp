#include <KDBusService>
#include <QtWidgets>
#include <QCryptographicHash>
#include <QDateTime>
#include <QUrlQuery>
#include <unistd.h>
#include "../ui_kit.h"

namespace {

enum class ClipKind { Files, Image, Url, Text };

struct ClipEntry {
    QString id;
    ClipKind kind = ClipKind::Text;
    QString text;
    QList<QUrl> urls;
    QString imagePath;
    QByteArray imageHash;
    QSize imageSize;
    QDateTime when;
    bool pinned = false;
};

QList<QUrl> localUrls(const QByteArray &data) {
    QList<QUrl> urls;
    for (const auto &line : data.split('\n')) {
        const auto url = QUrl::fromEncoded(line.trimmed());
        if (url.isLocalFile() && url.host().isEmpty() && QFileInfo::exists(url.toLocalFile()))
            urls << url;
    }
    return urls;
}

QString markdownTable(QString text) {
    text.replace("\r\n", "\n").replace('\r', '\n');
    while (text.endsWith('\n')) text.chop(1);
    const auto header = QStringView(text).split('\n').first();
    const QChar delimiter = header.contains('\t') ? '\t' : header.count(';') > header.count(',') ? ';' : ',';
    QString result, field;
    QStringList row;
    bool quoted = false;
    qsizetype width = 0;
    for (qsizetype i = 0; i <= text.size(); ++i) {
        const QChar c = i == text.size() ? QChar('\n') : text.at(i);
        if (c == '"' && (quoted || field.isEmpty())) {
            if (quoted && i + 1 < text.size() && text.at(i + 1) == '"') { field += '"'; ++i; }
            else quoted = !quoted;
        } else if (!quoted && (c == delimiter || c == '\n')) {
            row << field.trimmed().replace("\\", "\\\\").replace("|", "\\|").replace("\n", "<br>");
            field.clear();
            if (c != '\n') continue;
            if (row.size() < 2 || (width && row.size() != width)) return {};
            result += "| " + row.join(" | ") + " |\n";
            if (!width) { width = row.size(); result += '|' + QString(" --- |").repeated(width) + '\n'; }
            row.clear();
        } else field += c;
    }
    return quoted ? QString() : result;
}

class ClipListWidget : public QListWidget {
public:
    std::function<QMimeData *(const QList<QListWidgetItem *> &)> mimeForItems;
    ClipListWidget() {
        setIconSize({36, 36});
        setSpacing(3);
        setDragEnabled(true);
        setDragDropMode(QAbstractItemView::DragOnly);
        setDefaultDropAction(Qt::CopyAction);
        setSelectionMode(QAbstractItemView::ExtendedSelection);
    }
    QStringList mimeTypes() const override { return {"text/uri-list", "text/plain", "image/png"}; }
    QMimeData *mimeData(const QList<QListWidgetItem *> &items) const override {
        if (mimeForItems) {
            if (auto *m = mimeForItems(items)) return m;
        }
        return new QMimeData;
    }
};

class Paste : public QWidget {
    QList<ClipEntry> history_;
    QStringList ephemeralFiles_;
    QString filterCategory_ = "all";
    QLineEdit *searchEdit_ = nullptr;
    ClipListWidget *listWidget_ = nullptr;
    QStackedWidget *listStack_ = nullptr;
    QLabel *previewTitle_ = nullptr;
    QLabel *previewMeta_ = nullptr;
    QStackedWidget *previewStack_ = nullptr;
    QLabel *previewImg_ = nullptr;
    QPlainTextEdit *previewText_ = nullptr;
    QLabel *statusLbl_ = nullptr;
    QFileIconProvider icons_;
    QProcess watcher_, archive_;
    QTimer watchDebounce_;
    QString runtimeDir_;
    QByteArray lastWrittenHash_;
    bool background_ = false;

    void trackEphemeral(const QString &path) {
        if (path.isEmpty()) return;
        ephemeralFiles_.append(path);
        while (ephemeralFiles_.size() > 24) {
            QFile::remove(ephemeralFiles_.takeFirst());
        }
    }

    void notifyCli(const QString &body) {
        QProcess::startDetached("notify-send", {"-a", "KDE PowerToys", "-i", "edit-paste",
                                                pt::tr("Розумний буфер", "Smart Clipboard"), body});
    }

    void display() {
        if (history_.isEmpty()) refreshFromLiveClipboard();
        show();
        raise();
        activateWindow();
    }

    QString makeTempFile(const QString &suffix) {
        QDir().mkpath(runtimeDir_);
        QTemporaryFile f(runtimeDir_ + "/pt-clip-XXXXXX." + suffix);
        if (!f.open()) return {};
        f.setAutoRemove(false);
        return f.fileName();
    }

    QStringList pasteTypes() {
        QProcess q;
        q.start("wl-paste", {"--list-types"});
        if (!q.waitForFinished(1500) || q.exitStatus() != QProcess::NormalExit || q.exitCode() != 0) return {};
        return QString::fromUtf8(q.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts);
    }

    QByteArray pasteBytes(const QString &type) {
        QProcess p;
        p.start("wl-paste", {"-n", "-t", type});
        if (!p.waitForFinished(3000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) return {};
        return p.readAllStandardOutput();
    }

    bool writeClipboard(const QString &mimeType, const QByteArray &data) {
        lastWrittenHash_ = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
        QProcess p;
        p.setStandardOutputFile(QProcess::nullDevice());
        p.setStandardErrorFile(QProcess::nullDevice());
        const QStringList args = mimeType.isEmpty() ? QStringList{} : QStringList{"--type", mimeType};
        p.start("wl-copy", args);
        if (!p.waitForStarted(1000)) {
            statusLbl_->setText(pt::tr("Не знайдено wl-copy (пакет wl-clipboard).", "wl-copy not found (install wl-clipboard)."));
            return false;
        }
        p.write(data);
        p.waitForBytesWritten(1500);
        p.closeWriteChannel();
        if (!p.waitForFinished(2000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            statusLbl_->setText(pt::tr("Не вдалося записати в буфер обміну.", "Failed to write to clipboard."));
            return false;
        }
        return true;
    }

    void addEntry(ClipEntry e) {
        for (int i = 0; i < history_.size(); ++i) {
            const auto &cur = history_[i];
            const bool same = (cur.kind == e.kind) &&
                ((e.kind == ClipKind::Files && cur.urls == e.urls) ||
                 ((e.kind == ClipKind::Text || e.kind == ClipKind::Url) && cur.text == e.text) ||
                 (e.kind == ClipKind::Image && !cur.imageHash.isEmpty() && cur.imageHash == e.imageHash));
            if (same) {
                e.pinned = cur.pinned;
                if (e.kind == ClipKind::Image && cur.imagePath != e.imagePath) QFile::remove(cur.imagePath);
                history_.removeAt(i);
                break;
            }
        }
        e.id = QUuid::createUuid().toString(QUuid::Id128).left(12);
        e.when = QDateTime::currentDateTime();
        history_.prepend(e);
        while (history_.size() > 100) {
            int rm = history_.size() - 1;
            while (rm >= 0 && history_[rm].pinned) --rm;
            if (rm < 0) break;
            if (!history_[rm].imagePath.isEmpty()) QFile::remove(history_[rm].imagePath);
            history_.removeAt(rm);
        }
        rebuildList();
    }

    void refreshFromLiveClipboard() {
        const auto types = pasteTypes();
        if (types.isEmpty()) return;
        if (types.contains("text/uri-list")) {
            const QByteArray raw = pasteBytes("text/uri-list");
            if (!lastWrittenHash_.isEmpty() && QCryptographicHash::hash(raw, QCryptographicHash::Sha256) == lastWrittenHash_) {
                lastWrittenHash_.clear();
                return;
            }
            const auto urls = localUrls(raw);
            if (!urls.isEmpty()) {
                ClipEntry e;
                e.kind = ClipKind::Files;
                e.urls = urls;
                QStringList names;
                for (const auto &u : urls) names << QFileInfo(u.toLocalFile()).fileName();
                e.text = names.join(", ");
                addEntry(e);
                return;
            }
        }
        QString imgType;
        if (types.contains("image/png")) imgType = "image/png";
        else {
            for (const QString &t : types) {
                if (t == "image/webp" || t == "image/jpeg" || t == "image/bmp" || t == "image/tiff" || t == "image/gif") {
                    imgType = t;
                    break;
                }
            }
        }
        if (!imgType.isEmpty()) {
            const QByteArray raw = pasteBytes(imgType);
            const QByteArray hash = QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
            if (!lastWrittenHash_.isEmpty() && hash == lastWrittenHash_) {
                lastWrittenHash_.clear();
                return;
            }
            QImage img;
            if (!raw.isEmpty() && img.loadFromData(raw)) {
                const QString path = makeTempFile("png");
                if (!path.isEmpty() && img.save(path, "PNG")) {
                    ClipEntry e;
                    e.kind = ClipKind::Image;
                    e.imagePath = path;
                    e.imageHash = hash;
                    e.imageSize = img.size();
                    e.urls = {QUrl::fromLocalFile(path)};
                    e.text = QString("Image %1×%2 (%3)").arg(img.width()).arg(img.height()).arg(pt::formatBytes(QFileInfo(path).size()));
                    addEntry(e);
                    return;
                } else if (!path.isEmpty()) {
                    QFile::remove(path);
                }
            }
        }
        if (types.contains("text/plain;charset=utf-8") || types.contains("text/plain")) {
            const QByteArray raw = pasteBytes(types.contains("text/plain;charset=utf-8") ? "text/plain;charset=utf-8" : "text/plain");
            if (!lastWrittenHash_.isEmpty() && QCryptographicHash::hash(raw, QCryptographicHash::Sha256) == lastWrittenHash_) {
                lastWrittenHash_.clear();
                return;
            }
            const QString txt = QString::fromUtf8(raw);
            if (!txt.trimmed().isEmpty()) {
                ClipEntry e;
                const QString tr = txt.trimmed();
                const bool isUrl = (tr.startsWith("http://") || tr.startsWith("https://")) && !tr.contains('\n') && !tr.contains(' ');
                e.kind = isUrl ? ClipKind::Url : ClipKind::Text;
                if (isUrl) e.urls = {QUrl(tr)};
                e.text = txt;
                addEntry(e);
            }
        }
    }

    const ClipEntry *entryById(const QString &id) const {
        for (const auto &e : history_) if (e.id == id) return &e;
        return nullptr;
    }

    ClipEntry *entryByIdMut(const QString &id) {
        for (auto &e : history_) if (e.id == id) return &e;
        return nullptr;
    }

    const ClipEntry *currentEntry() const {
        if (!listWidget_ || !listWidget_->currentItem()) return nullptr;
        return entryById(listWidget_->currentItem()->data(Qt::UserRole).toString());
    }

    QList<QUrl> selectedUrls() const {
        QList<QUrl> urls;
        for (auto *it : listWidget_->selectedItems()) {
            if (const auto *e = entryById(it->data(Qt::UserRole).toString())) {
                if (e->kind == ClipKind::Files || e->kind == ClipKind::Image) urls << e->urls;
            }
        }
        return urls;
    }

    void rebuildList() {
        const QString prevId = listWidget_->currentItem() ? listWidget_->currentItem()->data(Qt::UserRole).toString() : QString();
        const QString q = searchEdit_->text().trimmed().toLower();
        listWidget_->clear();

        // Pinned first, then newest
        QList<const ClipEntry *> ordered;
        for (const auto &e : history_) if (e.pinned) ordered << &e;
        for (const auto &e : history_) if (!e.pinned) ordered << &e;

        int shown = 0;
        for (const ClipEntry *e : ordered) {
            if (filterCategory_ == "files" && e->kind != ClipKind::Files) continue;
            if (filterCategory_ == "images" && e->kind != ClipKind::Image) continue;
            if (filterCategory_ == "urls" && e->kind != ClipKind::Url) continue;
            if (filterCategory_ == "text" && e->kind != ClipKind::Text) continue;
            if (filterCategory_ == "pinned" && !e->pinned) continue;
            if (!q.isEmpty() && !e->text.toLower().contains(q)) continue;

            QIcon ic;
            QString title;
            if (e->kind == ClipKind::Image) {
                QPixmap px(e->imagePath);
                ic = px.isNull() ? QIcon::fromTheme("image-x-generic") : QIcon(px.scaled(40, 40, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                title = e->text;
            } else if (e->kind == ClipKind::Files) {
                ic = e->urls.size() == 1 ? icons_.icon(QFileInfo(e->urls.first().toLocalFile())) : QIcon::fromTheme("folder-open");
                title = QString("[%1] %2").arg(e->urls.size()).arg(e->text);
            } else if (e->kind == ClipKind::Url) {
                ic = QIcon::fromTheme("internet-web-browser");
                title = e->text.trimmed();
            } else {
                ic = QIcon::fromTheme("text-x-generic");
                title = e->text.simplified().left(90);
            }
            const QString prefix = e->pinned ? QStringLiteral("★ ") : QString();
            const QString line = prefix + title + "\n" + e->when.toString("HH:mm:ss");
            auto *item = new QListWidgetItem(ic, line, listWidget_);
            item->setData(Qt::UserRole, e->id);
            item->setData(Qt::UserRole + 1, e->text);
            if (e->id == prevId) listWidget_->setCurrentItem(item);
            ++shown;
        }
        listStack_->setCurrentIndex(shown > 0 ? 1 : 0);
        if (shown > 0 && !listWidget_->currentItem()) listWidget_->setCurrentRow(0);
        updatePreview();
    }

    void updatePreview() {
        const auto *e = currentEntry();
        if (!e) {
            previewTitle_->setText(pt::tr("Нічого не вибрано", "Nothing selected"));
            previewMeta_->clear();
            previewText_->clear();
            previewStack_->setCurrentIndex(0);
            return;
        }
        if (e->kind == ClipKind::Image) {
            previewTitle_->setText(pt::tr("Зображення з буфера", "Clipboard Image"));
            previewMeta_->setText(e->text);
            QImage img(e->imagePath);
            previewImg_->setPixmap(pt::compositeOnCheckerboard(img, {340, 220}));
            previewStack_->setCurrentIndex(1);
        } else if (e->kind == ClipKind::Files) {
            previewTitle_->setText(pt::tr("Файли (%1)", "Files (%1)").arg(e->urls.size()));
            QStringList lines;
            qint64 total = 0;
            for (const auto &u : e->urls) {
                QFileInfo fi(u.toLocalFile());
                total += fi.size();
                lines << QString("%1  (%2)\n  %3").arg(fi.fileName(), pt::formatBytes(fi.size()), fi.absolutePath());
            }
            previewMeta_->setText(pt::tr("Загалом: %1 · Перетягуйте прямо зі списку", "Total: %1 · Drag directly from list").arg(pt::formatBytes(total)));
            previewText_->setPlainText(lines.join("\n\n"));
            previewStack_->setCurrentIndex(0);
        } else {
            previewTitle_->setText(e->kind == ClipKind::Url ? pt::tr("Посилання URL", "Web Link (URL)")
                                                            : pt::tr("Текстовий фрагмент", "Text Snippet"));
            previewMeta_->setText(pt::tr("%1 символів · %2", "%1 chars · %2").arg(e->text.size()).arg(e->when.toString("HH:mm:ss")));
            previewText_->setPlainText(e->text);
            previewStack_->setCurrentIndex(0);
        }
    }

    bool publishUrls(const QList<QUrl> &urls) {
        if (urls.isEmpty()) {
            statusLbl_->setText(pt::tr("Спершу оберіть файли або зображення.", "Select files or an image first."));
            return false;
        }
        QByteArray data;
        for (const auto &u : urls) {
            if (!QFileInfo::exists(u.toLocalFile())) {
                statusLbl_->setText(pt::tr("Файл більше не існує: ", "File no longer exists: ") + u.toLocalFile());
                return false;
            }
            data += u.toEncoded() + "\r\n";
        }
        if (!writeClipboard("text/uri-list", data)) return false;
        statusLbl_->setText(pt::tr("Скопійовано файлів у буфер: %1", "Copied %1 file(s) to clipboard.").arg(urls.size()));
        return true;
    }

    void copyEntryBack(const ClipEntry *e) {
        if (!e) return;
        if (e->kind == ClipKind::Files) {
            publishUrls(e->urls);
        } else if (e->kind == ClipKind::Image) {
            QFile f(e->imagePath);
            if (f.open(QIODevice::ReadOnly)) {
                if (writeClipboard("image/png", f.readAll()))
                    statusLbl_->setText(pt::tr("Зображення повернуто в буфер обміну.", "Image copied back to clipboard."));
            }
        } else {
            if (writeClipboard({}, e->text.toUtf8()))
                statusLbl_->setText(pt::tr("Текст скопійовано в буфер обміну.", "Text copied to clipboard."));
        }
    }

    void handleImage(QList<QUrl> urls, bool telegram, bool fromCli = false) {
        auto failOut = [&](const QString &msg) {
            statusLbl_->setText(msg);
            if (fromCli) {
                notifyCli(msg);
                if (!background_) qApp->quit();
            }
        };
        QImage bitmap;
        if (urls.isEmpty()) {
            const auto types = pasteTypes();
            if (types.contains("text/uri-list")) urls = localUrls(pasteBytes("text/uri-list"));
            if (urls.isEmpty()) {
                for (const auto &t : types) {
                    if (t.startsWith("image/") && bitmap.loadFromData(pasteBytes(t))) break;
                }
            }
        }
        if (!urls.isEmpty() && bitmap.isNull()) {
            if (!bitmap.load(urls.first().toLocalFile())) {
                return failOut(pt::tr("Вибраний файл не є зображенням.", "Selected item is not an image."));
            }
        }
        if (bitmap.isNull()) {
            return failOut(pt::tr("У буфері або виборі немає зображення.", "No image in selection or clipboard."));
        }
        QList<QUrl> outUrls;
        if (telegram && !urls.isEmpty() && urls.first().toLocalFile().endsWith(".png", Qt::CaseInsensitive)) {
            outUrls = {urls.first()};
        } else {
            const QString path = makeTempFile("png");
            if (path.isEmpty() || !bitmap.save(path, "PNG")) {
                if (!path.isEmpty()) QFile::remove(path);
                return failOut(pt::tr("Не вдалося зберегти PNG.", "Failed to save PNG."));
            }
            trackEphemeral(path);
            outUrls = {QUrl::fromLocalFile(path)};
        }
        if (!publishUrls(outUrls)) {
            if (fromCli && !background_) qApp->quit();
            return;
        }
        if (!telegram) return;
        QProcess::startDetached("telegram-desktop", {});
        const QString readyMsg = pt::tr("Готово · натисніть Ctrl+V у потрібному чаті Telegram.", "Ready · press Ctrl+V in Telegram.");
        statusLbl_->setText(readyMsg);
        if (fromCli) notifyCli(readyMsg);
        hide();
        if (!background_) qApp->quit();
    }

    void packZip() {
        if (archive_.state() != QProcess::NotRunning) return;
        const auto urls = selectedUrls();
        if (urls.isEmpty()) { statusLbl_->setText(pt::tr("Оберіть файли для ZIP.", "Select files to pack.")); return; }
        QStringList args;
        QSet<QString> names;
        int skipped = 0;
        for (const auto &u : urls) {
            QFileInfo fi(u.toLocalFile());
            if (!fi.isFile() || fi.isSymLink() || names.contains(fi.fileName())) { ++skipped; continue; }
            names.insert(fi.fileName());
            args << "-C" << fi.absolutePath() << "./" + fi.fileName();
        }
        if (args.isEmpty()) {
            statusLbl_->setText(pt::tr("Немає звичайних файлів для пакування (теки/симлінки пропущено).", "No regular files selected to pack."));
            return;
        }
        const QString out = makeTempFile("zip");
        if (out.isEmpty()) {
            statusLbl_->setText(pt::tr("Не вдалося створити тимчасовий ZIP.", "Failed to create temporary ZIP."));
            return;
        }
        trackEphemeral(out);
        statusLbl_->setText(skipped > 0
            ? pt::tr("Пакую ZIP… (пропущено непідтримуваних: %1)", "Packing ZIP… (%1 skipped)").arg(skipped)
            : pt::tr("Пакую ZIP…", "Packing ZIP…"));
        archive_.start("bsdtar", QStringList{"-cf", out, "--format", "zip"} + args);
    }

public:
    Paste() {
        setProperty("ptRoot", true);
        setWindowTitle(pt::tr("Розумний буфер обміну · KDE PowerToys", "Smart Clipboard Studio · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("edit-paste"));
        resize(980, 620);

        runtimeDir_ = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (runtimeDir_.isEmpty()) {
            runtimeDir_ = QDir::tempPath() + QString("/pt-paste-hist-%1").arg(::getuid());
        } else {
            runtimeDir_ += "/pt-paste-hist";
        }
        QDir().mkpath(runtimeDir_);
        QFile::setPermissions(runtimeDir_, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(10);

        auto *refreshBtn = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Оновити", "Refresh"));
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear-history"), pt::tr("Очистити", "Clear History"));
        root->addWidget(pt::makeHeader(
            "edit-paste",
            pt::tr("Розумний буфер обміну", "Smart Clipboard Studio"),
            pt::tr("Жива історія файлів, зображень, посилань і тексту · перетягування у програми · перетворення в 1 клік",
                   "Live history for files, images, links, and text · drag directly into apps · 1-click smart transforms"),
            {refreshBtn, clearBtn}));

        // Search + Category Filter Chips
        auto *filterRow = new QHBoxLayout;
        filterRow->setSpacing(6);
        searchEdit_ = new QLineEdit;
        searchEdit_->setPlaceholderText(pt::tr("Пошук в історії буфера…", "Search clipboard history…"));
        searchEdit_->setClearButtonEnabled(true);
        filterRow->addWidget(searchEdit_, 1);

        auto *catGroup = new QButtonGroup(this);
        catGroup->setExclusive(true);
        auto addCat = [&](const QString &id, const QString &label, bool checked = false) {
            auto *b = new QPushButton(label);
            b->setProperty("ptChip", true);
            b->setCheckable(true);
            b->setChecked(checked);
            catGroup->addButton(b);
            connect(b, &QPushButton::clicked, this, [this, id] { filterCategory_ = id; rebuildList(); });
            filterRow->addWidget(b);
        };
        addCat("all", pt::tr("Усі", "All"), true);
        addCat("files", pt::tr("Файли", "Files"));
        addCat("images", pt::tr("Зображення", "Images"));
        addCat("urls", "URL");
        addCat("text", pt::tr("Текст", "Text"));
        addCat("pinned", pt::tr("★ Закріплені", "★ Pinned"));
        root->addLayout(filterRow);

        // Main Split: Left History List | Right Preview + Smart Transforms
        auto *splitter = new QSplitter(Qt::Horizontal);
        splitter->setChildrenCollapsible(false);

        auto *leftCard = pt::makeCard();
        auto *ll = new QVBoxLayout(leftCard);
        ll->setContentsMargins(10, 10, 10, 10);

        listWidget_ = new ClipListWidget;
        listWidget_->mimeForItems = [this](const QList<QListWidgetItem *> &items) -> QMimeData * {
            auto *data = new QMimeData;
            QList<QUrl> urls;
            QStringList texts;
            QImage firstImg;
            for (auto *it : items) {
                const auto *e = entryById(it->data(Qt::UserRole).toString());
                if (!e) continue;
                if (e->kind == ClipKind::Files) {
                    urls << e->urls;
                } else if (e->kind == ClipKind::Image) {
                    urls << e->urls;
                    if (firstImg.isNull()) firstImg.load(e->imagePath);
                } else if (e->kind == ClipKind::Url) {
                    urls << e->urls;
                    texts << e->text.trimmed();
                } else {
                    texts << e->text;
                }
            }
            if (!urls.isEmpty()) data->setUrls(urls);
            if (!firstImg.isNull()) data->setImageData(firstImg);
            if (!texts.isEmpty()) data->setText(texts.join('\n'));
            return data;
        };

        auto *empty = new QWidget;
        auto *el = new QVBoxLayout(empty);
        el->setAlignment(Qt::AlignCenter);
        auto *ei = new QLabel; ei->setAlignment(Qt::AlignCenter);
        ei->setPixmap(QIcon::fromTheme("edit-paste").pixmap(40, 40));
        auto *et = new QLabel(pt::tr("<b>Історія порожня</b><br>Скопіюйте текст, посилання, скриншот або файли (Ctrl+C) — вони з’являться тут автоматично.",
                                     "<b>History is empty</b><br>Copy text, URLs, screenshots, or files (Ctrl+C) and they will appear here automatically."));
        et->setAlignment(Qt::AlignCenter); et->setWordWrap(true); et->setProperty("ptMuted", true);
        el->addWidget(ei); el->addWidget(et);

        listStack_ = new QStackedWidget;
        listStack_->addWidget(empty);
        listStack_->addWidget(listWidget_);
        ll->addWidget(listStack_, 1);
        splitter->addWidget(leftCard);

        // Right Pane: Preview + Transforms
        auto *rightCard = pt::makeCard();
        rightCard->setMinimumWidth(370);
        auto *rl = new QVBoxLayout(rightCard);
        rl->setContentsMargins(14, 12, 14, 12);
        rl->setSpacing(10);

        auto *pHead = new QHBoxLayout;
        previewTitle_ = new QLabel(pt::tr("Перегляд", "Preview"));
        previewTitle_->setProperty("ptSection", true);
        auto *pinBtn = new QPushButton(QIcon::fromTheme("window-pin"), pt::tr("Закріпити", "Pin"));
        pinBtn->setProperty("ptChip", true);
        auto *delBtn = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Видалити", "Delete"));
        delBtn->setProperty("ptChip", true);
        pHead->addWidget(previewTitle_, 1);
        pHead->addWidget(pinBtn);
        pHead->addWidget(delBtn);
        rl->addLayout(pHead);

        previewMeta_ = new QLabel;
        previewMeta_->setProperty("ptMuted", true);
        rl->addWidget(previewMeta_);

        previewStack_ = new QStackedWidget;
        previewText_ = new QPlainTextEdit;
        previewText_->setReadOnly(true);
        previewText_->setMaximumHeight(190);
        auto *imgFrame = pt::makeCheckerboardPreview(previewImg_, 190);
        previewStack_->addWidget(previewText_);
        previewStack_->addWidget(imgFrame);
        rl->addWidget(previewStack_, 1);

        auto *tHead = new QLabel(pt::tr("Швидкі дії та перетворення", "Smart Transforms & Actions"));
        tHead->setProperty("ptSection", true);
        rl->addWidget(tHead);

        auto *tGrid = new QGridLayout;
        tGrid->setSpacing(6);
        auto addAct = [&](int r, int c, int span, const QString &ic, const QString &lbl, bool primary, auto fn) {
            auto *b = new QPushButton(QIcon::fromTheme(ic), lbl);
            if (primary) b->setProperty("ptPrimary", true);
            connect(b, &QPushButton::clicked, this, fn);
            tGrid->addWidget(b, r, c, 1, span);
        };
        addAct(0, 0, 2, "edit-copy", pt::tr("Повернути в буфер обміну", "Copy Back to Clipboard"), true, [this] { copyEntryBack(currentEntry()); });
        addAct(1, 0, 1, "telegram", pt::tr("Telegram (без стиснення)", "Telegram Uncompressed"), false, [this] {
            const auto *e = currentEntry();
            handleImage(e ? e->urls : QList<QUrl>{}, true);
        });
        addAct(1, 1, 1, "image-png", pt::tr("Зображення → PNG", "Image → PNG File"), false, [this] {
            const auto *e = currentEntry();
            handleImage(e ? e->urls : QList<QUrl>{}, false);
        });
        addAct(2, 0, 1, "edit-clear-history", pt::tr("Очистити URL / HTML", "Clean Paste && URLs"), false, [this] {
            if (const auto *e = currentEntry(); e && (e->kind == ClipKind::Text || e->kind == ClipKind::Url)) {
                writeClipboard({}, e->text.toUtf8());
            }
            if (QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-typos", {"--clean"}))
                statusLbl_->setText(pt::tr("Очищено через pt-typos --clean.", "Cleaned clipboard via pt-typos --clean."));
            else
                statusLbl_->setText(pt::tr("Не вдалося запустити pt-typos.", "Failed to launch pt-typos."));
        });
        addAct(2, 1, 1, "preferences-desktop-keyboard", pt::tr("Виправити розкладку", "Fix Layout Typo"), false, [this] {
            if (const auto *e = currentEntry(); e && (e->kind == ClipKind::Text || e->kind == ClipKind::Url)) {
                writeClipboard({}, e->text.toUtf8());
            }
            if (QProcess::startDetached(QCoreApplication::applicationDirPath() + "/pt-typos", {"--fix"}))
                statusLbl_->setText(pt::tr("Розкладку виправлено.", "Fixed keyboard layout."));
            else
                statusLbl_->setText(pt::tr("Не вдалося запустити pt-typos.", "Failed to launch pt-typos."));
        });
        addAct(3, 0, 1, "utilities-terminal", pt::tr("Шляхи для термінала", "Shell-Quoted Paths"), false, [this] {
            QStringList ps;
            for (const auto &u : selectedUrls()) ps << "'" + u.toLocalFile().replace("'", "'\\''") + "'";
            if (ps.isEmpty()) { statusLbl_->setText(pt::tr("Оберіть файли.", "Select files first.")); return; }
            if (writeClipboard({}, ps.join(' ').toUtf8()))
                statusLbl_->setText(pt::tr("Екрановані шляхи скопійовано.", "Shell-quoted paths copied."));
        });
        addAct(3, 1, 1, "text-markdown", pt::tr("TSV/CSV → Markdown", "TSV/CSV → Markdown"), false, [this] {
            const auto *e = currentEntry();
            QString src = (e && (e->kind == ClipKind::Text || e->kind == ClipKind::Url)) ? e->text : QString();
            if (src.isEmpty()) src = QString::fromUtf8(pasteBytes("text/plain;charset=utf-8"));
            if (src.isEmpty()) src = QString::fromUtf8(pasteBytes("text/plain"));
            const QString md = markdownTable(src);
            if (md.isEmpty()) { statusLbl_->setText(pt::tr("Це не таблиця TSV/CSV.", "Not a rectangular TSV/CSV table.")); return; }
            if (writeClipboard({}, md.toUtf8()))
                statusLbl_->setText(pt::tr("Markdown-таблицю скопійовано.", "Markdown table copied."));
        });
        addAct(4, 0, 2, "application-zip", pt::tr("Запакувати вибрані файли → ZIP у буфер", "Pack Selected Files → ZIP Clipboard"), false, [this] { packZip(); });
        rl->addLayout(tGrid);
        splitter->addWidget(rightCard);
        splitter->setStretchFactor(0, 1);
        splitter->setStretchFactor(1, 1);
        root->addWidget(splitter, 1);

        statusLbl_ = new QLabel(pt::tr("Готово · фоновий моніторинг активний (Ctrl+C у будь-якій програмі).",
                                       "Ready · live clipboard monitor active (Ctrl+C in any app)."));
        statusLbl_->setProperty("ptMuted", true);
        root->addWidget(statusLbl_);

        connect(searchEdit_, &QLineEdit::textChanged, this, &Paste::rebuildList);
        connect(listWidget_, &QListWidget::currentRowChanged, this, [this] { updatePreview(); });
        connect(listWidget_, &QListWidget::itemDoubleClicked, this, [this] { copyEntryBack(currentEntry()); });
        connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshFromLiveClipboard(); });
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            QList<ClipEntry> kept;
            for (const auto &e : history_) {
                if (e.pinned) kept << e;
                else if (!e.imagePath.isEmpty()) QFile::remove(e.imagePath);
            }
            history_ = kept;
            rebuildList();
            statusLbl_->setText(pt::tr("Незакріплену історію очищено.", "Cleared unpinned history."));
        });
        connect(pinBtn, &QPushButton::clicked, this, [this] {
            if (!listWidget_->currentItem()) return;
            if (auto *e = entryByIdMut(listWidget_->currentItem()->data(Qt::UserRole).toString())) {
                e->pinned = !e->pinned;
                rebuildList();
            }
        });
        connect(delBtn, &QPushButton::clicked, this, [this] {
            if (!listWidget_->currentItem()) return;
            const QString id = listWidget_->currentItem()->data(Qt::UserRole).toString();
            for (int i = 0; i < history_.size(); ++i) {
                if (history_[i].id == id) {
                    if (!history_[i].imagePath.isEmpty()) QFile::remove(history_[i].imagePath);
                    history_.removeAt(i);
                    break;
                }
            }
            rebuildList();
        });

        connect(&archive_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError err) {
            if (err == QProcess::FailedToStart) {
                const QString out = archive_.arguments().value(1);
                if (!out.isEmpty()) QFile::remove(out);
                statusLbl_->setText(pt::tr("Не знайдено bsdtar для створення ZIP.", "bsdtar not found to create ZIP."));
            }
        });
        connect(&archive_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus st) {
            const QString out = archive_.arguments().value(1);
            if (code || st != QProcess::NormalExit) {
                QFile::remove(out);
                statusLbl_->setText(pt::tr("Помилка ZIP.", "ZIP creation failed."));
                return;
            }
            publishUrls({QUrl::fromLocalFile(out)});
        });

        // Universal event-driven clipboard watcher (single coalesced debounce timer)
        watchDebounce_.setSingleShot(true);
        connect(&watchDebounce_, &QTimer::timeout, this, &Paste::refreshFromLiveClipboard);
        connect(&watcher_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError err) {
            if (err == QProcess::FailedToStart) {
                statusLbl_->setText(pt::tr("wl-paste не знайдено — фоновий моніторинг вимкнено.",
                                           "wl-paste not found — live clipboard monitor unavailable."));
            }
        });
        connect(&watcher_, &QProcess::readyReadStandardOutput, this, [this] {
            watcher_.readAllStandardOutput();
            watchDebounce_.start(90);
        });
        watcher_.setStandardErrorFile(QProcess::nullDevice());
        watcher_.start("wl-paste", {"--watch", "sh", "-c", "printf '1\\n'"});
        QTimer::singleShot(150, this, [this] { refreshFromLiveClipboard(); });
    }

    ~Paste() override {
        watchDebounce_.stop();
        watcher_.disconnect(this);
        if (watcher_.state() != QProcess::NotRunning) {
            watcher_.terminate();
            if (!watcher_.waitForFinished(800)) { watcher_.kill(); watcher_.waitForFinished(400); }
        }
        archive_.disconnect(this);
        if (archive_.state() != QProcess::NotRunning) {
            archive_.terminate();
            if (!archive_.waitForFinished(800)) { archive_.kill(); archive_.waitForFinished(400); }
        }
        for (const auto &e : history_) if (!e.imagePath.isEmpty()) QFile::remove(e.imagePath);
        for (const auto &f : ephemeralFiles_) QFile::remove(f);
    }

    void run(QStringList args, const QString &cwd) {
        if (!args.isEmpty()) args.removeFirst();
        if (args.contains("--quit")) return qApp->quit();
        if (args.removeAll("--background")) {
            background_ = true;
            qApp->setQuitOnLastWindowClosed(false);
            return;
        }
        const bool telegram = args.removeAll("--telegram");
        QList<QUrl> urls;
        for (const auto &arg : args) {
            auto url = arg.startsWith("file:") ? QUrl(arg) : QUrl::fromLocalFile(QDir(cwd).absoluteFilePath(arg));
            if (QFileInfo::exists(url.toLocalFile())) urls << url;
        }
        if (telegram) return handleImage(urls, true, true);
        if (!urls.isEmpty()) {
            ClipEntry e;
            e.kind = ClipKind::Files;
            e.urls = urls;
            QStringList names;
            for (const auto &u : urls) names << QFileInfo(u.toLocalFile()).fileName();
            e.text = names.join(", ");
            addEntry(e);
        }
        display();
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-paste");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);
    app.setOrganizationDomain("kde-powertoys.local");
    KDBusService service(KDBusService::Unique);
    if (app.arguments().contains("--quit")) return 0;
    Paste window;
    QObject::connect(&service, &KDBusService::activateRequested, &window, &Paste::run);
    QTimer::singleShot(0, &window, [&] { window.run(app.arguments(), QDir::currentPath()); });
    return app.exec();
}
