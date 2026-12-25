#include <QtWidgets>
#include <QBuffer>
#include <QDomDocument>
#include <QImageReader>
#include <QRegularExpression>
#include <QUuid>
#include <KZip>
#include <cerrno>
#include <cstring>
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
    const auto opfData = readZipEntry(root, info.opfPath);
    if (opfData.isEmpty() || !info.opfDoc.setContent(opfData, QDomDocument::ParseOption::UseNamespaceProcessing)) {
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

bool rewriteEpub(const QString &srcPath, const QString &dstPath, const QHash<QString, QByteArray> &overrides, QString &err) {
    KZip src(srcPath);
    if (!src.open(QIODevice::ReadOnly)) { err = src.errorString(); return false; }
    const auto *srcRoot = src.directory();
    if (!srcRoot) { err = pt::tr("Пошкоджений вихідний EPUB", "Corrupted source EPUB"); return false; }

    QFileInfo dstFi(dstPath);
    const QString tmpDst = dstFi.dir().filePath(".pt-epub-tmp-" + QUuid::createUuid().toString(QUuid::Id128).left(8) + ".epub");

    {
        KZip dst(tmpDst);
        if (!dst.open(QIODevice::WriteOnly)) { err = dst.errorString(); return false; }

        // EPUB OCF spec: mimetype MUST be the first entry, stored uncompressed, with NO ZIP extra fields
        dst.setCompression(KZip::NoCompression);
        dst.setExtraField(KZip::NoExtraField);
        if (!dst.writeFile("mimetype", QByteArray("application/epub+zip"))) {
            err = dst.errorString();
            dst.close();
            QFile::remove(tmpDst);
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
                if (!entry) continue;
                const QString rel = normalizeZipPath(prefix.isEmpty() ? name : (prefix + "/" + name));
                if (entry->isDirectory()) {
                    copyDir(static_cast<const KArchiveDirectory *>(entry), rel);
                } else if (rel != "mimetype") {
                    const QByteArray payload = overrides.contains(rel)
                                                   ? overrides.value(rel)
                                                   : static_cast<const KArchiveFile *>(entry)->data();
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

        if (!ok || !dst.close()) {
            if (err.isEmpty()) err = dst.errorString();
            QFile::remove(tmpDst);
            return false;
        }
    }
    src.close();

    QFile::setPermissions(tmpDst, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    if (::rename(QFile::encodeName(tmpDst).constData(), QFile::encodeName(dstPath).constData()) != 0) {
        err = pt::tr("Не вдалося зберегти EPUB: %1", "Failed to finalize EPUB: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        QFile::remove(tmpDst);
        return false;
    }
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

    QStackedWidget *mainStack_ = nullptr;
    QLabel *bannerCover_ = nullptr, *bannerTitle_ = nullptr, *bannerMeta_ = nullptr;
    QLabel *bigCover_ = nullptr, *coverInfo_ = nullptr, *statusLbl_ = nullptr;
    QLineEdit *titleEd_ = nullptr, *authorEd_ = nullptr, *langEd_ = nullptr, *pubEd_ = nullptr, *idEd_ = nullptr;
    QListWidget *chapList_ = nullptr;
    QPlainTextEdit *chapPreview_ = nullptr;
    QTableWidget *auditTable_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QPushButton *revealBtn_ = nullptr;

    void openBook(const QString &path) {
        if (path.isEmpty() || !QFileInfo::exists(path)) return;
        QString err;
        if (!loadEpub(path, book_, err)) {
            QMessageBox::warning(this, "EPUB Studio", err);
            return;
        }
        pendingCover_.clear();
        pendingCoverMime_.clear();
        lastSaved_.clear();
        revealBtn_->setEnabled(false);
        chapPreview_->clear();
        mainStack_->setCurrentIndex(1);

        bannerTitle_->setText(book_.title.isEmpty() ? QFileInfo(path).completeBaseName() : book_.title);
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

        chapList_->clear();
        for (int i = 0; i < book_.chapters.size(); ++i) {
            const auto &c = book_.chapters[i];
            chapList_->addItem(QString("%1. %2  (%3 w)").arg(QString::number(i + 1), c.title, QString::number(c.words)));
        }
        if (!book_.chapters.isEmpty()) chapList_->setCurrentRow(0);

        runAudit();
        statusLbl_->setText(pt::tr("Відкрито: ", "Opened: ") + QFileInfo(path).fileName());
    }

    void refreshCoverDisplay(const QImage &img, const QString &mime) {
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
        if (!book_.coverImg.save(dst)) {
            QMessageBox::warning(this, "EPUB Studio", pt::tr("Не вдалося зберегти обкладинку у: %1", "Failed to save cover to: %1").arg(dst));
            return;
        }
        statusLbl_->setText(pt::tr("Обкладинку збережено: ", "Saved cover: ") + dst);
    }

    void replaceCover() {
        if (!book_.valid) return;
        const QString p = QFileDialog::getOpenFileName(this, pt::tr("Нова обкладинка", "Choose New Cover"), {}, "Images (*.png *.jpg *.jpeg *.webp)");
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
        refreshCoverDisplay(ni, pendingCoverMime_);
        statusLbl_->setText(pt::tr("Нову обкладинку підготовлено — натисніть «Зберегти копію».",
                                   "New cover staged — click Save Copy to write EPUB."));
    }

    void runAudit() {
        auditTable_->setRowCount(0);
        auto addRow = [&](const QString &status, const QColor &col, const QString &check, const QString &detail) {
            const int r = auditTable_->rowCount();
            auditTable_->insertRow(r);
            auto *s = new QTableWidgetItem(status);
            s->setForeground(col);
            QFont bf = s->font(); bf.setBold(true); s->setFont(bf);
            auditTable_->setItem(r, 0, s);
            auditTable_->setItem(r, 1, new QTableWidgetItem(check));
            auditTable_->setItem(r, 2, new QTableWidgetItem(detail));
        };

        KZip zip(book_.filePath);
        if (!zip.open(QIODevice::ReadOnly)) return;
        const auto *root = zip.directory();
        if (!root) return;

        const QByteArray mt = readZipEntry(root, "mimetype");
        addRow(mt == "application/epub+zip" ? "PASS" : "WARN", mt == "application/epub+zip" ? QColor("#2ecc71") : QColor("#f39c12"),
               "mimetype", mt == "application/epub+zip" ? "application/epub+zip" : QString("Found: %1").arg(QString::fromLatin1(mt)));

        int missingManifest = 0;
        for (const QString &href : book_.manifestHrefs) if (!root->entry(href)) ++missingManifest;
        addRow(missingManifest == 0 ? "PASS" : "FAIL", missingManifest == 0 ? QColor("#2ecc71") : QColor("#e74c3c"),
               pt::tr("Файли маніфесту", "Manifest integrity"),
               missingManifest == 0 ? pt::tr("Усі %1 файлів присутні", "All %1 files present").arg(book_.manifestHrefs.size())
                                    : pt::tr("Відсутніх файлів: %1", "%1 missing file(s)").arg(missingManifest));

        addRow(!book_.coverImg.isNull() ? "PASS" : "WARN", !book_.coverImg.isNull() ? QColor("#2ecc71") : QColor("#f39c12"),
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
        addRow(rusChars == 0 ? "PASS" : "WARN", rusChars == 0 ? QColor("#2ecc71") : QColor("#f39c12"),
               pt::tr("Український аудит (ы/э/ъ/ё)", "Ukrainian Audit (non-UA Cyrillic)"),
               rusChars == 0 ? pt::tr("Чисто (0 сторонніх літер)", "Clean (0 stray chars)")
                             : pt::tr("Знайдено %1 сторонніх літер", "Found %1 stray chars").arg(rusChars));
        addRow(latinMix == 0 ? "PASS" : "WARN", latinMix == 0 ? QColor("#2ecc71") : QColor("#f39c12"),
               pt::tr("Змішування латиниці/кирилиці", "Latin/Cyrillic homoglyphs"),
               latinMix == 0 ? pt::tr("Чисто", "Clean") : pt::tr("Підозрілих слів: %1", "%1 mixed words").arg(latinMix));
        addRow(dblSpaces < 20 ? "PASS" : "INFO", QColor("#3daee9"),
               pt::tr("Подвійні пробіли", "Double spaces"), QString::number(dblSpaces));
    }

    void saveChangesCopy() {
        if (!book_.valid) return;
        QDomDocument doc = book_.opfDoc.cloneNode(true).toDocument();
        const auto metaNodes = elementsByLocalName(doc, kOpfNs, "metadata");
        QDomElement metaEl = metaNodes.isEmpty() ? QDomElement() : metaNodes.first();

        auto setDc = [&](const QString &tag, const QString &val) {
            const auto nodes = elementsByLocalName(doc, kDcNs, tag);
            if (!nodes.isEmpty()) {
                auto el = nodes.first();
                while (el.hasChildNodes()) el.removeChild(el.firstChild());
                el.appendChild(doc.createTextNode(val));
            } else if (!val.isEmpty() && !metaEl.isNull()) {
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
                            break;
                        }
                    }
                }
            } else {
                const QString hrefName = (pendingCoverMime_ == "image/png") ? "pt-cover.png" : "pt-cover.jpg";
                const QString coverFull = resolveRel(book_.opfPath, hrefName);
                const auto manNodes = elementsByLocalName(doc, kOpfNs, "manifest");
                if (!manNodes.isEmpty()) {
                    QDomElement manEl = manNodes.first();
                    auto itemEl = doc.createElementNS(manEl.namespaceURI().isEmpty() ? kOpfNs : manEl.namespaceURI(), "item");
                    itemEl.setAttribute("id", "pt-cover-image");
                    itemEl.setAttribute("href", hrefName);
                    itemEl.setAttribute("media-type", pendingCoverMime_.isEmpty() ? "image/png" : pendingCoverMime_);
                    itemEl.setAttribute("properties", "cover-image");
                    manEl.appendChild(itemEl);
                }
                if (!metaEl.isNull()) {
                    auto covMeta = doc.createElementNS(metaEl.namespaceURI().isEmpty() ? kOpfNs : metaEl.namespaceURI(), "meta");
                    covMeta.setAttribute("name", "cover");
                    covMeta.setAttribute("content", "pt-cover-image");
                    metaEl.appendChild(covMeta);
                }
                overrides[coverFull] = pendingCover_;
            }
        }
        overrides[book_.opfPath] = doc.toByteArray(2);

        QFileInfo fi(book_.filePath);
        const QString suggested = fi.dir().filePath(fi.completeBaseName() + "-edited.epub");
        const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Зберегти копію EPUB", "Save Edited EPUB Copy"),
                                                         suggested, "EPUB (*.epub)");
        if (dst.isEmpty()) return;
        QString err;
        if (!rewriteEpub(book_.filePath, dst, overrides, err)) {
            QMessageBox::warning(this, "EPUB Studio", err);
            return;
        }
        lastSaved_ = dst;
        revealBtn_->setEnabled(true);
        statusLbl_->setText(pt::tr("Збережено копію: ", "Saved copy: ") + dst);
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
        auto *saveBtn = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("Зберегти копію…", "Save Copy…"));
        saveBtn->setProperty("ptPrimary", true);
        root->addWidget(pt::makeHeader(
            "application-epub+zip",
            pt::tr("Студія книг EPUB", "EPUB Book Studio"),
            pt::tr("Обкладинка, метадані, перегляд розділів, валідація структури, український аудит і локальний переклад",
                   "Cover manager, metadata editor, chapter reader, EPUB structure validator, Ukrainian text audit & local translator"),
            {openBtn, saveBtn}));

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
        bannerTitle_ = new QLabel; QFont bf = bannerTitle_->font(); bf.setBold(true); bf.setPointSize(bf.pointSize() > 0 ? bf.pointSize() + 2 : 12); bannerTitle_->setFont(bf);
        bannerMeta_ = new QLabel; bannerMeta_->setProperty("ptMuted", true); bannerMeta_->setWordWrap(true);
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
        auto *extCovBtn = new QPushButton(QIcon::fromTheme("document-save"), pt::tr("Витягти", "Extract"));
        auto *repCovBtn = new QPushButton(QIcon::fromTheme("image-x-generic"), pt::tr("Замінити…", "Replace…"));
        cBtns->addWidget(extCovBtn); cBtns->addWidget(repCovBtn);
        cCol->addWidget(bigCover_); cCol->addWidget(coverInfo_); cCol->addLayout(cBtns); cCol->addStretch();
        l0->addLayout(cCol);

        auto *mForm = new QFormLayout;
        mForm->setSpacing(10);
        titleEd_ = new QLineEdit; authorEd_ = new QLineEdit; langEd_ = new QLineEdit; pubEd_ = new QLineEdit; idEd_ = new QLineEdit;
        mForm->addRow(pt::tr("Назва книги:", "Title:"), titleEd_);
        mForm->addRow(pt::tr("Автор:", "Author:"), authorEd_);
        mForm->addRow(pt::tr("Мова (ISO):", "Language:"), langEd_);
        mForm->addRow(pt::tr("Видавництво:", "Publisher:"), pubEd_);
        mForm->addRow(pt::tr("ISBN / ID:", "Identifier:"), idEd_);
        l0->addLayout(mForm, 1);
        tabs_->addTab(t0, QIcon::fromTheme("image-x-generic"), pt::tr("Обкладинка й метадані", "Cover && Metadata"));

        // Tab 1: Chapters & Reader
        auto *t1 = new QWidget;
        auto *l1 = new QHBoxLayout(t1);
        l1->setContentsMargins(12, 12, 12, 12);
        auto *csplit = new QSplitter;
        chapList_ = new QListWidget; chapList_->setMinimumWidth(230);
        chapPreview_ = new QPlainTextEdit; chapPreview_->setReadOnly(true);
        csplit->addWidget(chapList_); csplit->addWidget(chapPreview_);
        csplit->setStretchFactor(0, 0); csplit->setStretchFactor(1, 1);
        l1->addWidget(csplit);
        tabs_->addTab(t1, QIcon::fromTheme("view-readermode"), pt::tr("Розділи й читання", "Chapters && Reader"));

        // Tab 2: Validate & Audit
        auto *t2 = new QWidget;
        auto *l2 = new QVBoxLayout(t2);
        l2->setContentsMargins(12, 12, 12, 12);
        auditTable_ = new QTableWidget(0, 3);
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
        auto *trInfo = new QLabel(pt::tr("Запускає локальний консольний перекладач epub-translator у новому вікні Konsole.",
                                         "Launches local epub-translator inside a dedicated Konsole terminal session."));
        trInfo->setWordWrap(true);
        auto *trBtn = new QPushButton(QIcon::fromTheme("utilities-terminal"), pt::tr("Запустити переклад у Konsole", "Launch Translator in Konsole"));
        trBtn->setProperty("ptPrimary", true);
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
        statusLbl_ = new QLabel(pt::tr("Готово · перетягніть EPUB-файл сюди.", "Ready · drop an EPUB file here."));
        statusLbl_->setProperty("ptMuted", true);
        revealBtn_ = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати збережену копію", "Reveal Saved Copy"));
        revealBtn_->setEnabled(false);
        footer->addWidget(statusLbl_, 1); footer->addWidget(revealBtn_);
        root->addLayout(footer);

        connect(openBtn, &QPushButton::clicked, this, [this] {
            openBook(QFileDialog::getOpenFileName(this, "EPUB", {}, "EPUB (*.epub)"));
        });
        connect(saveBtn, &QPushButton::clicked, this, &EpubStudio::saveChangesCopy);
        connect(revealBtn_, &QPushButton::clicked, this, [this] { pt::revealInDolphin(lastSaved_); });
        connect(chapList_, &QListWidget::currentRowChanged, this, [this](int r) {
            if (r >= 0 && r < book_.chapters.size()) chapPreview_->setPlainText(book_.chapters[r].plainText);
        });
        connect(extCovBtn, &QPushButton::clicked, this, &EpubStudio::extractCover);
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
