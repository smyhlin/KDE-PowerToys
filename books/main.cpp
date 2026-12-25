#include <QtWidgets>
#include <QDomDocument>
#include <QRegularExpression>
#include <KZip>
#include "../ui_kit.h"

namespace {

struct ChapterInfo {
    QString path, title, plainText;
    int words = 0;
};

struct EpubInfo {
    bool valid = false;
    QString filePath, opfPath, coverPath, coverMime;
    QString title, creator, language, publisher, identifier, description;
    QImage coverImg;
    QStringList manifestHrefs, spineIds;
    QMap<QString, QString> idToPath, idToMime;
    QList<ChapterInfo> chapters;
    QDomDocument opfDoc;
    int totalWords = 0;
};

QString resolveRel(const QString &base, const QString &href) {
    const QString cleanHref = QUrl::fromPercentEncoding(href.section('#', 0, 0).section('?', 0, 0).toUtf8());
    const QString dir = QFileInfo(base).path();
    return QDir::cleanPath((dir == "." || dir.isEmpty()) ? cleanHref : (dir + "/" + cleanHref));
}

QByteArray readZipEntry(const KArchiveDirectory *root, const QString &path) {
    const auto *e = root ? root->entry(path) : nullptr;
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
    const auto contData = readZipEntry(root, "META-INF/container.xml");
    QDomDocument cont;
    if (contData.isEmpty() || !cont.setContent(contData, QDomDocument::ParseOption::UseNamespaceProcessing)) {
        err = pt::tr("Пошкоджений META-INF/container.xml", "Invalid META-INF/container.xml");
        return false;
    }
    const auto rf = cont.elementsByTagName("rootfile");
    if (rf.isEmpty()) { err = "Missing rootfile"; return false; }
    info.opfPath = rf.at(0).toElement().attribute("full-path");
    const auto opfData = readZipEntry(root, info.opfPath);
    if (opfData.isEmpty() || !info.opfDoc.setContent(opfData, QDomDocument::ParseOption::UseNamespaceProcessing)) {
        err = pt::tr("Не вдалося прочитати OPF", "Failed to parse OPF");
        return false;
    }
    auto firstText = [&](const QString &tag) {
        const auto nodes = info.opfDoc.elementsByTagNameNS("http://purl.org/dc/elements/1.1/", tag);
        return nodes.isEmpty() ? QString() : nodes.at(0).toElement().text().trimmed();
    };
    info.title = firstText("title");
    info.creator = firstText("creator");
    info.language = firstText("language");
    info.publisher = firstText("publisher");
    info.identifier = firstText("identifier");
    info.description = firstText("description");

    QString legacyCoverId = "cover";
    const auto metas = info.opfDoc.elementsByTagName("meta");
    for (int i = 0; i < metas.count(); ++i) {
        const auto el = metas.at(i).toElement();
        if (el.attribute("name") == "cover") legacyCoverId = el.attribute("content");
    }
    const auto items = info.opfDoc.elementsByTagName("item");
    for (int i = 0; i < items.count(); ++i) {
        const auto el = items.at(i).toElement();
        const QString id = el.attribute("id"), href = el.attribute("href"), mime = el.attribute("media-type");
        const QString full = resolveRel(info.opfPath, href);
        info.idToPath[id] = full;
        info.idToMime[id] = mime;
        info.manifestHrefs << full;
        if (mime.startsWith("image/") && el.attribute("properties").split(' ').contains("cover-image")) {
            info.coverPath = full; info.coverMime = mime;
        }
    }
    if (info.coverPath.isEmpty() && info.idToPath.contains(legacyCoverId) && info.idToMime[legacyCoverId].startsWith("image/")) {
        info.coverPath = info.idToPath[legacyCoverId]; info.coverMime = info.idToMime[legacyCoverId];
    }
    if (!info.coverPath.isEmpty()) {
        info.coverImg.loadFromData(readZipEntry(root, info.coverPath));
    }
    const auto refs = info.opfDoc.elementsByTagName("itemref");
    static const QRegularExpression wordRe(QStringLiteral("\\S+"));
    for (int i = 0; i < refs.count(); ++i) {
        const QString idref = refs.at(i).toElement().attribute("idref");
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
    KZip dst(dstPath);
    if (!dst.open(QIODevice::WriteOnly)) { err = dst.errorString(); return false; }
    dst.setCompression(KZip::NoCompression);
    dst.writeFile("mimetype", QByteArray("application/epub+zip"));
    dst.setCompression(KZip::DeflateCompression);
    std::function<void(const KArchiveDirectory *, const QString &)> copyDir = [&](const KArchiveDirectory *dir, const QString &prefix) {
        for (const auto &name : dir->entries()) {
            const auto *entry = dir->entry(name);
            const QString rel = prefix.isEmpty() ? name : (prefix + "/" + name);
            if (entry->isDirectory()) copyDir(static_cast<const KArchiveDirectory *>(entry), rel);
            else if (rel != "mimetype") {
                const QByteArray payload = overrides.contains(rel) ? overrides[rel] : static_cast<const KArchiveFile *>(entry)->data();
                dst.writeFile(rel, payload);
            }
        }
    };
    copyDir(src.directory(), {});
    if (!dst.close()) { err = dst.errorString(); return false; }
    return true;
}

class EpubStudio : public QWidget {
    Q_OBJECT
    EpubInfo book_;
    QByteArray pendingCover_;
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
        mainStack_->setCurrentIndex(1);

        bannerTitle_->setText(book_.title.isEmpty() ? QFileInfo(path).completeBaseName() : book_.title);
        bannerMeta_->setText(QString("%1  ·  %2  ·  %3 %4  ·  %5 %6  ·  %7")
                                 .arg(book_.creator.isEmpty() ? "—" : book_.creator,
                                      book_.language.isEmpty() ? "—" : book_.language.toUpper())
                                 .arg(book_.chapters.size()).arg(pt::tr("розділів", "chapters"))
                                 .arg(book_.totalWords).arg(pt::tr("слів", "words"))
                                 .arg(pt::formatBytes(QFileInfo(path).size())));
        refreshCoverDisplay(book_.coverImg);

        titleEd_->setText(book_.title);
        authorEd_->setText(book_.creator);
        langEd_->setText(book_.language);
        pubEd_->setText(book_.publisher);
        idEd_->setText(book_.identifier);

        chapList_->clear();
        for (int i = 0; i < book_.chapters.size(); ++i) {
            const auto &c = book_.chapters[i];
            chapList_->addItem(QString("%1. %2  (%3 w)").arg(i + 1).arg(c.title).arg(c.words));
        }
        if (!book_.chapters.isEmpty()) chapList_->setCurrentRow(0);

        runAudit();
        statusLbl_->setText(pt::tr("Відкрито: ", "Opened: ") + QFileInfo(path).fileName());
    }

    void refreshCoverDisplay(const QImage &img) {
        if (img.isNull()) {
            bannerCover_->setPixmap(QIcon::fromTheme("application-epub+zip").pixmap(42, 42));
            bigCover_->setText(pt::tr("Обкладинка відсутня", "No cover found"));
            coverInfo_->setText("—");
        } else {
            bannerCover_->setPixmap(QPixmap::fromImage(img).scaled(52, 74, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            bigCover_->setPixmap(QPixmap::fromImage(img).scaled(220, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            coverInfo_->setText(QString("%1×%2 · %3").arg(img.width()).arg(img.height()).arg(book_.coverMime));
        }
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
               !book_.coverImg.isNull() ? QString("%1 (%2×%3)").arg(book_.coverPath).arg(book_.coverImg.width()).arg(book_.coverImg.height())
                                        : pt::tr("Не знайдено", "Missing cover"));

        // Ukrainian text quality audit across all chapters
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
        auto setDc = [&](const QString &tag, const QString &val) {
            auto nodes = doc.elementsByTagNameNS("http://purl.org/dc/elements/1.1/", tag);
            if (!nodes.isEmpty()) {
                auto el = nodes.at(0).toElement();
                while (el.hasChildNodes()) el.removeChild(el.firstChild());
                el.appendChild(doc.createTextNode(val));
            }
        };
        setDc("title", titleEd_->text().trimmed());
        setDc("creator", authorEd_->text().trimmed());
        setDc("language", langEd_->text().trimmed());
        setDc("publisher", pubEd_->text().trimmed());
        setDc("identifier", idEd_->text().trimmed());

        QHash<QString, QByteArray> overrides;
        overrides[book_.opfPath] = doc.toByteArray(2);
        if (!pendingCover_.isEmpty() && !book_.coverPath.isEmpty()) {
            overrides[book_.coverPath] = pendingCover_;
        }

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
    EpubStudio(const QString &initialFile, int initialTab) {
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

        // Book Summary Banner
        auto *bCard = pt::makeCard();
        auto *bl = new QHBoxLayout(bCard);
        bl->setContentsMargins(12, 10, 12, 10);
        bl->setSpacing(14);
        bannerCover_ = new QLabel;
        bannerCover_->setFixedSize(56, 76);
        bannerCover_->setAlignment(Qt::AlignCenter);
        auto *bCol = new QVBoxLayout;
        bannerTitle_ = new QLabel; QFont bf = bannerTitle_->font(); bf.setBold(true); bf.setPointSize(bf.pointSize() + 2); bannerTitle_->setFont(bf);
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
            QProcess::startDetached("konsole", {"--hold", "-e", "epub-translator", book_.filePath});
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
        connect(extCovBtn, &QPushButton::clicked, this, [this] {
            if (book_.coverImg.isNull()) return;
            const QString dst = QFileDialog::getSaveFileName(this, pt::tr("Зберегти обкладинку", "Extract Cover"),
                                                             QFileInfo(book_.filePath).completeBaseName() + "-cover.png", "PNG (*.png);;JPEG (*.jpg)");
            if (!dst.isEmpty() && book_.coverImg.save(dst)) statusLbl_->setText(pt::tr("Обкладинку збережено: ", "Saved cover: ") + dst);
        });
        connect(repCovBtn, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getOpenFileName(this, pt::tr("Нова обкладинка", "Choose New Cover"), {}, "Images (*.png *.jpg *.jpeg *.webp)");
            if (p.isEmpty()) return;
            QFile f(p);
            if (f.open(QIODevice::ReadOnly)) {
                pendingCover_ = f.readAll();
                QImage ni; ni.loadFromData(pendingCover_);
                refreshCoverDisplay(ni);
                statusLbl_->setText(pt::tr("Нову обкладинку підготовлено — натисніть «Зберегти копію».", "New cover staged — click Save Copy to write EPUB."));
            }
        });

        if (!initialFile.isEmpty()) openBook(initialFile);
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
    QString file;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == "--cover" || a == "--metadata") tab = 0;
        else if (a == "--validate" || a == "--audit") tab = 2;
        else if (a == "--translate") tab = 3;
        else if (!a.startsWith("--") && file.isEmpty()) file = a;
    }

    EpubStudio w(file, tab);
    w.show();
    return app.exec();
}

#include "main.moc"
