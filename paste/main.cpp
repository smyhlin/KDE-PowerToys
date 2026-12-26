#include <KDBusService>
#include <QtWidgets>
#include <QCryptographicHash>
#include <QDateTime>
#include <QStringDecoder>
#include <sys/stat.h>
#include <unistd.h>
#include "../ui_kit.h"
#include "../clipboard.h"

namespace {

enum class ClipKind { Files, Image, Url, Text };

// History owns unpublished images. Once a path has been handed to another
// application, its lifetime belongs to the user's XDG runtime session instead.
using StagedFile = QSharedPointer<QTemporaryFile>;

QString stagingDirectory() {
    const auto runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const auto isPrivate = [](const QByteArray &path) {
        struct stat st {};
        return ::lstat(path.constData(), &st) == 0 && S_ISDIR(st.st_mode) &&
               st.st_uid == ::getuid() && (st.st_mode & 0777) == 0700;
    };
    if (!QDir::isAbsolutePath(runtime) || !isPrivate(QFile::encodeName(runtime))) return {};
    const auto path = QDir(runtime).filePath("pt-paste");
    const auto native = QFile::encodeName(path);
    ::mkdir(native.constData(), 0700);
    return isPrivate(native) ? path : QString();
}

struct ClipboardEcho {
    quint64 event = 0;
    QByteArray hash;
    QDeadlineTimer expiry{0};

    QByteArray take(quint64 observed) {
        const bool matches = event == observed && !expiry.hasExpired();
        event = 0;
        QByteArray previous;
        hash.swap(previous);
        return matches ? previous : QByteArray();
    }
};

bool echoExamplesPass() {
    const QDeadlineTimer active(QDeadlineTimer::Forever);
    ClipboardEcho own{3, "copy", active};
    ClipboardEcho missed{3, "copy", active};
    ClipboardEcho late{3, "copy", QDeadlineTimer(0)};
    return own.take(3) == "copy" && own.take(3).isEmpty() &&
           missed.take(4).isEmpty() && missed.take(3).isEmpty() && late.take(3).isEmpty();
}

struct ClipEntry {
    QString id;
    ClipKind kind = ClipKind::Text;
    QString text;
    QList<QUrl> urls;
    StagedFile imageFile;
    QByteArray imageHash;
    QPixmap preview;
    QIcon thumbnail;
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
    // Delimiters in quoted column names don't determine the file format.
    qsizetype commas = 0, semicolons = 0, tabs = 0;
    bool inQuotes = false;
    for (const QChar c : std::as_const(text)) {
        if (c == '"') inQuotes = !inQuotes;
        if (inQuotes) continue;
        if (c == '\n') break;
        if (c == ',') ++commas;
        if (c == ';') ++semicolons;
        if (c == '\t') ++tabs;
    }
    const QChar delimiter = tabs ? '\t' : semicolons > commas ? ';' : ',';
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
    std::function<void()> dragSelection;
    ClipListWidget() {
        setIconSize({36, 36});
        setSpacing(3);
        setDragEnabled(true);
        setDragDropMode(QAbstractItemView::DragOnly);
        setDefaultDropAction(Qt::CopyAction);
        setSelectionMode(QAbstractItemView::ExtendedSelection);
    }
    void startDrag(Qt::DropActions) override { dragSelection(); }
};

class Paste : public QWidget {
    QList<ClipEntry> history_;
    QList<StagedFile> archiveInputs_;
    QList<StagedFile> pendingExports_;
    StagedFile archiveOutput_;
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
    QLabel *emptyLabel_ = nullptr;
    QPushButton *pinBtn_ = nullptr, *deleteBtn_ = nullptr, *copyBtn_ = nullptr;
    QPushButton *telegramBtn_ = nullptr, *pngBtn_ = nullptr, *pathsBtn_ = nullptr, *zipBtn_ = nullptr;
    QPushButton *cleanBtn_ = nullptr, *fixBtn_ = nullptr, *tableBtn_ = nullptr;
    bool closePending_ = false;
    QFileIconProvider icons_;
    QProcess watcher_, archive_;
    QTimer watchDebounce_;
    const QString runtimeDir_ = stagingDirectory();
    ClipboardEcho echo_;
    quint64 watchEvent_ = 0, readRequest_ = 0;
    bool sensitive_ = false, publishing_ = false, transforming_ = false;
    bool background_ = false;

    void notifyCli(const QString &body) {
        QProcess::startDetached("notify-send", {"-a", "KDE PowerToys", "-i", "edit-paste",
                                                pt::tr("Розумний буфер", "Smart Clipboard"), body});
    }

    void display() {
        closePending_ = false;
        show();
        raise();
        activateWindow();
    }

    StagedFile makeTempFile(const QString &suffix) {
        if (runtimeDir_.isEmpty()) return {};
        auto file = StagedFile::create(runtimeDir_ + "/pt-clip-XXXXXXXXXXXX." + suffix);
        if (!file->open() || file->fileName().isEmpty()) return {};
        return file;
    }

    StagedFile savePng(const QImage &image) {
        auto file = makeTempFile("png");
        if (!file || !image.save(file.data(), "PNG") || !file->flush()) return {};
        file->close();
        return file;
    }

    void closeEvent(QCloseEvent *event) override {
        if (!background_ && (publishing_ || transforming_ || archiveOutput_)) {
            closePending_ = true;
            event->ignore();
            return;
        }
        QWidget::closeEvent(event);
    }

    void finishPendingClose() {
        if (closePending_ && !publishing_ && !transforming_ && !archiveOutput_) {
            closePending_ = false;
            close();
        }
    }

    void writeClipboard(const QString &mimeType, const QByteArray &data, const QString &success,
                        std::function<void(bool)> done = {}, QList<StagedFile> exports = {}) {
        if (publishing_ || transforming_ || archiveOutput_ || data.isEmpty()) {
            statusLbl_->setText(data.isEmpty() ? pt::tr("Немає даних для копіювання.", "Nothing to copy.")
                                               : pt::tr("Зачекайте завершення копіювання.", "Wait for the current copy to finish."));
            if (done) done(false);
            return;
        }
        publishing_ = true;
        ++readRequest_;
        watchDebounce_.stop();
        echo_ = {};
        const auto nextEvent = watchEvent_ + 1;
        statusLbl_->setText(pt::tr("Копіювання…", "Copying…"));
        pendingExports_ = std::move(exports);
        pt::writeClipboardData(this, data, mimeType, [this, nextEvent, data, success, done = std::move(done)](bool ok) {
            publishing_ = false;
            if (ok) {
                for (const auto &file : std::as_const(pendingExports_)) file->setAutoRemove(false);
                // The watcher may run either side of wl-copy's exit. Never arm a
                // token for a failed write, a later event, or an unbounded time.
                if (watchEvent_ <= nextEvent && watcher_.state() == QProcess::Running) {
                    echo_ = {nextEvent, QCryptographicHash::hash(data, QCryptographicHash::Sha256), QDeadlineTimer(600)};
                    QTimer::singleShot(650, this, [this] { if (echo_.expiry.hasExpired()) echo_ = {}; });
                }
                statusLbl_->setText(success);
            } else {
                statusLbl_->setText(pt::copyError());
            }
            pendingExports_.clear();
            if (watchEvent_ >= nextEvent && !sensitive_) watchDebounce_.start(90);
            if (done) done(ok);
            finishPendingClose();
        });
    }

    void transformText(bool fix) {
        const auto *entry = currentEntry();
        if (!entry || (entry->kind != ClipKind::Text && entry->kind != ClipKind::Url)) {
            statusLbl_->setText(pt::tr("Спершу виберіть текст або посилання.", "Select text or a URL first."));
            return;
        }
        if (publishing_ || transforming_ || archiveOutput_) {
            statusLbl_->setText(pt::tr("Зачекайте завершення операції.", "Wait for the current operation to finish."));
            return;
        }
        const QString helper = QCoreApplication::applicationDirPath() + "/pt-typos";
        transforming_ = true;
        statusLbl_->setText(pt::tr("Перетворення тексту…", "Transforming text…"));
        // Only the selected snapshot goes through the pipe. No intermediate
        // clipboard write, command-line text, or second read of the live offer.
        pt::clipboardCommand(this, helper, {fix ? "--filter-fix" : "--filter-clean"}, entry->text.toUtf8(),
                [this, helper, fix](bool ok, const QByteArray &output) {
            transforming_ = false;
            if (!ok || output.isEmpty()) {
                statusLbl_->setText(pt::tr("pt-typos не вдалося перетворити текст. Буфер не змінено.",
                                           "pt-typos could not transform the text. Clipboard unchanged."));
                finishPendingClose();
                return;
            }
            if (!fix) {
                writeClipboard({}, output, pt::tr("Очищений текст скопійовано.", "Cleaned text copied."));
                return;
            }
            writeClipboard({}, output, pt::tr("Текст скопійовано. Змінюю розкладку…", "Text copied. Switching layout…"),
                           [this, helper](bool copied) {
                if (!copied) return;
                transforming_ = true;
                pt::clipboardCommand(this, helper, {"--switch-layout"}, {}, [this](bool switched, const QByteArray &) {
                    transforming_ = false;
                    statusLbl_->setText(switched
                        ? pt::tr("Текст виправлено й скопійовано, розкладку змінено.", "Text fixed and copied; layout switched.")
                        : pt::tr("Текст скопійовано, але KWin не змінив розкладку.", "Text copied, but KWin could not switch the keyboard layout."));
                    finishPendingClose();
                });
            });
        });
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
                e.id = cur.id;
                history_.removeAt(i);
                break;
            }
        }
        if (e.id.isEmpty()) e.id = QUuid::createUuid().toString(QUuid::Id128).left(12);
        e.when = QDateTime::currentDateTime();
        history_.prepend(std::move(e));
        while (history_.size() > 100) {
            int rm = history_.size() - 1;
            while (rm >= 0 && history_[rm].pinned) --rm;
            if (rm < 0) break;
            history_.removeAt(rm);
        }
        rebuildList();
    }

    using OfferResult = std::function<void(const QString &, const QByteArray &)>;

    void readOffer(QStringList types, quint64 event, OfferResult done) {
        if (types.isEmpty() || event != watchEvent_) return done({}, {});
        const auto type = types.takeFirst();
        pt::clipboardCommand(this, "wl-paste", {"-n", "-t", type}, {},
                [this, type, types = std::move(types), event, done = std::move(done)](bool ok, const QByteArray &raw) {
            if (event != watchEvent_) return done({}, {});
            if (!ok || raw.isEmpty() || (type == "text/uri-list" && localUrls(raw).isEmpty()))
                return readOffer(types, event, done);
            done(type, raw);
        });
    }

    void readClipboard(bool imageOnly, OfferResult done) {
        if (sensitive_) return done({}, {});
        pt::clipboardCommand(this, "wl-paste", {"--list-types"}, {}, [this, imageOnly, event = watchEvent_, done = std::move(done)]
                (bool ok, const QByteArray &raw) {
            const auto types = QString::fromUtf8(raw).split('\n', Qt::SkipEmptyParts);
            if (!ok || event != watchEvent_ || types.contains("x-kde-passwordManagerHint") ||
                types.contains("application/x-kde-passwordManagerHint")) return done({}, {});
            QStringList offers;
            for (const auto *type : {"text/uri-list", "image/png", "image/webp", "image/jpeg", "image/bmp",
                                     "image/tiff", "image/gif"}) {
                if (types.contains(type)) offers << type;
            }
            if (imageOnly) {
                for (const auto &type : types)
                    if (type.startsWith("image/") && !offers.contains(type)) offers << type;
            } else if (types.contains("text/plain;charset=utf-8")) {
                offers << "text/plain;charset=utf-8";
            } else if (types.contains("text/plain")) {
                offers << "text/plain";
            }
            readOffer(offers, event, done);
        });
    }

    void refreshFromLiveClipboard(bool manual = false) {
        if (publishing_) return;
        const auto request = ++readRequest_;
        const auto expected = echo_.take(manual ? 0 : watchEvent_);
        readClipboard(false, [this, request, manual, expected](const QString &type, const QByteArray &raw) {
            if (request != readRequest_) return;
            if (raw.isEmpty()) {
                if (manual) statusLbl_->setText(pt::tr("У буфері немає доступних даних. Перевірте wl-paste.",
                                                       "No readable clipboard data. Check wl-paste."));
                return;
            }
            const bool image = type.startsWith("image/");
            const auto hash = (image || !expected.isEmpty())
                ? QCryptographicHash::hash(raw, QCryptographicHash::Sha256) : QByteArray();
            if (!expected.isEmpty() && hash == expected) return;
            ClipEntry e;
            if (type == "text/uri-list") {
                e.kind = ClipKind::Files;
                e.urls = localUrls(raw);
                if (e.urls.isEmpty()) return;
                QStringList names;
                for (const auto &u : e.urls) names << QFileInfo(u.toLocalFile()).fileName();
                e.text = names.join(", ");
            } else if (image) {
                const auto img = QImage::fromData(raw);
                if (img.isNull() || !(e.imageFile = savePng(img))) {
                    statusLbl_->setText(pt::tr("Не вдалося зберегти зображення у приватному каталозі сеансу.",
                                               "Could not save the image in the private session directory."));
                    return;
                }
                e.kind = ClipKind::Image;
                e.imageHash = hash;
                e.preview = pt::compositeOnCheckerboard(img, {320, 160});
                e.thumbnail = QIcon(e.preview.scaled(40, 40, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                e.urls = {QUrl::fromLocalFile(e.imageFile->fileName())};
                e.text = pt::tr("Зображення %1×%2 (%3)", "Image %1×%2 (%3)")
                             .arg(img.width()).arg(img.height()).arg(pt::formatBytes(e.imageFile->size()));
            } else {
                QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom |
                                                           QStringConverter::Flag::Stateless);
                e.text = decoder(raw);
                if (decoder.hasError() || e.text.contains(QChar::Null) || e.text.isEmpty()) return;
                const auto trimmed = e.text.trimmed();
                if (trimmed.startsWith("http", Qt::CaseInsensitive)) {
                    const QUrl url(trimmed, QUrl::StrictMode);
                    if (url.isValid() && !url.host().isEmpty() && (url.scheme() == "http" || url.scheme() == "https")) {
                        e.kind = ClipKind::Url;
                        e.urls = {url};
                    }
                }
            }
            addEntry(std::move(e));
        });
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
        auto *item = listWidget_->currentItem();
        if (!item || !item->isSelected()) item = listWidget_->selectedItems().value(0);
        return item ? entryById(item->data(Qt::UserRole).toString()) : nullptr;
    }

    QList<QUrl> selectedUrls(QList<StagedFile> &images) const {
        QList<QUrl> urls;
        for (auto *it : listWidget_->selectedItems()) {
            if (const auto *e = entryById(it->data(Qt::UserRole).toString())) {
                if (e->kind == ClipKind::Files || e->kind == ClipKind::Image) urls << e->urls;
                if (e->imageFile) images << e->imageFile;
            }
        }
        return urls;
    }

    void rebuildList() {
        const QString prevId = listWidget_->currentItem() ? listWidget_->currentItem()->data(Qt::UserRole).toString() : QString();
        const QString q = searchEdit_->text().trimmed();
        QSet<QString> selected;
        for (auto *item : listWidget_->selectedItems()) selected.insert(item->data(Qt::UserRole).toString());
        const QSignalBlocker blocker(listWidget_);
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
            if (!q.isEmpty() && !e->text.contains(q, Qt::CaseInsensitive)) continue;

            QIcon ic;
            QString title;
            if (e->kind == ClipKind::Image) {
                ic = e->thumbnail;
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
            if (selected.contains(e->id)) {
                item->setSelected(true);
                if (e->id == prevId) listWidget_->setCurrentItem(item, QItemSelectionModel::NoUpdate);
            }
            ++shown;
        }
        listStack_->setCurrentIndex(shown > 0 ? 1 : 0);
        if (!shown) {
            emptyLabel_->setText(history_.isEmpty()
                ? pt::tr("Скопіюйте текст, посилання, зображення або файли, щоб додати їх до історії.",
                         "Copy text, links, images or files to add them to history.")
                : pt::tr("Збігів немає. Змініть пошук або категорію.", "No matches. Change your search or category."));
        } else if (!listWidget_->currentItem()) {
            const auto items = listWidget_->selectedItems();
            if (items.isEmpty()) listWidget_->setCurrentRow(0);
            else listWidget_->setCurrentItem(items.first(), QItemSelectionModel::NoUpdate);
        }
        updatePreview();
    }

    void updatePreview() {
        const auto *e = currentEntry();
        const auto items = listWidget_->selectedItems();
        const bool single = items.size() == 1;
        bool files = false, text = false;
        for (auto *item : items) {
            if (const auto *entry = entryById(item->data(Qt::UserRole).toString())) {
                if (entry->kind == ClipKind::Files || entry->kind == ClipKind::Image) files = true;
                else text = true;
            }
        }
        const bool image = single && files && e && e->urls.size() == 1 &&
            (e->kind == ClipKind::Image || QFileInfo(e->urls.first().toLocalFile()).isFile());
        pinBtn_->setEnabled(single);
        pinBtn_->setText(e && e->pinned ? pt::tr("Відкріпити", "Unpin") : pt::tr("Закріпити", "Pin"));
        deleteBtn_->setEnabled(e);
        copyBtn_->setEnabled(e && !(files && text));
        telegramBtn_->setVisible(image);
        pngBtn_->setVisible(image);
        cleanBtn_->setVisible(single && text);
        fixBtn_->setVisible(single && text);
        tableBtn_->setVisible(single && e && e->kind == ClipKind::Text);
        pathsBtn_->setVisible(files && !text);
        zipBtn_->setVisible(files && !text);
        if (items.size() > 1) {
            previewTitle_->setText(pt::tr("Вибрано: %1", "Selected: %1").arg(items.size()));
            previewMeta_->setText(files && text
                ? pt::tr("Перетягніть ці записи разом або виберіть лише файли чи текст.",
                         "Drag these items together or select just files or text.")
                : text ? pt::tr("Тексти буде розділено новим рядком.", "Text entries will be separated by a newline.")
                       : pt::tr("Зображення буде скопійовано як файли.", "Images will be copied as files."));
            QStringList lines;
            for (auto *item : items) lines << item->text().section('\n', 0, 0);
            previewText_->setPlainText(lines.join('\n'));
            previewStack_->setCurrentIndex(0);
            return;
        }
        if (!e) {
            previewTitle_->setText(pt::tr("Нічого не вибрано", "Nothing selected"));
            previewMeta_->clear();
            previewText_->clear();
            previewImg_->clear();
            previewStack_->setCurrentIndex(0);
            return;
        }
        if (e->kind == ClipKind::Image) {
            previewTitle_->setText(pt::tr("Зображення з буфера", "Clipboard Image"));
            previewMeta_->setText(e->text);
            previewImg_->setPixmap(e->preview);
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

    void publishFile(const QUrl &url, const StagedFile &stage, std::function<void(bool)> done = {}) {
        if (!QFileInfo::exists(url.toLocalFile())) {
            statusLbl_->setText(pt::tr("Файл більше не існує.", "File no longer exists."));
            if (done) done(false);
            return;
        }
        writeClipboard("text/uri-list", url.toEncoded() + "\r\n",
                       pt::tr("Файл скопійовано. Тимчасові файли доступні до завершення сеансу.",
                              "File copied. Staged files remain available until logout."),
                       std::move(done), stage ? QList<StagedFile>{stage} : QList<StagedFile>{});
    }

    void copySelection() {
        if (!copyBtn_->isEnabled()) return;
        const auto items = listWidget_->selectedItems();
        if (items.size() == 1) return copyEntryBack(currentEntry());
        QList<StagedFile> images;
        const auto urls = selectedUrls(images);
        if (!urls.isEmpty()) return copyFiles(urls, std::move(images));
        QStringList texts;
        for (auto *item : items) {
            if (const auto *e = entryById(item->data(Qt::UserRole).toString())) texts << e->text;
        }
        writeClipboard({}, texts.join('\n').toUtf8(), pt::tr("Текст скопійовано.", "Text copied."));
    }

    void copyFiles(const QList<QUrl> &urls, QList<StagedFile> images = {}) {
        QByteArray data;
        for (const auto &url : urls) {
            if (!QFileInfo::exists(url.toLocalFile())) {
                statusLbl_->setText(pt::tr("Файл більше не існує: ", "File no longer exists: ") + url.toLocalFile());
                return;
            }
            data += url.toEncoded() + "\r\n";
        }
        writeClipboard("text/uri-list", data,
                       pt::tr("Скопійовано файлів у буфер: %1", "Copied %1 file(s) to clipboard.").arg(urls.size()),
                       {}, std::move(images));
    }

    void copyEntryBack(const ClipEntry *e) {
        if (!e) {
            statusLbl_->setText(pt::tr("Спершу оберіть запис.", "Select an entry first."));
            return;
        }
        if (e->kind == ClipKind::Files) {
            copyFiles(e->urls);
        } else if (e->kind == ClipKind::Image) {
            QFile f(e->imageFile->fileName());
            const auto data = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
            if (data.isEmpty() || f.error() != QFile::NoError) {
                statusLbl_->setText(pt::tr("Не вдалося прочитати зображення.", "Could not read the image."));
                return;
            }
            writeClipboard("image/png", data, pt::tr("Зображення повернуто в буфер обміну.", "Image copied back to clipboard."));
        } else {
            writeClipboard({}, e->text.toUtf8(), pt::tr("Текст скопійовано в буфер обміну.", "Text copied to clipboard."));
        }
    }

    void imageError(const QString &msg, bool fromCli) {
        statusLbl_->setText(msg);
        if (fromCli) {
            notifyCli(msg);
            if (!background_ && !isVisible()) qApp->exit(1);
        }
    }

    void selectedImage(bool telegram) {
        const auto *e = currentEntry();
        if (!e || (e->kind != ClipKind::Image && e->kind != ClipKind::Files)) {
            statusLbl_->setText(pt::tr("Виберіть зображення або файл.", "Select an image or a file."));
            return;
        }
        handleImage(e->urls, telegram, false, e->imageFile);
    }

    void handleImage(QList<QUrl> urls, bool telegram, bool fromCli = false, StagedFile stage = {}, QImage bitmap = {}) {
        if (urls.isEmpty() && bitmap.isNull()) {
            readClipboard(true, [this, telegram, fromCli](const QString &type, const QByteArray &raw) {
                if (type == "text/uri-list") {
                    const auto local = localUrls(raw);
                    if (!local.isEmpty()) return handleImage(local, telegram, fromCli);
                } else if (!raw.isEmpty()) {
                    const auto image = QImage::fromData(raw);
                    if (!image.isNull()) return handleImage({}, telegram, fromCli, {}, image);
                }
                imageError(pt::tr("У буфері немає доступного зображення.", "No readable image in the clipboard."), fromCli);
            });
            return;
        }
        if (!urls.isEmpty() && !bitmap.load(urls.first().toLocalFile()))
            return imageError(pt::tr("Вибраний файл не є зображенням.", "Selected item is not an image."), fromCli);

        QUrl url;
        if (telegram && !urls.isEmpty() && urls.first().toLocalFile().endsWith(".png", Qt::CaseInsensitive)) {
            url = urls.first();
        } else {
            stage = savePng(bitmap);
            if (!stage) return imageError(pt::tr("Не вдалося зберегти PNG у приватному каталозі сеансу.",
                                                 "Could not save PNG in the private session directory."), fromCli);
            url = QUrl::fromLocalFile(stage->fileName());
        }
        publishFile(url, stage, [this, telegram, fromCli](bool copied) {
            if (!copied) return imageError(statusLbl_->text(), fromCli);
            if (!telegram) return;
            if (!QProcess::startDetached("telegram-desktop", {}))
                return imageError(pt::tr("Файл скопійовано, але Telegram не запущено.",
                                         "File copied, but Telegram could not be launched."), fromCli);
            const QString ready = pt::tr("Готово · натисніть Ctrl+V у потрібному чаті Telegram.", "Ready · press Ctrl+V in Telegram.");
            statusLbl_->setText(ready);
            if (fromCli) notifyCli(ready);
            hide();
            if (!background_) qApp->quit();
        });
    }

    void packZip() {
        if (archiveOutput_ || publishing_ || transforming_) {
            statusLbl_->setText(pt::tr("Зачекайте завершення операції.", "Wait for the current operation to finish."));
            return;
        }
        QList<StagedFile> images;
        const auto urls = selectedUrls(images);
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
        archiveOutput_ = makeTempFile("zip");
        if (!archiveOutput_) {
            statusLbl_->setText(pt::tr("Не вдалося створити тимчасовий ZIP.", "Failed to create temporary ZIP."));
            return;
        }
        const auto out = archiveOutput_->fileName();
        archiveOutput_->close();
        archiveInputs_ = std::move(images);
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

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(10);

        auto *refreshBtn = new QPushButton(QIcon::fromTheme("view-refresh"), pt::tr("Оновити", "Refresh"));
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear-history"), pt::tr("Очистити", "Clear History"));
        root->addWidget(pt::makeHeader(
            "edit-paste",
            pt::tr("Розумний буфер обміну", "Smart Clipboard Studio"),
            pt::tr("Enter — скопіювати вибране. Перетягуйте записи у програми.",
                   "Press Enter to copy, or drag entries into an app."),
            {refreshBtn, clearBtn}));

        // Search and category filter
        auto *filterRow = new QHBoxLayout;
        filterRow->setSpacing(6);
        searchEdit_ = new QLineEdit;
        searchEdit_->setPlaceholderText(pt::tr("Пошук в історії буфера…", "Search clipboard history…"));
        searchEdit_->setClearButtonEnabled(true);
        searchEdit_->setAccessibleName(searchEdit_->placeholderText());
        connect(new QShortcut(QKeySequence::Find, this), &QShortcut::activated, this, [this] {
            searchEdit_->setFocus();
            searchEdit_->selectAll();
        });
        filterRow->addWidget(searchEdit_, 1);

        auto *category = new QComboBox;
        category->setAccessibleName(pt::tr("Категорія записів", "History category"));
        category->addItem(pt::tr("Усі записи", "All entries"), "all");
        category->addItem(QIcon::fromTheme("folder-open"), pt::tr("Файли", "Files"), "files");
        category->addItem(QIcon::fromTheme("image-x-generic"), pt::tr("Зображення", "Images"), "images");
        category->addItem(QIcon::fromTheme("internet-web-browser"), "URL", "urls");
        category->addItem(QIcon::fromTheme("text-x-generic"), pt::tr("Текст", "Text"), "text");
        category->addItem(QIcon::fromTheme("window-pin"), pt::tr("Закріплені", "Pinned"), "pinned");
        connect(category, &QComboBox::currentIndexChanged, this, [this, category] {
            filterCategory_ = category->currentData().toString();
            rebuildList();
        });
        filterRow->addWidget(category);
        root->addLayout(filterRow);

        // Main Split: Left History List | Right Preview + Smart Transforms
        auto *splitter = new QSplitter(Qt::Horizontal);
        splitter->setChildrenCollapsible(false);

        auto *leftCard = pt::makeCard();
        auto *ll = new QVBoxLayout(leftCard);
        ll->setContentsMargins(10, 10, 10, 10);

        listWidget_ = new ClipListWidget;
        listWidget_->setAccessibleName(pt::tr("Історія буфера", "Clipboard history"));
        listWidget_->dragSelection = [this] {
            const auto items = listWidget_->selectedItems();
            if (items.isEmpty()) return;
            QList<StagedFile> images;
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
                    images << e->imageFile;
                    if (firstImg.isNull()) firstImg.load(e->imageFile->fileName());
                } else if (e->kind == ClipKind::Url) {
                    urls << e->urls;
                    texts << e->text;
                } else {
                    texts << e->text;
                }
            }
            if (!urls.isEmpty()) data->setUrls(urls);
            if (!firstImg.isNull()) data->setImageData(firstImg);
            if (!texts.isEmpty()) data->setText(texts.join('\n'));
            QDrag drag(listWidget_);
            drag.setMimeData(data);
            drag.setPixmap(items.first()->icon().pixmap(36, 36));
            if (drag.exec(Qt::CopyAction) == Qt::CopyAction)
                for (const auto &image : std::as_const(images)) image->setAutoRemove(false);
        };

        auto *empty = new QWidget;
        auto *el = new QVBoxLayout(empty);
        el->setAlignment(Qt::AlignCenter);
        auto *ei = new QLabel; ei->setAlignment(Qt::AlignCenter);
        ei->setPixmap(QIcon::fromTheme("edit-paste").pixmap(40, 40));
        emptyLabel_ = new QLabel;
        emptyLabel_->setAlignment(Qt::AlignCenter);
        emptyLabel_->setWordWrap(true);
        emptyLabel_->setProperty("ptMuted", true);
        el->addWidget(ei);
        el->addWidget(emptyLabel_);

        listStack_ = new QStackedWidget;
        listStack_->addWidget(empty);
        listStack_->addWidget(listWidget_);
        ll->addWidget(listStack_, 1);
        splitter->addWidget(leftCard);

        // Right Pane: Preview + Transforms
        auto *rightCard = pt::makeCard();
        rightCard->setMinimumWidth(300);
        auto *rl = new QVBoxLayout(rightCard);
        rl->setContentsMargins(14, 12, 14, 12);
        rl->setSpacing(10);

        auto *pHead = new QHBoxLayout;
        previewTitle_ = new QLabel(pt::tr("Перегляд", "Preview"));
        previewTitle_->setProperty("ptSection", true);
        previewTitle_->setWordWrap(true);
        pinBtn_ = new QPushButton(QIcon::fromTheme("window-pin"), pt::tr("Закріпити", "Pin"));
        pinBtn_->setProperty("ptChip", true);
        deleteBtn_ = new QPushButton(QIcon::fromTheme("edit-delete"), pt::tr("Видалити", "Delete"));
        deleteBtn_->setProperty("ptChip", true);
        pHead->addWidget(previewTitle_, 1);
        pHead->addWidget(pinBtn_);
        pHead->addWidget(deleteBtn_);
        rl->addLayout(pHead);

        previewMeta_ = new QLabel;
        previewMeta_->setProperty("ptMuted", true);
        previewMeta_->setWordWrap(true);
        rl->addWidget(previewMeta_);

        previewStack_ = new QStackedWidget;
        previewText_ = new QPlainTextEdit;
        previewText_->setReadOnly(true);
        previewText_->setAccessibleName(pt::tr("Вміст запису", "Entry contents"));
        auto *imgFrame = pt::makeCheckerboardPreview(previewImg_, 180);
        previewImg_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        previewStack_->addWidget(previewText_);
        previewStack_->addWidget(imgFrame);
        rl->addWidget(previewStack_, 1);

        auto *tGrid = new QGridLayout;
        tGrid->setSpacing(6);
        auto addAct = [&](int r, int c, int span, const QString &ic, const QString &lbl, bool primary, auto fn) {
            auto *b = new QPushButton(QIcon::fromTheme(ic), lbl);
            if (primary) b->setProperty("ptPrimary", true);
            connect(b, &QPushButton::clicked, this, fn);
            tGrid->addWidget(b, r, c, 1, span);
            return b;
        };
        copyBtn_ = addAct(0, 0, 2, "edit-copy", pt::tr("Копіювати", "Copy to Clipboard"), true, [this] { copySelection(); });
        telegramBtn_ = addAct(1, 0, 1, "telegram", "Telegram", false, [this] {
            selectedImage(true);
        });
        telegramBtn_->setToolTip(pt::tr("Скопіювати файл без стиснення та відкрити Telegram.",
                                        "Copy the uncompressed file and open Telegram."));
        pngBtn_ = addAct(1, 1, 1, "image-png", pt::tr("Як файл PNG", "As PNG File"), false, [this] {
            selectedImage(false);
        });
        cleanBtn_ = addAct(2, 0, 1, "edit-clear-history", pt::tr("Очистити URL", "Clean URLs"), false,
               [this] { transformText(false); });
        fixBtn_ = addAct(2, 1, 1, "preferences-desktop-keyboard", pt::tr("Виправити розкладку", "Fix Layout Typo"), false,
               [this] { transformText(true); });
        fixBtn_->setToolTip(pt::tr("Скопіювати виправлений текст і змінити розкладку клавіатури.",
                                   "Copy the corrected text and switch the keyboard layout."));
        pathsBtn_ = addAct(3, 0, 2, "utilities-terminal", pt::tr("Шляхи для термінала", "Shell-Quoted Paths"), false, [this] {
            QList<StagedFile> images;
            QStringList ps;
            for (const auto &u : selectedUrls(images)) ps << "'" + u.toLocalFile().replace("'", "'\\''") + "'";
            if (ps.isEmpty()) { statusLbl_->setText(pt::tr("Оберіть файли.", "Select files first.")); return; }
            writeClipboard({}, ps.join(' ').toUtf8(), pt::tr("Екрановані шляхи скопійовано.", "Shell-quoted paths copied."),
                           {}, std::move(images));
        });
        tableBtn_ = addAct(4, 0, 2, "text-markdown", pt::tr("TSV/CSV → Markdown", "TSV/CSV → Markdown"), false, [this] {
            const auto *e = currentEntry();
            const QString md = e && e->kind == ClipKind::Text ? markdownTable(e->text) : QString();
            if (md.isEmpty()) { statusLbl_->setText(pt::tr("Виберіть прямокутну таблицю TSV/CSV.", "Select a rectangular TSV/CSV table.")); return; }
            writeClipboard({}, md.toUtf8(), pt::tr("Markdown-таблицю скопійовано.", "Markdown table copied."));
        });
        zipBtn_ = addAct(5, 0, 2, "application-zip", pt::tr("Копіювати як ZIP", "Copy as ZIP"), false, [this] { packZip(); });
        rl->addLayout(tGrid);
        splitter->addWidget(rightCard);
        splitter->setStretchFactor(0, 1);
        splitter->setStretchFactor(1, 1);
        root->addWidget(splitter, 1);

        statusLbl_ = new QLabel(pt::tr("Готово · фоновий моніторинг активний (Ctrl+C у будь-якій програмі).",
                                       "Ready · live clipboard monitor active (Ctrl+C in any app)."));
        statusLbl_->setProperty("ptMuted", true);
        statusLbl_->setTextFormat(Qt::PlainText);
        statusLbl_->setWordWrap(true);
        root->addWidget(statusLbl_);

        connect(searchEdit_, &QLineEdit::textChanged, this, &Paste::rebuildList);
        connect(listWidget_, &QListWidget::currentRowChanged, this, [this] { updatePreview(); });
        connect(listWidget_, &QListWidget::itemSelectionChanged, this, &Paste::updatePreview);
        connect(searchEdit_, &QLineEdit::returnPressed, this, &Paste::copySelection);
        // KDE's single-click activation preference must not overwrite the clipboard on selection.
        connect(listWidget_, &QListWidget::itemDoubleClicked, this, &Paste::copySelection);
        for (auto key : {Qt::Key_Return, Qt::Key_Enter}) {
            auto *activate = new QShortcut(QKeySequence(key), listWidget_);
            activate->setContext(Qt::WidgetShortcut);
            connect(activate, &QShortcut::activated, this, &Paste::copySelection);
        }
        auto *down = new QShortcut(QKeySequence(Qt::Key_Down), searchEdit_);
        down->setContext(Qt::WidgetShortcut);
        connect(down, &QShortcut::activated, this, [this] {
            if (listWidget_->count()) listWidget_->setFocus();
        });
        auto *copy = new QShortcut(QKeySequence::Copy, listWidget_);
        copy->setContext(Qt::WidgetShortcut);
        connect(copy, &QShortcut::activated, this, &Paste::copySelection);
        auto *remove = new QShortcut(QKeySequence::Delete, listWidget_);
        remove->setContext(Qt::WidgetShortcut);
        connect(remove, &QShortcut::activated, deleteBtn_, &QPushButton::click);
        connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshFromLiveClipboard(true); });
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            ++readRequest_;
            watchDebounce_.stop();
            history_.removeIf([](const ClipEntry &entry) { return !entry.pinned; });
            rebuildList();
            statusLbl_->setText(pt::tr("Незакріплену історію очищено. Передані файли доступні до завершення сеансу.",
                                       "Unpinned history cleared. Shared files remain available until logout."));
        });
        connect(pinBtn_, &QPushButton::clicked, this, [this] {
            const auto *entry = currentEntry();
            if (entry) {
                auto *e = entryByIdMut(entry->id);
                e->pinned = !e->pinned;
                rebuildList();
            }
        });
        connect(deleteBtn_, &QPushButton::clicked, this, [this] {
            QSet<QString> ids;
            for (auto *item : listWidget_->selectedItems()) ids.insert(item->data(Qt::UserRole).toString());
            history_.removeIf([&](const ClipEntry &entry) { return ids.contains(entry.id); });
            rebuildList();
        });
        rebuildList();

        connect(&archive_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError err) {
            if (err == QProcess::FailedToStart) {
                archiveInputs_.clear();
                archiveOutput_.reset();
                statusLbl_->setText(pt::tr("Не знайдено bsdtar для створення ZIP.", "bsdtar not found to create ZIP."));
                finishPendingClose();
            }
        });
        connect(&archive_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus st) {
            archiveInputs_.clear();
            auto file = std::move(archiveOutput_);
            if (code || st != QProcess::NormalExit || !file || QFileInfo(file->fileName()).size() <= 0) {
                statusLbl_->setText(pt::tr("Помилка ZIP.", "ZIP creation failed."));
                finishPendingClose();
                return;
            }
            publishFile(QUrl::fromLocalFile(file->fileName()), file);
        });

        watchDebounce_.setSingleShot(true);
        connect(&watchDebounce_, &QTimer::timeout, this, [this] { refreshFromLiveClipboard(); });
        const auto watchFailed = [this] {
            statusLbl_->setText(pt::tr("Фоновий моніторинг недоступний. Перевірте wl-paste і сеанс Wayland.",
                                       "Live monitoring unavailable. Check wl-paste and your Wayland session."));
        };
        connect(&watcher_, &QProcess::errorOccurred, this, [watchFailed](QProcess::ProcessError err) {
            if (err == QProcess::FailedToStart) watchFailed();
        });
        connect(&watcher_, &QProcess::finished, this, watchFailed);
        connect(&watcher_, &QProcess::readyReadStandardOutput, this, [this] {
            const auto changes = watcher_.readAllStandardOutput();
            if (changes.isEmpty()) return;
            watchEvent_ += changes.size();
            ++readRequest_;
            sensitive_ = changes.back() != '1';
            if (sensitive_ || echo_.event != watchEvent_) echo_ = {};
            watchDebounce_.stop();
            if (!sensitive_ && !publishing_) watchDebounce_.start(90);
        });
        watcher_.setStandardErrorFile(QProcess::nullDevice());
        watcher_.start("wl-paste", {"--watch", "sh", "-c",
            "case \"$CLIPBOARD_STATE\" in sensitive|nil|clear) printf 0;; *) printf 1;; esac"});
        QTimer::singleShot(150, this, [this] {
            if (!watchEvent_ && !readRequest_) refreshFromLiveClipboard();
        });
    }

    ~Paste() override {
        // The owner may already have published while its completion event is queued.
        for (const auto &file : std::as_const(pendingExports_)) file->setAutoRemove(false);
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
        if (telegram && !args.isEmpty() && urls.isEmpty())
            return imageError(pt::tr("Вибраний файл недоступний.", "The selected file is unavailable."), true);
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
    if (argc == 2 && QByteArrayView(argv[1]) == "--test-echo") return echoExamplesPass() ? 0 : 1;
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
