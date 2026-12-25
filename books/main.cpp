#include <QtWidgets>
#include <QDomDocument>
#include <QRegularExpression>
#include <KZip>
#include "../theme_i18n.h"

namespace {

struct EpubInfo {
    QString opfPath, coverPath, coverMime;
    QString title, creator, language, publisher, identifier;
    QStringList manifestHrefs, xhtmlPaths, spineIds;
    QMap<QString, QString> idToPath, idToMime;
    QDomDocument opfDoc;
};

QString resolveRel(const QString &base, const QString &href) {
    const QString cleanHref = QUrl::fromPercentEncoding(href.section('#', 0, 0).section('?', 0, 0).toUtf8());
    const QString dir = QFileInfo(base).path();
    const QString joined = (dir == "." || dir.isEmpty()) ? cleanHref : (dir + "/" + cleanHref);
    return QDir::cleanPath(joined);
}

QByteArray readZipEntry(const KArchiveDirectory *root, const QString &path) {
    const auto *e = root->entry(path);
    if (!e || !e->isFile()) return {};
    return static_cast<const KArchiveFile *>(e)->data();
}

bool loadEpub(const QString &filePath, EpubInfo &info, QString &err) {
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
        err = pt::tr("Не вдалося прочитати OPF: ", "Failed to parse OPF: ") + info.opfPath;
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

    QString legacyCoverId = "cover";
    const auto metas = info.opfDoc.elementsByTagName("meta");
    for (int i = 0; i < metas.count(); ++i) {
        const auto el = metas.at(i).toElement();
        if (el.attribute("name") == "cover") legacyCoverId = el.attribute("content");
    }

    const auto items = info.opfDoc.elementsByTagName("item");
    for (int i = 0; i < items.count(); ++i) {
        const auto el = items.at(i).toElement();
        const QString id = el.attribute("id");
        const QString href = el.attribute("href");
        const QString mime = el.attribute("media-type");
        const QString full = resolveRel(info.opfPath, href);
        info.idToPath[id] = full;
        info.idToMime[id] = mime;
        info.manifestHrefs << full;
        if (mime == "application/xhtml+xml") info.xhtmlPaths << full;
        if (mime.startsWith("image/") && el.attribute("properties").split(' ').contains("cover-image")) {
            info.coverPath = full;
            info.coverMime = mime;
        }
    }
    if (info.coverPath.isEmpty() && info.idToPath.contains(legacyCoverId) && info.idToMime[legacyCoverId].startsWith("image/")) {
        info.coverPath = info.idToPath[legacyCoverId];
        info.coverMime = info.idToMime[legacyCoverId];
    }
    const auto refs = info.opfDoc.elementsByTagName("itemref");
    for (int i = 0; i < refs.count(); ++i) info.spineIds << refs.at(i).toElement().attribute("idref");
    return true;
}

bool rewriteEpub(const QString &srcPath, const QString &dstPath, const QString &replaceEntry, const QByteArray &newData, QString &err) {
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
            if (entry->isDirectory()) {
                copyDir(static_cast<const KArchiveDirectory *>(entry), rel);
            } else {
                if (rel == "mimetype") continue;
                const QByteArray payload = (rel == replaceEntry) ? newData : static_cast<const KArchiveFile *>(entry)->data();
                dst.writeFile(rel, payload);
            }
        }
    };
    copyDir(src.directory(), {});
    if (!dst.close()) { err = dst.errorString(); return false; }
    return true;
}

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyTheme(app);
    QStringList args = app.arguments().mid(1);
    QString initAction;
    if (!args.isEmpty() && args.first().startsWith("--")) initAction = args.takeFirst().mid(2);

    QWidget win;
    win.setWindowTitle(pt::tr("Інструменти EPUB · KDE PowerToys", "EPUB Tools · KDE PowerToys"));
    win.resize(640, 440);
    auto *lay = new QVBoxLayout(&win);
    lay->setContentsMargins(16, 14, 16, 14);
    lay->setSpacing(10);

    auto *srcEdit = new QLineEdit(args.value(0));
    auto *browse = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Вибрати EPUB…", "Choose EPUB…"));
    auto *top = new QHBoxLayout;
    top->addWidget(srcEdit, 1);
    top->addWidget(browse);
    lay->addLayout(top);

    auto *grid = new QGridLayout;
    auto *bExtract = new QPushButton(pt::tr("Витягти обкладинку…", "Extract Cover…"));
    auto *bReplace = new QPushButton(pt::tr("Замінити обкладинку…", "Replace Cover…"));
    auto *bMeta = new QPushButton(pt::tr("Метадані…", "Edit Metadata…"));
    auto *bVal = new QPushButton(pt::tr("Перевірити структуру", "Validate Structure"));
    auto *bAudit = new QPushButton(pt::tr("Аудит українського тексту", "Ukrainian Text Audit"));
    auto *bTrans = new QPushButton(pt::tr("Перекласти локально…", "Local Translate…"));
    grid->addWidget(bExtract, 0, 0); grid->addWidget(bReplace, 0, 1);
    grid->addWidget(bMeta, 1, 0);    grid->addWidget(bVal, 1, 1);
    grid->addWidget(bAudit, 2, 0);   grid->addWidget(bTrans, 2, 1);
    lay->addLayout(grid);

    auto *report = new QPlainTextEdit;
    report->setReadOnly(true);
    report->setPlaceholderText(pt::tr("Зміни зберігаються в окрему копію книги.", "Edits are saved to a separate copy."));
    lay->addWidget(report, 1);

    auto pickBook = [&] {
        const auto f = QFileDialog::getOpenFileName(&win, "EPUB", {}, "EPUB (*.epub)");
        if (!f.isEmpty()) srcEdit->setText(f);
        return f;
    };
    QObject::connect(browse, &QPushButton::clicked, &win, pickBook);

    auto runAction = [&](const QString &act) {
        if (srcEdit->text().trimmed().isEmpty() && pickBook().isEmpty()) return;
        const QString src = QFileInfo(srcEdit->text().trimmed()).absoluteFilePath();
        EpubInfo info;
        QString err;
        if (!loadEpub(src, info, err)) { report->setPlainText(err); return; }

        if (act == "validate") {
            KZip zip(src); if (!zip.open(QIODevice::ReadOnly)) return;
            QStringList issues;
            if (readZipEntry(zip.directory(), "mimetype") != "application/epub+zip")
                issues << pt::tr("Неправильний або відсутній mimetype", "Invalid or missing mimetype");
            if (info.title.isEmpty()) issues << "Missing dc:title";
            if (info.language.isEmpty()) issues << "Missing dc:language";
            if (info.identifier.isEmpty()) issues << "Missing dc:identifier";
            if (info.spineIds.isEmpty()) issues << "Empty spine";
            for (const auto &p : info.manifestHrefs)
                if (!zip.directory()->entry(p)) issues << ("Missing manifest file: " + p);
            for (const auto &sid : info.spineIds)
                if (!info.idToPath.contains(sid)) issues << ("Unknown spine idref: " + sid);
            report->setPlainText(issues.isEmpty()
                ? pt::tr("Базову перевірку EPUB (mimetype, метадані, маніфест, spine) пройдено.",
                         "Basic EPUB validation (mimetype, metadata, manifest, spine) passed.")
                : issues.join('\n'));
        } else if (act == "audit") {
            KZip zip(src); if (!zip.open(QIODevice::ReadOnly)) return;
            QStringList alerts;
            int chapters = 0, ukChars = 0, cyrChars = 0, hits = 0;
            if (!info.language.toLower().startsWith("uk")) alerts << ("Language is not uk: " + info.language);
            static const QRegularExpression tagRe("<[^>]+>");
            static const QRegularExpression ukRe("[іїєґІЇЄҐ]");
            static const QRegularExpression cyrRe("[а-яА-ЯіїєґІЇЄҐёЁ]");
            static const QRegularExpression ruRe("\\b(\\w*[ыэёъЫЭЁЪ]\\w*|что|это|если|который|потому|только|очень)\\b",
                                                 QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
            for (const auto &xp : info.xhtmlPaths) {
                ++chapters;
                QString text = QString::fromUtf8(readZipEntry(zip.directory(), xp));
                text.replace(tagRe, " ");
                auto itUk = ukRe.globalMatch(text); while (itUk.hasNext()) { itUk.next(); ++ukChars; }
                auto itCyr = cyrRe.globalMatch(text); while (itCyr.hasNext()) { itCyr.next(); ++cyrChars; }
                auto itRu = ruRe.globalMatch(text);
                while (itRu.hasNext()) {
                    const auto m = itRu.next();
                    ++hits;
                    if (hits <= 80) alerts << QString("%1: …%2…").arg(xp, text.mid(qMax<qsizetype>(0, m.capturedStart() - 20), m.capturedLength() + 40).simplified());
                }
            }
            report->setPlainText(QString("XHTML: %1 · Cyrillic: %2 · і/ї/є/ґ: %3 · Suspicious hits: %4\n%5")
                                     .arg(chapters).arg(cyrChars).arg(ukChars).arg(hits).arg(alerts.join('\n')));
        } else if (act == "extract") {
            if (info.coverPath.isEmpty()) { report->setPlainText(pt::tr("Обкладинку не знайдено.", "No cover image found.")); return; }
            const QString ext = QFileInfo(info.coverPath).suffix();
            const QString dst = QFileDialog::getSaveFileName(&win, pt::tr("Зберегти обкладинку", "Save Cover"),
                                                             QFileInfo(src).dir().filePath(QFileInfo(src).completeBaseName() + ".cover." + ext));
            if (dst.isEmpty()) return;
            KZip zip(src); if (!zip.open(QIODevice::ReadOnly)) return;
            QSaveFile f(dst);
            if (f.open(QIODevice::WriteOnly)) { f.write(readZipEntry(zip.directory(), info.coverPath)); f.commit(); report->setPlainText(pt::tr("Збережено: ", "Saved: ") + dst); }
        } else if (act == "replace") {
            if (info.coverPath.isEmpty()) { report->setPlainText(pt::tr("Обкладинку не знайдено.", "No cover image found.")); return; }
            const QString imgPath = QFileDialog::getOpenFileName(&win, pt::tr("Нова обкладинка", "New Cover"), {}, "Images (*.jpg *.jpeg *.png *.webp)");
            if (imgPath.isEmpty()) return;
            QImageReader r(imgPath); r.setAutoTransform(true);
            QImage img = r.read();
            if (img.isNull()) { report->setPlainText(r.errorString()); return; }
            const QByteArray fmt = info.coverMime == "image/png" ? "PNG" : info.coverMime == "image/webp" ? "WEBP" : "JPEG";
            if (fmt == "JPEG") img = img.convertToFormat(QImage::Format_RGB888);
            QByteArray buf; QBuffer dev(&buf); dev.open(QIODevice::WriteOnly); img.save(&dev, fmt, 95);
            const QString dst = QFileDialog::getSaveFileName(&win, pt::tr("Зберегти EPUB", "Save EPUB"),
                                                             QFileInfo(src).dir().filePath(QFileInfo(src).completeBaseName() + ".edited.epub"));
            if (dst.isEmpty() || dst == src) return;
            if (rewriteEpub(src, dst, info.coverPath, buf, err)) report->setPlainText(pt::tr("Збережено: ", "Saved: ") + dst);
            else report->setPlainText(err);
        } else if (act == "edit") {
            QDialog dlg(&win);
            dlg.setWindowTitle(pt::tr("Метадані EPUB", "EPUB Metadata"));
            auto *fl = new QFormLayout(&dlg);
            auto *eTitle = new QLineEdit(info.title);
            auto *eAuthor = new QLineEdit(info.creator);
            auto *eLang = new QLineEdit(info.language);
            auto *ePub = new QLineEdit(info.publisher);
            fl->addRow(pt::tr("Назва", "Title"), eTitle);
            fl->addRow(pt::tr("Автор", "Author"), eAuthor);
            fl->addRow(pt::tr("Мова", "Language"), eLang);
            fl->addRow(pt::tr("Видавець", "Publisher"), ePub);
            auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            fl->addRow(bb);
            if (!dlg.exec()) return;
            auto setDc = [&](const QString &tag, const QString &val) {
                auto nodes = info.opfDoc.elementsByTagNameNS("http://purl.org/dc/elements/1.1/", tag);
                if (!nodes.isEmpty()) {
                    auto el = nodes.at(0).toElement();
                    while (el.hasChildNodes()) el.removeChild(el.firstChild());
                    el.appendChild(info.opfDoc.createTextNode(val));
                }
            };
            setDc("title", eTitle->text().trimmed());
            setDc("creator", eAuthor->text().trimmed());
            setDc("language", eLang->text().trimmed());
            setDc("publisher", ePub->text().trimmed());
            const QString dst = QFileDialog::getSaveFileName(&win, pt::tr("Зберегти EPUB", "Save EPUB"),
                                                             QFileInfo(src).dir().filePath(QFileInfo(src).completeBaseName() + ".edited.epub"));
            if (dst.isEmpty() || dst == src) return;
            if (rewriteEpub(src, dst, info.opfPath, info.opfDoc.toByteArray(2), err))
                report->setPlainText(pt::tr("Збережено: ", "Saved: ") + dst);
            else report->setPlainText(err);
        } else if (act == "translate") {
            QSettings s("KDEPowerToys", "books");
            QDialog dlg(&win);
            dlg.setWindowTitle(pt::tr("Локальний переклад (127.0.0.1 OpenAI API)", "Local Translation (127.0.0.1 OpenAI API)"));
            auto *fl = new QFormLayout(&dlg);
            auto *eCli = new QLineEdit(s.value("cli", QStandardPaths::findExecutable("epub-translator")).toString());
            auto *eLang = new QLineEdit(info.language.isEmpty() ? "en" : info.language);
            auto *eModel = new QLineEdit(s.value("model", "").toString());
            auto *ePort = new QSpinBox; ePort->setRange(1, 65535); ePort->setValue(s.value("port", 8080).toInt());
            fl->addRow("epub-translator", eCli);
            fl->addRow(pt::tr("Мова оригіналу", "Source Language"), eLang);
            fl->addRow(pt::tr("Модель", "Model"), eModel);
            fl->addRow("127.0.0.1 Port", ePort);
            auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            fl->addRow(bb);
            if (!dlg.exec()) return;
            const QString cli = eCli->text().trimmed();
            if (!QFileInfo(cli).isExecutable()) { report->setPlainText(pt::tr("Вкажіть шлях до виконуваного epub-translator", "Provide an executable epub-translator path")); return; }
            s.setValue("cli", cli); s.setValue("model", eModel->text().trimmed()); s.setValue("port", ePort->value());
            QTemporaryDir outDir(QFileInfo(src).dir().filePath("translation-XXXXXX"));
            outDir.setAutoRemove(false);
            QProcess::startDetached("konsole", {"--hold", "-e", cli, "translate", src,
                "--source-lang", eLang->text().trimmed(), "--target-lang", "uk",
                "--model", eModel->text().trimmed(), "--provider", "openai",
                "--base-url", QString("http://127.0.0.1:%1/v1").arg(ePort->value()),
                "--work-dir", outDir.filePath("checkpoint"), "--output", outDir.filePath("translated.epub")});
            report->setPlainText(pt::tr("Запущено в Konsole · тека результатів: ", "Launched in Konsole · output folder: ") + outDir.path());
        }
    };

    QObject::connect(bExtract, &QPushButton::clicked, &win, [&] { runAction("extract"); });
    QObject::connect(bReplace, &QPushButton::clicked, &win, [&] { runAction("replace"); });
    QObject::connect(bMeta, &QPushButton::clicked, &win, [&] { runAction("edit"); });
    QObject::connect(bVal, &QPushButton::clicked, &win, [&] { runAction("validate"); });
    QObject::connect(bAudit, &QPushButton::clicked, &win, [&] { runAction("audit"); });
    QObject::connect(bTrans, &QPushButton::clicked, &win, [&] { runAction("translate"); });

    win.show();
    if (!initAction.isEmpty()) QTimer::singleShot(0, &win, [&] { runAction(initAction); });
    return app.exec();
}
