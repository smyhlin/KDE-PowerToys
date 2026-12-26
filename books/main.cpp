#include <QtWidgets>
#include <QBuffer>
#include <QDomDocument>
#include <QImageReader>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <KZip>
#include <cerrno>
#include <cstring>
#include <sys/stat.h>
#include <utility>
#include "../ui_kit.h"

namespace {

constexpr auto kDcNs = "http://purl.org/dc/elements/1.1/";
constexpr auto kOpfNs = "http://www.idpf.org/2007/opf";
constexpr auto kOcfNs = "urn:oasis:names:tc:opendocument:xmlns:container";

struct ChapterInfo {
    QString path, title, plainText;
    int words = 0;
};

struct EpubInfo {
    bool valid = false;
    QString filePath, opfPath, coverPath, coverMime, coverItemId;
    QString title, creator, language, publisher, identifier, description;
    QImage coverImg;
    QStringList manifestHrefs, spineIds;
    QMap<QString, QString> idToPath, idToMime;
    QList<ChapterInfo> chapters;
    QDomDocument opfDoc;
    QByteArray opfData;
    int totalWords = 0;
};

QString normalizeZipPath(QString p) {
    p = QDir::cleanPath(p.replace('\\', '/'));
    while (p.startsWith("./")) p.remove(0, 2);
    while (p.startsWith('/')) p.remove(0, 1);
    return p;
}

QString resolveRel(const QString &base, const QString &href) {
    const QString cleanHref = QUrl::fromPercentEncoding(href.section('#', 0, 0).section('?', 0, 0).toUtf8()).trimmed();
    if (cleanHref.isEmpty()) return {};
    if (cleanHref.startsWith('/')) return normalizeZipPath(cleanHref);
    const QString dir = QFileInfo(base).path();
    return normalizeZipPath((dir == "." || dir.isEmpty()) ? cleanHref : (dir + "/" + cleanHref));
}

QList<QDomElement> elementsByLocalName(QDomDocument &doc, const QString &nsUri, const QString &localName) {
    QList<QDomElement> out;
    if (!nsUri.isEmpty()) {
        const auto nsNodes = doc.elementsByTagNameNS(nsUri, localName);
        for (int i = 0; i < nsNodes.count(); ++i) out << nsNodes.at(i).toElement();
    }
    if (!out.isEmpty()) return out;
    const auto all = doc.elementsByTagName("*");
    for (int i = 0; i < all.count(); ++i) {
        const auto el = all.at(i).toElement();
        if (el.localName() == localName) out << el;
    }
    return out;
}

QByteArray readZipEntry(const KArchiveDirectory *root, const QString &path) {
    if (!root || path.isEmpty()) return {};
    const auto *e = root->entry(normalizeZipPath(path));
    return (e && e->isFile()) ? static_cast<const KArchiveFile *>(e)->data() : QByteArray{};
}

QString htmlToPlain(const QString &html) {
    QTextDocument doc;
    doc.setHtml(html);
    return doc.toPlainText().trimmed();
}

bool loadEpub(const QString &filePath, EpubInfo &info, QString &err) {
    info = {};
    info.filePath = filePath;
    KZip zip(filePath);
    if (!zip.open(QIODevice::ReadOnly)) { err = zip.errorString(); return false; }
    const auto *root = zip.directory();
    if (!root) {
        err = pt::tr("Порожній або пошкоджений архів EPUB", "Empty or corrupted EPUB archive");
        return false;
    }
    const auto contData = readZipEntry(root, "META-INF/container.xml");
    QDomDocument cont;
    if (contData.isEmpty() || !cont.setContent(contData, QDomDocument::ParseOption::UseNamespaceProcessing)) {
        err = pt::tr("Пошкоджений META-INF/container.xml", "Invalid META-INF/container.xml");
        return false;
    }
    const auto rf = elementsByLocalName(cont, kOcfNs, "rootfile");
    if (rf.isEmpty()) { err = pt::tr("Відсутній елемент rootfile", "Missing rootfile"); return false; }
    info.opfPath = normalizeZipPath(rf.first().attribute("full-path"));
    info.opfData = readZipEntry(root, info.opfPath);
    if (info.opfData.isEmpty() || !info.opfDoc.setContent(info.opfData, QDomDocument::ParseOption::UseNamespaceProcessing)) {
        err = pt::tr("Не вдалося прочитати OPF", "Failed to parse OPF");
        return false;
    }
    auto firstText = [&](const QString &tag) {
        const auto nodes = elementsByLocalName(info.opfDoc, kDcNs, tag);
        return nodes.isEmpty() ? QString() : nodes.first().text().trimmed();
    };
    info.title = firstText("title");
    info.creator = firstText("creator");
    info.language = firstText("language");
    info.publisher = firstText("publisher");
    info.identifier = firstText("identifier");
    info.description = firstText("description");

    QString legacyCoverId = "cover";
    for (const auto &el : elementsByLocalName(info.opfDoc, kOpfNs, "meta")) {
        if (el.attribute("name") == "cover") legacyCoverId = el.attribute("content");
    }
    static const QRegularExpression wsRe(QStringLiteral("\\s+"));
    for (const auto &el : elementsByLocalName(info.opfDoc, kOpfNs, "item")) {
        const QString id = el.attribute("id"), href = el.attribute("href"), mime = el.attribute("media-type");
        const QString full = resolveRel(info.opfPath, href);
        if (full.isEmpty()) continue;
        info.idToPath[id] = full;
        info.idToMime[id] = mime;
        info.manifestHrefs << full;
        if (mime.startsWith("image/") && el.attribute("properties").split(wsRe, Qt::SkipEmptyParts).contains("cover-image")) {
            info.coverPath = full;
            info.coverMime = mime;
            info.coverItemId = id;
        }
    }
    if (info.coverPath.isEmpty() && info.idToPath.contains(legacyCoverId) && info.idToMime[legacyCoverId].startsWith("image/")) {
        info.coverPath = info.idToPath[legacyCoverId];
        info.coverMime = info.idToMime[legacyCoverId];
        info.coverItemId = legacyCoverId;
    }
    if (!info.coverPath.isEmpty()) {
        info.coverImg.loadFromData(readZipEntry(root, info.coverPath));
    }
    static const QRegularExpression wordRe(QStringLiteral("\\S+"));
    for (const auto &el : elementsByLocalName(info.opfDoc, kOpfNs, "itemref")) {
        const QString idref = el.attribute("idref");
        info.spineIds << idref;
        const QString p = info.idToPath.value(idref);
        if (!p.isEmpty() && info.idToMime.value(idref).contains("html")) {
            const QString raw = QString::fromUtf8(readZipEntry(root, p));
            const QString plain = htmlToPlain(raw);
            int wCount = 0;
            auto it = wordRe.globalMatch(plain);
            while (it.hasNext()) { it.next(); ++wCount; }
            const QString firstLine = plain.section('\n', 0, 0).trimmed().left(60);
            info.chapters.append({p, firstLine.isEmpty() ? QFileInfo(p).fileName() : firstLine, plain, wCount});
            info.totalWords += wCount;
        }
    }
    info.valid = true;
    return true;
}

bool checkCopyDestination(const QString &srcPath, const QString &dstPath, QString &err, mode_t *mode = nullptr) {
    struct stat src{}, dst{};
    if (::stat(QFile::encodeName(srcPath).constData(), &src) != 0) {
        err = pt::tr("Не вдалося перевірити оригінал: %1", "Cannot check the original: %1")
                  .arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    if (::stat(QFile::encodeName(dstPath).constData(), &dst) != 0) {
        if (errno == ENOENT) return true;
        err = pt::tr("Не вдалося перевірити місце збереження: %1", "Cannot check the destination: %1")
                  .arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    // File identity also covers alternate spellings, symlinks and hard links.
    if (src.st_dev == dst.st_dev && src.st_ino == dst.st_ino) {
        err = pt::tr("Не можна перезаписати оригінал EPUB. Виберіть інший файл.",
                     "The original EPUB cannot be overwritten. Choose a different file.");
        return false;
    }
    if (!S_ISREG(dst.st_mode)) {
        err = pt::tr("Виберіть звичайний файл для збереження.", "Choose a regular file as the destination.");
        return false;
    }
    if (mode) *mode = dst.st_mode & 0777;
    return true;
}

bool rewriteEpub(const KArchiveDirectory *srcRoot, const QString &srcPath, const QString &dstPath,
                 const QHash<QString, QByteArray> &overrides, QString &err) {
    QTemporaryFile temp(QFileInfo(dstPath).dir().filePath(".pt-epub-XXXXXX"));
    if (!temp.open()) { err = temp.errorString(); return false; }
    const QString tmpDst = temp.fileName();
    temp.close();

    {
        KZip dst(tmpDst);
        if (!dst.open(QIODevice::WriteOnly)) { err = dst.errorString(); return false; }

        // EPUB OCF spec: mimetype MUST be the first entry, stored uncompressed, with NO ZIP extra fields
        dst.setCompression(KZip::NoCompression);
        dst.setExtraField(KZip::NoExtraField);
        if (!dst.writeFile("mimetype", QByteArray("application/epub+zip"))) {
            err = dst.errorString();
            dst.close();
            return false;
        }
        dst.setExtraField(KZip::DefaultExtraField);
        dst.setCompression(KZip::DeflateCompression);

        QSet<QString> written;
        written.insert("mimetype");
        bool ok = true;
        std::function<void(const KArchiveDirectory *, const QString &)> copyDir = [&](const KArchiveDirectory *dir, const QString &prefix) {
            if (!dir || !ok) return;
            for (const auto &name : dir->entries()) {
                if (!ok) return;
                const auto *entry = dir->entry(name);
                if (!entry) {
                    err = pt::tr("Не вдалося прочитати запис EPUB: %1", "Failed to read EPUB entry: %1").arg(name);
                    ok = false;
                    return;
                }
                const QString rel = normalizeZipPath(prefix.isEmpty() ? name : (prefix + "/" + name));
                if (entry->isDirectory()) {
                    copyDir(static_cast<const KArchiveDirectory *>(entry), rel);
                } else if (rel != "mimetype") {
                    const auto replacement = overrides.constFind(rel);
                    const auto *file = static_cast<const KArchiveFile *>(entry);
                    const QByteArray payload = replacement == overrides.cend() ? file->data() : replacement.value();
                    if (replacement == overrides.cend() && payload.size() != file->size()) {
                        err = pt::tr("Не вдалося повністю прочитати запис EPUB: %1", "Failed to read the entire EPUB entry: %1").arg(rel);
                        ok = false;
                        return;
                    }
                    if (!dst.writeFile(rel, payload)) {
                        err = dst.errorString();
                        ok = false;
                        return;
                    }
                    written.insert(rel);
                }
            }
        };
        copyDir(srcRoot, {});

        // Write any newly added files from overrides (e.g., cover added to a coverless book)
        for (auto it = overrides.cbegin(); ok && it != overrides.cend(); ++it) {
            const QString rel = normalizeZipPath(it.key());
            if (!rel.isEmpty() && !written.contains(rel)) {
                if (!dst.writeFile(rel, it.value())) {
                    err = dst.errorString();
                    ok = false;
                    break;
                }
                written.insert(rel);
            }
        }

        if (!dst.close() || !ok) {
            if (err.isEmpty()) err = dst.errorString();
            return false;
        }
    }

    mode_t mode = 0600;
    if (!checkCopyDestination(srcPath, dstPath, err, &mode)) return false;
    const QByteArray tmpName = QFile::encodeName(tmpDst);
    if (::chmod(tmpName.constData(), mode) != 0 || ::rename(tmpName.constData(), QFile::encodeName(dstPath).constData()) != 0) {
        err = pt::tr("Не вдалося зберегти EPUB: %1", "Failed to finalize EPUB: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    temp.setAutoRemove(false);
    return true;
}

bool encodeCoverImage(const QImage &src, const QString &targetMime, QByteArray &outBytes, QString &outMime) {
    QByteArray fmt = "PNG";
    outMime = "image/png";
    QImage img = src;
    int quality = -1;

    if (targetMime == "image/jpeg" || targetMime == "image/jpg") {
        fmt = "JPEG";
        outMime = "image/jpeg";
        quality = 92;
        if (img.hasAlphaChannel()) {
            QImage flat(img.size(), QImage::Format_RGB32);
            flat.fill(Qt::white);
            QPainter p(&flat);
            p.drawImage(0, 0, img);
            img = flat;
        }
    } else if (targetMime == "image/webp") {
        fmt = "WEBP";
        outMime = "image/webp";
        quality = 90;
    } else if (targetMime == "image/png") {
        fmt = "PNG";
        outMime = "image/png";
    } else if (!src.hasAlphaChannel()) {
        fmt = "JPEG";
        outMime = "image/jpeg";
        quality = 92;
    }

    QBuffer buf(&outBytes);
    if (!buf.open(QIODevice::WriteOnly)) return false;
    return img.save(&buf, fmt.constData(), quality);
}

class EpubStudio : public QWidget {
    Q_OBJECT
    EpubInfo book_;
    QByteArray pendingCover_;
    QString pendingCoverMime_;
    QString lastSaved_;
    QStringList savedMetadata_;
    bool coverChanged_ = false;

    QStackedWidget *mainStack_ = nullptr;
    QLabel *bannerCover_ = nullptr, *bannerTitle_ = nullptr, *bannerMeta_ = nullptr;
    QLabel *bigCover_ = nullptr, *coverInfo_ = nullptr, *statusLbl_ = nullptr;
    QLineEdit *titleEd_ = nullptr, *authorEd_ = nullptr, *langEd_ = nullptr, *pubEd_ = nullptr, *idEd_ = nullptr;
    QListWidget *chapList_ = nullptr;
    QPlainTextEdit *chapPreview_ = nullptr;
    QTableWidget *auditTable_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QPushButton *saveBtn_ = nullptr, *extractBtn_ = nullptr, *revealBtn_ = nullptr;

    QStringList metadataValues() const {
        return {titleEd_->text(), authorEd_->text(), langEd_->text(), pubEd_->text(), idEd_->text()};
    }

    bool confirmBookChanges() {
        if (!book_.valid || (!coverChanged_ && savedMetadata_ == metadataValues())) return true;
        const auto choice = QMessageBox::question(
            this, pt::tr("Незбережені зміни", "Unsaved Changes"),
            pt::tr("Зберегти зміни до «%1» в окремій копії?", "Save changes to \"%1\" in a separate copy?")
                .arg(QFileInfo(book_.filePath).fileName()),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
        return choice == QMessageBox::Discard || (choice == QMessageBox::Save && saveChangesCopy());
    }

    void openBook(const QString &path) {
        if (path.isEmpty()) return;
        if (!QFileInfo(path).isFile()) {
            statusLbl_->setText(pt::tr("Файл EPUB недоступний: %1", "EPUB file unavailable: %1").arg(path));
            return;
        }
        if (!confirmBookChanges()) return;
        QString err;
        EpubInfo next;
        if (!loadEpub(path, next, err)) {
            QMessageBox::warning(this, "EPUB Studio", err);
            return;
        }
        book_ = std::move(next);
        coverChanged_ = false;
        pendingCover_.clear();
        pendingCoverMime_.clear();
        lastSaved_.clear();
        saveBtn_->setEnabled(true);
        revealBtn_->setEnabled(false);
        chapPreview_->clear();
        mainStack_->setCurrentIndex(1);

        bannerTitle_->setText(book_.title.isEmpty() ? QFileInfo(path).completeBaseName() : book_.title);
        bannerTitle_->setToolTip(bannerTitle_->text().toHtmlEscaped());
        bannerMeta_->setText(QString("%1  ·  %2  ·  %3 %4  ·  %5 %6  ·  %7")
                                 .arg(book_.creator.isEmpty() ? "—" : book_.creator,
                                      book_.language.isEmpty() ? "—" : book_.language.toUpper(),
                                      QString::number(book_.chapters.size()),
                                      pt::tr("розділів", "chapters"),
                                      QString::number(book_.totalWords),
                                      pt::tr("слів", "words"),
                                      pt::formatBytes(QFileInfo(path).size())));
        refreshCoverDisplay(book_.coverImg, book_.coverMime);

        titleEd_->setText(book_.title);
        authorEd_->setText(book_.creator);
        langEd_->setText(book_.language);
        pubEd_->setText(book_.publisher);
        idEd_->setText(book_.identifier);
        savedMetadata_ = metadataValues();

        chapList_->clear();
        for (int i = 0; i < book_.chapters.size(); ++i) {
            const auto &c = book_.chapters[i];
            const QString label = pt::tr("%1. %2  (слів: %3)", "%1. %2  (%3 words)")
                                      .arg(QString::number(i + 1), c.title, QString::number(c.words));
            auto *item = new QListWidgetItem(label, chapList_);
            item->setToolTip(label.toHtmlEscaped());
        }
        chapPreview_->setPlaceholderText(book_.chapters.isEmpty()
            ? pt::tr("У книзі немає розділів HTML.", "No HTML chapters in this book.")
            : pt::tr("У цьому розділі немає тексту.", "This chapter has no text."));
        if (!book_.chapters.isEmpty()) chapList_->setCurrentRow(0);

        runAudit();
        statusLbl_->setText(pt::tr("Відкрито: ", "Opened: ") + QFileInfo(path).fileName());
    }

    void refreshCoverDisplay(const QImage &img, const QString &mime) {
        extractBtn_->setEnabled(!img.isNull());
        if (img.isNull()) {
            bannerCover_->setPixmap(QIcon::fromTheme("application-epub+zip").pixmap(42, 42));
            bigCover_->setPixmap(QPixmap());
            bigCover_->setText(pt::tr("Обкладинка відсутня", "No cover found"));
            coverInfo_->setText("—");
        } else {
            bannerCover_->setPixmap(QPixmap::fromImage(img).scaled(52, 74, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            bigCover_->setText(QString());
            bigCover_->setPixmap(QPixmap::fromImage(img).scaled(220, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            coverInfo_->setText(QString("%1×%2 · %3").arg(img.width()).arg(img.height()).arg(mime.isEmpty() ? "image" : mime));
        }
    }

    void extractCover() {
        if (!book_.valid || book_.coverImg.isNull()) {
            QMessageBox::information(this, "EPUB Studio", pt::tr("У цій книзі немає обкладинки.", "This book has no cover image."));
            return;
        }
        const QFileInfo fi(book_.filePath);
        const QString suggested = fi.dir().filePath(fi.completeBaseName() + "-cover.png");
        const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Зберегти обкладинку", "Extract Cover"),
                                                         suggested, "PNG (*.png);;JPEG (*.jpg)");
        if (dst.isEmpty()) return;
        QString err;
        if (!checkCopyDestination(book_.filePath, dst, err)) {
            QMessageBox::warning(this, "EPUB Studio", err);
            return;
        }
        QSaveFile out(dst);
        const auto format = QFileInfo(dst).suffix().toLatin1();
        if (!out.open(QIODevice::WriteOnly) || !book_.coverImg.save(&out, format.constData()) || !out.commit()) {
            QMessageBox::warning(this, "EPUB Studio", pt::tr("Не вдалося зберегти обкладинку у: %1", "Failed to save cover to: %1").arg(dst));
            return;
        }
        statusLbl_->setText(pt::tr("Обкладинку збережено: ", "Saved cover: ") + dst);
    }

    void replaceCover() {
        if (!book_.valid) return;
        const QString p = QFileDialog::getOpenFileName(this, pt::tr("Нова обкладинка", "Choose New Cover"), {},
                                                       pt::tr("Зображення (*.png *.jpg *.jpeg *.webp)", "Images (*.png *.jpg *.jpeg *.webp)"));
        if (p.isEmpty()) return;
        QImageReader reader(p);
        reader.setAutoTransform(true);
        const QImage ni = reader.read();
        if (ni.isNull()) {
            QMessageBox::warning(this, "EPUB Studio",
                                 pt::tr("Не вдалося прочитати зображення: %1", "Could not decode image: %1").arg(reader.errorString()));
            return;
        }
        QByteArray encoded;
        QString encodedMime;
        if (!encodeCoverImage(ni, book_.coverMime, encoded, encodedMime)) {
            QMessageBox::warning(this, "EPUB Studio", pt::tr("Не вдалося закодувати нову обкладинку.", "Failed to encode replacement cover."));
            return;
        }
        pendingCover_ = encoded;
        pendingCoverMime_ = encodedMime;
        coverChanged_ = true;
        // Extract must use the displayed cover, including one added to a coverless book.
        book_.coverImg = ni;
        refreshCoverDisplay(book_.coverImg, pendingCoverMime_);
        statusLbl_->setText(pt::tr("Нову обкладинку підготовлено — натисніть «Зберегти копію».",
                                   "New cover staged — click Save Copy to write EPUB."));
    }

    void runAudit() {
        auditTable_->setRowCount(0);
        enum Result { Pass, Warn, Fail, Info };
        auto addRow = [&](Result result, const QString &check, const QString &detail) {
            const int r = auditTable_->rowCount();
            auditTable_->insertRow(r);
            const QString status = result == Pass ? pt::tr("Гаразд", "Pass")
                                 : result == Warn ? pt::tr("Увага", "Warning")
                                 : result == Fail ? pt::tr("Помилка", "Failed") : pt::tr("Довідка", "Info");
            const auto icon = result == Pass ? "dialog-ok-apply" : result == Warn ? "dialog-warning"
                            : result == Fail ? "dialog-error" : "dialog-information";
            auditTable_->setItem(r, 0, new QTableWidgetItem(QIcon::fromTheme(icon), status));
            auditTable_->setItem(r, 1, new QTableWidgetItem(check));
            auto *details = new QTableWidgetItem(detail);
            details->setToolTip(detail.toHtmlEscaped());
            auditTable_->setItem(r, 2, details);
        };

        KZip zip(book_.filePath);
        if (!zip.open(QIODevice::ReadOnly) || !zip.directory()) {
            addRow(Fail, "EPUB", pt::tr("Не вдалося прочитати вихідний EPUB.", "Failed to read source EPUB."));
            return;
        }
        const auto *root = zip.directory();

        const QByteArray mt = readZipEntry(root, "mimetype");
        addRow(mt == "application/epub+zip" ? Pass : Warn,
               "mimetype", mt == "application/epub+zip" ? "application/epub+zip"
                   : pt::tr("Знайдено: %1", "Found: %1").arg(QString::fromLatin1(mt.left(100))));

        int missingManifest = 0;
        for (const QString &href : book_.manifestHrefs) if (!root->entry(href)) ++missingManifest;
        addRow(missingManifest == 0 ? Pass : Fail,
               pt::tr("Файли маніфесту", "Manifest integrity"),
               missingManifest == 0 ? pt::tr("Усі %1 файлів присутні", "All %1 files present").arg(book_.manifestHrefs.size())
                                    : pt::tr("Відсутніх файлів: %1", "%1 missing file(s)").arg(missingManifest));

        addRow(!book_.coverImg.isNull() ? Pass : Warn,
               pt::tr("Обкладинка", "Cover image"),
               !book_.coverImg.isNull() ? QString("%1 (%2×%3)").arg(book_.coverPath, QString::number(book_.coverImg.width()), QString::number(book_.coverImg.height()))
                                        : pt::tr("Не знайдено", "Missing cover"));

        int rusChars = 0, dblSpaces = 0, latinMix = 0;
        static const QRegularExpression rusRe(QStringLiteral("[ыэъёЫЭЪЁ]"));
        static const QRegularExpression mixRe(QStringLiteral("[А-Яа-яІіЇїЄєҐґ][A-Za-z]|[A-Za-z][А-Яа-яІіЇїЄєҐґ]"));
        for (const auto &ch : book_.chapters) {
            rusChars += ch.plainText.count(rusRe);
            dblSpaces += ch.plainText.count("  ");
            latinMix += ch.plainText.count(mixRe);
        }
        addRow(rusChars == 0 ? Pass : Warn,
               pt::tr("Український аудит (ы/э/ъ/ё)", "Ukrainian Audit (non-UA Cyrillic)"),
               rusChars == 0 ? pt::tr("Чисто (0 сторонніх літер)", "Clean (0 stray chars)")
                             : pt::tr("Знайдено %1 сторонніх літер", "Found %1 stray chars").arg(rusChars));
        addRow(latinMix == 0 ? Pass : Warn,
               pt::tr("Змішування латиниці/кирилиці", "Latin/Cyrillic homoglyphs"),
               latinMix == 0 ? pt::tr("Чисто", "Clean") : pt::tr("Підозрілих слів: %1", "%1 mixed words").arg(latinMix));
        addRow(dblSpaces < 20 ? Pass : Info,
               pt::tr("Подвійні пробіли", "Double spaces"), QString::number(dblSpaces));
    }

    bool saveChangesCopy() {
        if (!book_.valid) return false;
        const QFileInfo fi(book_.filePath);
        const QString suggested = fi.dir().filePath(fi.completeBaseName() + "-edited.epub");
        const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Зберегти копію EPUB", "Save Edited EPUB Copy"),
                                                         suggested, "EPUB (*.epub)");
        if (dst.isEmpty()) return false;
        QString err;
        if (!checkCopyDestination(book_.filePath, dst, err)) {
            QMessageBox::warning(this, "EPUB Studio", err);
            return false;
        }
        KZip src(book_.filePath);
        if (!src.open(QIODevice::ReadOnly) || !src.directory()) {
            QMessageBox::warning(this, "EPUB Studio", pt::tr("Не вдалося прочитати вихідний EPUB.", "Failed to read source EPUB."));
            return false;
        }
        if (readZipEntry(src.directory(), book_.opfPath) != book_.opfData) {
            QMessageBox::warning(this, "EPUB Studio",
                pt::tr("Метадані вихідної книги змінено. Збереження скасовано, щоб не змішувати різні версії книги.",
                       "The original book’s metadata changed. Saving was canceled to avoid mixing book versions."));
            return false;
        }
        QDomDocument doc = book_.opfDoc.cloneNode(true).toDocument();
        const auto metaNodes = elementsByLocalName(doc, kOpfNs, "metadata");
        if (metaNodes.isEmpty()) {
            QMessageBox::warning(this, "EPUB Studio", pt::tr("Відсутній розділ метаданих OPF.", "Missing OPF metadata section."));
            return false;
        }
        QDomElement metaEl = metaNodes.first();

        bool opfChanged = false;
        auto setDc = [&](const QString &tag, const QString &val) {
            const auto nodes = elementsByLocalName(doc, kDcNs, tag);
            if (val == (nodes.isEmpty() ? QString() : nodes.first().text().trimmed())) return;
            opfChanged = true;
            if (!nodes.isEmpty()) {
                auto el = nodes.first();
                while (el.hasChildNodes()) el.removeChild(el.firstChild());
                el.appendChild(doc.createTextNode(val));
            } else if (!val.isEmpty()) {
                auto el = doc.createElementNS(kDcNs, "dc:" + tag);
                el.appendChild(doc.createTextNode(val));
                metaEl.appendChild(el);
            }
        };
        setDc("title", titleEd_->text().trimmed());
        setDc("creator", authorEd_->text().trimmed());
        setDc("language", langEd_->text().trimmed());
        setDc("publisher", pubEd_->text().trimmed());
        setDc("identifier", idEd_->text().trimmed());

        QHash<QString, QByteArray> overrides;
        if (!pendingCover_.isEmpty()) {
            if (!book_.coverPath.isEmpty()) {
                overrides[book_.coverPath] = pendingCover_;
                if (!pendingCoverMime_.isEmpty() && pendingCoverMime_ != book_.coverMime && !book_.coverItemId.isEmpty()) {
                    for (auto el : elementsByLocalName(doc, kOpfNs, "item")) {
                        if (el.attribute("id") == book_.coverItemId) {
                            el.setAttribute("media-type", pendingCoverMime_);
                            opfChanged = true;
                            break;
                        }
                    }
                }
            } else {
                const auto manNodes = elementsByLocalName(doc, kOpfNs, "manifest");
                if (manNodes.isEmpty()) {
                    QMessageBox::warning(this, "EPUB Studio", pt::tr("Відсутній маніфест OPF.", "Missing OPF manifest."));
                    return false;
                }
                QSet<QString> usedIds;
                const auto collectIds = [&](auto &&visit, const QDomElement &el) -> void {
                    if (el.hasAttribute("id")) usedIds.insert(el.attribute("id"));
                    for (auto child = el.firstChildElement(); !child.isNull(); child = child.nextSiblingElement())
                        visit(visit, child);
                };
                collectIds(collectIds, doc.documentElement());
                QString coverId = "pt-cover-image";
                for (int n = 1; usedIds.contains(coverId); ++n)
                    coverId = "pt-cover-image-" + QString::number(n);

                // Both unlisted ZIP entries and manifest references to missing files reserve names.
                const QString suffix = pendingCoverMime_ == "image/png" ? ".png" : ".jpg";
                QString hrefName = "pt-cover" + suffix;
                QString coverFull = resolveRel(book_.opfPath, hrefName);
                for (int n = 1; src.directory()->entry(coverFull) || book_.manifestHrefs.contains(coverFull); ++n) {
                    hrefName = "pt-cover-" + QString::number(n) + suffix;
                    coverFull = resolveRel(book_.opfPath, hrefName);
                }
                QDomElement manEl = manNodes.first();
                auto itemEl = doc.createElementNS(kOpfNs, "item");
                itemEl.setAttribute("id", coverId);
                itemEl.setAttribute("href", hrefName);
                itemEl.setAttribute("media-type", pendingCoverMime_);
                itemEl.setAttribute("properties", "cover-image");
                manEl.appendChild(itemEl);

                bool hasCoverMeta = false;
                for (auto el : elementsByLocalName(doc, kOpfNs, "meta")) {
                    if (el.attribute("name") != "cover") continue;
                    el.setAttribute("content", coverId);
                    hasCoverMeta = true;
                }
                if (!hasCoverMeta) {
                    auto covMeta = doc.createElementNS(kOpfNs, "meta");
                    covMeta.setAttribute("name", "cover");
                    covMeta.setAttribute("content", coverId);
                    metaEl.appendChild(covMeta);
                }
                overrides[coverFull] = pendingCover_;
                opfChanged = true;
            }
        }
        if (opfChanged) overrides[book_.opfPath] = doc.toByteArray(2);

        if (!rewriteEpub(src.directory(), book_.filePath, dst, overrides, err)) {
            QMessageBox::warning(this, "EPUB Studio", err);
            return false;
        }
        // Keep the cover payload for later copies, which still start from the original.
        coverChanged_ = false;
        savedMetadata_ = metadataValues();
        lastSaved_ = dst;
        revealBtn_->setEnabled(true);
        statusLbl_->setText(pt::tr("Збережено копію: ", "Saved copy: ") + dst);
        return true;
    }

public:
    EpubStudio(const QString &initialFile, int initialTab, const QString &initialAction) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("Студія книг EPUB · KDE PowerToys", "EPUB Book Studio · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("application-epub+zip"));
        resize(1020, 660);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(10);

        auto *openBtn = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Відкрити EPUB…", "Open EPUB…"));
        openBtn->setShortcut(QKeySequence::Open);
        saveBtn_ = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("Зберегти копію…", "Save Copy…"));
        saveBtn_->setProperty("ptPrimary", true);
        saveBtn_->setShortcut(QKeySequence::Save);
        saveBtn_->setEnabled(false);
        root->addWidget(pt::makeHeader(
            "application-epub+zip",
            pt::tr("Студія книг EPUB", "EPUB Book Studio"),
            pt::tr("Зміни обкладинки й метаданих зберігаються в окремій копії.",
                   "Cover and metadata edits are saved to a separate copy."),
            {openBtn, saveBtn_}));

        mainStack_ = new QStackedWidget;
        auto *drop = new pt::DropArea(
            "application-epub+zip",
            pt::tr("Перетягніть книгу .epub сюди", "Drop an .epub book here"),
            pt::tr("Оригінальний файл ніколи не перезаписується — зміни зберігаються в окрему копію.",
                   "Originals are never overwritten — all edits are saved cleanly to a separate copy."));
        drop->onDropped = [this](const QStringList &ps) { if (!ps.isEmpty()) openBook(ps.first()); };
        drop->onClicked = [this] { openBook(QFileDialog::getOpenFileName(this, "EPUB", {}, "EPUB (*.epub)")); };
        mainStack_->addWidget(drop);

        auto *work = new QWidget;
        auto *wl = new QVBoxLayout(work);
        wl->setContentsMargins(0, 0, 0, 0);
        wl->setSpacing(10);

        auto *bCard = pt::makeCard();
        auto *bl = new QHBoxLayout(bCard);
        bl->setContentsMargins(12, 10, 12, 10);
        bl->setSpacing(14);
        bannerCover_ = new QLabel;
        bannerCover_->setFixedSize(56, 76);
        bannerCover_->setAlignment(Qt::AlignCenter);
        auto *bCol = new QVBoxLayout;
        bannerTitle_ = new QLabel;
        bannerTitle_->setProperty("ptSection", true);
        bannerTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        bannerTitle_->setTextFormat(Qt::PlainText);
        bannerMeta_ = new QLabel; bannerMeta_->setProperty("ptMuted", true); bannerMeta_->setWordWrap(true);
        bannerMeta_->setTextFormat(Qt::PlainText);
        bCol->addWidget(bannerTitle_); bCol->addWidget(bannerMeta_); bCol->addStretch();
        bl->addWidget(bannerCover_); bl->addLayout(bCol, 1);
        wl->addWidget(bCard);

        tabs_ = new QTabWidget;

        // Tab 0: Cover & Metadata
        auto *t0 = new QWidget;
        auto *l0 = new QHBoxLayout(t0);
        l0->setContentsMargins(16, 14, 16, 14);
        l0->setSpacing(18);

        auto *cCol = new QVBoxLayout;
        bigCover_ = new QLabel;
        bigCover_->setFixedSize(230, 330);
        bigCover_->setAlignment(Qt::AlignCenter);
        bigCover_->setProperty("ptSubtleCard", true);
        coverInfo_ = new QLabel; coverInfo_->setAlignment(Qt::AlignCenter); coverInfo_->setProperty("ptMuted", true);
        auto *cBtns = new QHBoxLayout;
        extractBtn_ = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("Витягти…", "Extract…"));
        auto *repCovBtn = new QPushButton(QIcon::fromTheme("image-x-generic"), pt::tr("Вибрати…", "Choose…"));
        cBtns->addWidget(extractBtn_); cBtns->addWidget(repCovBtn);
        cCol->addWidget(bigCover_); cCol->addWidget(coverInfo_); cCol->addLayout(cBtns); cCol->addStretch();
        l0->addLayout(cCol);

        auto *mForm = new QFormLayout;
        mForm->setSpacing(10);
        mForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
        titleEd_ = new QLineEdit; authorEd_ = new QLineEdit; langEd_ = new QLineEdit; pubEd_ = new QLineEdit; idEd_ = new QLineEdit;
        mForm->addRow(pt::tr("Назва книги:", "Title:"), titleEd_);
        mForm->addRow(pt::tr("Автор:", "Author:"), authorEd_);
        mForm->addRow(pt::tr("Мова (ISO):", "Language:"), langEd_);
        mForm->addRow(pt::tr("Видавництво:", "Publisher:"), pubEd_);
        mForm->addRow(pt::tr("ISBN / ID:", "Identifier:"), idEd_);
        l0->addLayout(mForm, 1);
        auto *metadataScroll = new QScrollArea;
        metadataScroll->setWidgetResizable(true);
        metadataScroll->setWidget(t0);
        metadataScroll->setFrameShape(QFrame::NoFrame);
        tabs_->addTab(metadataScroll, QIcon::fromTheme("image-x-generic"), pt::tr("Обкладинка й метадані", "Cover && Metadata"));

        // Tab 1: Chapters & Reader
        auto *t1 = new QWidget;
        auto *l1 = new QHBoxLayout(t1);
        l1->setContentsMargins(12, 12, 12, 12);
        auto *csplit = new QSplitter;
        csplit->setChildrenCollapsible(false);
        chapList_ = new QListWidget;
        chapList_->setAccessibleName(pt::tr("Розділи", "Chapters"));
        chapPreview_ = new QPlainTextEdit; chapPreview_->setReadOnly(true);
        chapPreview_->setAccessibleName(pt::tr("Текст розділу", "Chapter text"));
        csplit->addWidget(chapList_); csplit->addWidget(chapPreview_);
        csplit->setStretchFactor(0, 0); csplit->setStretchFactor(1, 1);
        l1->addWidget(csplit);
        tabs_->addTab(t1, QIcon::fromTheme("view-readermode"), pt::tr("Розділи й читання", "Chapters && Reader"));

        // Tab 2: Validate & Audit
        auto *t2 = new QWidget;
        auto *l2 = new QVBoxLayout(t2);
        l2->setContentsMargins(12, 12, 12, 12);
        auto *auditSource = new QLabel(pt::tr("Результати для оригіналу EPUB", "Results for the original EPUB"));
        auditSource->setProperty("ptMuted", true);
        l2->addWidget(auditSource);
        auditTable_ = new QTableWidget(0, 3);
        auditTable_->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        auditTable_->setAlternatingRowColors(true);
        auditTable_->setHorizontalHeaderLabels({pt::tr("Статус", "Status"), pt::tr("Перевірка", "Check"), pt::tr("Деталі", "Details")});
        auditTable_->verticalHeader()->setVisible(false);
        auditTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        auditTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        auditTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        auditTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
        l2->addWidget(auditTable_);
        tabs_->addTab(t2, QIcon::fromTheme("dialog-ok-apply"), pt::tr("Валідація й аудит", "Validate && Audit"));

        // Tab 3: Local Translator
        auto *t3 = new QWidget;
        auto *l3 = new QVBoxLayout(t3);
        l3->setContentsMargins(16, 16, 16, 16);
        l3->setSpacing(10);
        auto *trInfo = new QLabel(pt::tr("Відкриває оригінал EPUB у програмі epub-translator у новому вікні Konsole.",
                                         "Opens the original EPUB in epub-translator in a new Konsole window."));
        trInfo->setWordWrap(true);
        auto *trBtn = new QPushButton(QIcon::fromTheme("utilities-terminal"), pt::tr("Запустити переклад у Konsole", "Launch Translator in Konsole"));
        connect(trBtn, &QPushButton::clicked, this, [this] {
            if (!book_.valid) return;
            if (QStandardPaths::findExecutable("epub-translator").isEmpty()) {
                QMessageBox::warning(this, "EPUB Studio",
                                     pt::tr("Утиліту epub-translator не знайдено у PATH.", "epub-translator executable was not found in PATH."));
                return;
            }
            if (QStandardPaths::findExecutable("konsole").isEmpty() ||
                !QProcess::startDetached("konsole", {"--hold", "-e", "epub-translator", book_.filePath})) {
                QMessageBox::warning(this, "EPUB Studio",
                                     pt::tr("Не вдалося запустити Konsole.", "Failed to launch Konsole."));
            }
        });
        l3->addWidget(trInfo); l3->addWidget(trBtn, 0, Qt::AlignLeft); l3->addStretch();
        tabs_->addTab(t3, QIcon::fromTheme("applications-education-language"), pt::tr("Переклад", "Translate"));

        tabs_->setCurrentIndex(qBound(0, initialTab, tabs_->count() - 1));
        wl->addWidget(tabs_, 1);
        mainStack_->addWidget(work);
        root->addWidget(mainStack_, 1);

        auto *footer = new QHBoxLayout;
        statusLbl_ = new QLabel;
        statusLbl_->setProperty("ptMuted", true);
        statusLbl_->setTextFormat(Qt::PlainText);
        statusLbl_->setWordWrap(true);
        revealBtn_ = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати збережену копію", "Reveal Saved Copy"));
        revealBtn_->setEnabled(false);
        footer->addWidget(statusLbl_, 1); footer->addWidget(revealBtn_);
        root->addLayout(footer);

        connect(openBtn, &QPushButton::clicked, this, [this] {
            openBook(QFileDialog::getOpenFileName(this, "EPUB", {}, "EPUB (*.epub)"));
        });
        connect(saveBtn_, &QPushButton::clicked, this, &EpubStudio::saveChangesCopy);
        connect(revealBtn_, &QPushButton::clicked, this, [this] { pt::revealInDolphin(lastSaved_); });
        connect(chapList_, &QListWidget::currentRowChanged, this, [this](int r) {
            if (r >= 0 && r < book_.chapters.size()) chapPreview_->setPlainText(book_.chapters[r].plainText);
        });
        connect(extractBtn_, &QPushButton::clicked, this, &EpubStudio::extractCover);
        connect(repCovBtn, &QPushButton::clicked, this, &EpubStudio::replaceCover);

        if (!initialFile.isEmpty()) {
            openBook(initialFile);
            if (book_.valid) {
                if (initialAction == "extract") QTimer::singleShot(150, this, &EpubStudio::extractCover);
                else if (initialAction == "replace") QTimer::singleShot(150, this, &EpubStudio::replaceCover);
                else if (initialAction == "edit") titleEd_->setFocus();
            }
        }
    }

protected:
    void closeEvent(QCloseEvent *e) override {
        if (confirmBookChanges()) e->accept();
        else e->ignore();
    }
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override {
        for (const QUrl &u : e->mimeData()->urls()) {
            if (u.isLocalFile() && u.toLocalFile().endsWith(".epub", Qt::CaseInsensitive)) {
                openBook(u.toLocalFile());
                break;
            }
        }
        e->acceptProposedAction();
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-books");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    int tab = 0;
    QString action;
    QString file;
    bool endOfOpts = false;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (!endOfOpts && a == "--") { endOfOpts = true; continue; }
        if (!endOfOpts && (a == "--cover" || a == "--metadata" || a == "--edit")) {
            tab = 0;
            if (a == "--edit") action = "edit";
        } else if (!endOfOpts && a == "--extract") {
            tab = 0;
            action = "extract";
        } else if (!endOfOpts && a == "--replace") {
            tab = 0;
            action = "replace";
        } else if (!endOfOpts && (a == "--validate" || a == "--audit")) {
            tab = 2;
        } else if (!endOfOpts && a == "--translate") {
            tab = 3;
        } else if ((endOfOpts || !a.startsWith("--")) && file.isEmpty()) {
            file = a;
        }
    }

    EpubStudio w(file, tab, action);
    w.show();
    return app.exec();
}

#include "main.moc"
