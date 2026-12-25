#include <QtWidgets>
#include <QtXml/QDomDocument>
#include <QImageReader>
#include <QRegularExpression>
#include <QUuid>
#include <KZip>
#include <sys/stat.h>
#include <algorithm>
#include "../ui_kit.h"

namespace {

QString transliterateUaToLat(const QString &s) {
    static const QHash<QChar, QString> lowerMap = {
        {u'а', "a"}, {u'б', "b"}, {u'в', "v"}, {u'г', "h"}, {u'ґ', "g"},
        {u'д', "d"}, {u'е', "e"}, {u'є', "ie"}, {u'ж', "zh"}, {u'з', "z"},
        {u'и', "y"}, {u'і', "i"}, {u'ї', "i"}, {u'й', "i"}, {u'к', "k"},
        {u'л', "l"}, {u'м', "m"}, {u'н', "n"}, {u'о', "o"}, {u'п', "p"},
        {u'р', "r"}, {u'с', "s"}, {u'т', "t"}, {u'у', "u"}, {u'ф', "f"},
        {u'х', "kh"}, {u'ц', "ts"}, {u'ч', "ch"}, {u'ш', "sh"}, {u'щ', "shch"},
        {u'ь', ""}, {u'ю', "iu"}, {u'я', "ia"}, {u'\'', ""},
        {u'ы', "y"}, {u'э', "e"}, {u'ё', "yo"}, {u'ъ', ""}
    };
    QString out;
    out.reserve(s.size() * 2);
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s[i];
        const bool isUpper = c.isUpper();
        const QChar low = c.toLower();
        const bool startOfWord = (i == 0 || !s[i - 1].isLetter());

        QString rep;
        bool matched = false;
        if (startOfWord) {
            if (low == u'є') { rep = "ye"; matched = true; }
            else if (low == u'ї') { rep = "yi"; matched = true; }
            else if (low == u'й') { rep = "y"; matched = true; }
            else if (low == u'ю') { rep = "yu"; matched = true; }
            else if (low == u'я') { rep = "ya"; matched = true; }
        }
        if (!matched) {
            auto it = lowerMap.constFind(low);
            if (it != lowerMap.cend()) {
                rep = it.value();
                matched = true;
            }
        }
        if (!matched) {
            out += c;
            continue;
        }
        if (isUpper && !rep.isEmpty()) {
            const bool nextUpper = (i + 1 < s.size() && s[i + 1].isUpper());
            const bool prevUpper = (i > 0 && s[i - 1].isUpper());
            const bool nextLower = (i + 1 < s.size() && s[i + 1].isLower());
            if (nextUpper || (prevUpper && !nextLower)) {
                rep = rep.toUpper();
            } else {
                rep[0] = rep[0].toUpper();
            }
        }
        out += rep;
    }
    return out;
}

QString slugify(const QString &s) {
    QString t = transliterateUaToLat(s).toLower();
    static const QRegularExpression nonAlnum(QStringLiteral("[^a-z0-9]+"));
    t.replace(nonAlnum, "-");
    while (t.startsWith('-')) t.remove(0, 1);
    while (t.endsWith('-')) t.chop(1);
    return t;
}

QString toTitleCase(const QString &s) {
    QString out = s.toLower();
    bool newWord = true;
    for (int i = 0; i < out.size(); ++i) {
        if (out[i].isLetter()) {
            if (newWord) { out[i] = out[i].toUpper(); newWord = false; }
        } else {
            newWord = true;
        }
    }
    return out;
}

QString toSentenceCase(const QString &s) {
    QString out = s.toLower();
    for (int i = 0; i < out.size(); ++i) {
        if (out[i].isLetter()) { out[i] = out[i].toUpper(); break; }
    }
    return out;
}

QString sanitizeFilenamePart(QString s) {
    static const QRegularExpression bad(QStringLiteral(R"([/\\:*?"<>|]+)"));
    s.replace(bad, " ");
    return s.simplified();
}

bool isSameFilesystemEntry(const QString &a, const QString &b) {
    struct stat sa{}, sb{};
    if (::lstat(QFile::encodeName(a).constData(), &sa) != 0) return false;
    if (::lstat(QFile::encodeName(b).constData(), &sb) != 0) return false;
    return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

bool entryExistsOrSymlink(const QString &path) {
    struct stat st{};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0;
}

struct FileMeta {
    QString path;
    QString dir;
    QString parentName;
    QString name;
    QString stem;
    QString ext;
    QString date;
    QString dims;
    QString title;
    QString author;
    bool isDir = false;
    bool included = true;
};

void readEpubMeta(const QString &path, QString &title, QString &author) {
    KZip zip(path);
    if (!zip.open(QIODevice::ReadOnly)) return;
    const auto *root = zip.directory();
    if (!root) return;
    const auto *contEntry = root->entry("META-INF/container.xml");
    if (!contEntry || !contEntry->isFile()) return;
    QDomDocument contDoc;
    if (!contDoc.setContent(static_cast<const KArchiveFile *>(contEntry)->data(),
                            QDomDocument::ParseOption::UseNamespaceProcessing)) return;
    QString opfPath;
    const auto allCont = contDoc.elementsByTagName("*");
    for (int i = 0; i < allCont.size(); ++i) {
        const auto el = allCont.at(i).toElement();
        if (el.localName() == "rootfile") {
            opfPath = QDir::cleanPath(el.attribute("full-path"));
            while (opfPath.startsWith("./")) opfPath.remove(0, 2);
            while (opfPath.startsWith('/')) opfPath.remove(0, 1);
            break;
        }
    }
    if (opfPath.isEmpty()) return;
    const auto *opfEntry = root->entry(opfPath);
    if (!opfEntry || !opfEntry->isFile()) return;
    QDomDocument opfDoc;
    if (!opfDoc.setContent(static_cast<const KArchiveFile *>(opfEntry)->data(),
                           QDomDocument::ParseOption::UseNamespaceProcessing)) return;
    auto findText = [&](const QString &localName) -> QString {
        const auto all = opfDoc.elementsByTagName("*");
        for (int i = 0; i < all.size(); ++i) {
            const auto el = all.at(i).toElement();
            if (el.localName() == localName) {
                const QString txt = el.text().simplified();
                if (!txt.isEmpty()) return txt;
            }
        }
        return {};
    };
    title = sanitizeFilenamePart(findText("title"));
    author = sanitizeFilenamePart(findText("creator"));
}

FileMeta inspectFile(const QString &rawPath) {
    const QString clean = QDir::cleanPath(QFileInfo(rawPath).absoluteFilePath());
    QFileInfo fi(clean);
    FileMeta m;
    m.path = clean;
    m.dir = QDir::cleanPath(fi.absolutePath());
    m.parentName = QFileInfo(m.dir).fileName();
    m.name = fi.fileName();
    m.isDir = fi.isDir() && !fi.isSymLink();
    if (m.isDir) {
        m.stem = m.name;
    } else {
        const int dot = m.name.lastIndexOf('.');
        if (dot > 0) {
            m.stem = m.name.left(dot);
            m.ext = m.name.mid(dot);
        } else {
            m.stem = m.name;
        }
    }
    m.date = fi.lastModified().date().toString("yyyy-MM-dd");
    const QString lowExt = m.ext.toLower();
    if (!fi.isSymLink() && QStringList({".png", ".jpg", ".jpeg", ".webp", ".avif", ".bmp", ".gif", ".tif", ".tiff"}).contains(lowExt)) {
        QImageReader reader(m.path);
        const QSize sz = reader.size();
        if (sz.isValid()) m.dims = QString("%1x%2").arg(sz.width()).arg(sz.height());
    } else if (!fi.isSymLink() && lowExt == ".epub") {
        readEpubMeta(m.path, m.title, m.author);
    }
    return m;
}

struct RenameRule {
    QString find;
    QString replace;
    bool useRegex = false;
    bool caseSensitive = false;
    bool includeExt = false;
    QString prefix;
    QString suffix;
    QString customExt;
    int transformMode = 0;
    int startNum = 1;
    int stepNum = 1;
};

// Single-pass token expander: never re-expands tokens inside metadata values,
// and escapes '\' in substituted values when feeding QString::replace(QRegularExpression, ...).
QString expandTokens(const QString &tpl, const FileMeta &m, int num, bool escapeRegexBackrefs = false) {
    static const QRegularExpression tokRe(
        QStringLiteral(R"(\{(n|0n|00n|000n|date|title|author|parent|name)\}|\{w\}x\{h\})"));
    QString out;
    out.reserve(tpl.size() + 32);
    int last = 0;
    auto it = tokRe.globalMatch(tpl);
    while (it.hasNext()) {
        const auto match = it.next();
        out += tpl.mid(last, match.capturedStart() - last);
        const QString full = match.captured(0);
        QString val;
        if (full == "{n}") val = QString::number(num);
        else if (full == "{0n}") val = QString("%1").arg(num, 2, 10, QChar('0'));
        else if (full == "{00n}") val = QString("%1").arg(num, 3, 10, QChar('0'));
        else if (full == "{000n}") val = QString("%1").arg(num, 4, 10, QChar('0'));
        else if (full == "{date}") val = m.date;
        else if (full == "{w}x{h}") val = m.dims;
        else if (full == "{title}") val = m.title;
        else if (full == "{author}") val = m.author;
        else if (full == "{parent}") val = m.parentName;
        else if (full == "{name}") val = m.stem;
        if (escapeRegexBackrefs) val.replace('\\', QStringLiteral("\\\\"));
        out += val;
        last = match.capturedEnd();
    }
    out += tpl.mid(last);
    return out;
}

QString computeNewName(const FileMeta &m, const RenameRule &rule, int seqIndex, QString *regexError = nullptr) {
    const bool anyRuleActive = !rule.find.isEmpty() || !rule.prefix.isEmpty() || !rule.suffix.isEmpty() ||
                               !rule.customExt.trimmed().isEmpty() || rule.transformMode != 0;
    if (!anyRuleActive) return m.name;

    const int num = rule.startNum + seqIndex * rule.stepNum;
    QString target = rule.includeExt ? m.name : m.stem;

    if (!rule.find.isEmpty()) {
        const QString expandedReplace = expandTokens(rule.replace, m, num, rule.useRegex);
        if (rule.useRegex) {
            QRegularExpression::PatternOptions opts = rule.caseSensitive
                ? QRegularExpression::NoPatternOption
                : QRegularExpression::CaseInsensitiveOption;
            QRegularExpression re(rule.find, opts);
            if (!re.isValid()) {
                if (regexError) *regexError = re.errorString();
                return m.name;
            }
            target.replace(re, expandedReplace);
        } else {
            target.replace(rule.find, expandedReplace,
                           rule.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive);
        }
    }

    if (!rule.prefix.isEmpty()) target = expandTokens(rule.prefix, m, num) + target;
    if (!rule.suffix.isEmpty()) target = target + expandTokens(rule.suffix, m, num);

    switch (rule.transformMode) {
        case 1: target = target.toLower(); break;
        case 2: target = target.toUpper(); break;
        case 3: target = toTitleCase(target); break;
        case 4: target = toSentenceCase(target); break;
        case 5: target = transliterateUaToLat(target); break;
        case 6: target = slugify(target); break;
        case 7: target = target.simplified().replace(' ', '_'); break;
        default: break;
    }

    QString ext = m.ext;
    QString customCe;
    if (!m.isDir && !rule.customExt.trimmed().isEmpty()) {
        customCe = rule.customExt.trimmed();
        if (!customCe.startsWith('.')) customCe.prepend('.');
        ext = customCe;
    }

    QString finalName;
    if (rule.includeExt) {
        finalName = target;
        if (!customCe.isEmpty()) {
            const int dot = finalName.lastIndexOf('.');
            if (dot > 0) finalName = finalName.left(dot) + customCe;
            else finalName += customCe;
        }
    } else {
        finalName = target + ext;
    }
    finalName.replace('/', '_');
    return finalName;
}

bool executeBatchRename(const QList<QPair<QString, QString>> &pairs,
                        QList<QPair<QString, QString>> &executed,
                        QString &errOut) {
    struct Step { QString src, tmp, dst; int depth; };
    QList<Step> allSteps;
    const QString tag = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int idx = 0;
    for (const auto &[src, dst] : pairs) {
        if (src == dst) continue;
        QFileInfo fi(src);
        const int depth = src.count('/');
        allSteps.append({src, fi.absolutePath() + QString("/.pt-rename-%1-%2.tmp").arg(tag).arg(idx++), dst, depth});
    }
    if (allSteps.isEmpty()) return true;

    // Group by descending directory depth so children inside a renamed folder move before the folder itself
    std::stable_sort(allSteps.begin(), allSteps.end(), [](const Step &a, const Step &b) {
        return a.depth > b.depth;
    });

    QDir dirOp;
    QList<QPair<QString, QString>> doneSoFar; // {src, dst} in execution order
    int pos = 0;
    while (pos < allSteps.size()) {
        const int curDepth = allSteps[pos].depth;
        QList<Step> batch;
        while (pos < allSteps.size() && allSteps[pos].depth == curDepth) {
            batch.append(allSteps[pos++]);
        }

        QList<Step> movedToTmp;
        for (const auto &st : batch) {
            if (!dirOp.rename(st.src, st.tmp)) {
                errOut = pt::tr("Не вдалося перейменувати %1", "Failed to rename %1").arg(st.src);
                for (int j = movedToTmp.size() - 1; j >= 0; --j) dirOp.rename(movedToTmp[j].tmp, movedToTmp[j].src);
                for (int j = doneSoFar.size() - 1; j >= 0; --j) dirOp.rename(doneSoFar[j].second, doneSoFar[j].first);
                return false;
            }
            movedToTmp.append(st);
        }

        QList<Step> movedToDst;
        for (const auto &st : movedToTmp) {
            if (!dirOp.rename(st.tmp, st.dst)) {
                errOut = pt::tr("Не вдалося завершити перейменування у %1", "Failed to finalize rename to %1").arg(st.dst);
                for (int j = movedToDst.size() - 1; j >= 0; --j) dirOp.rename(movedToDst[j].dst, movedToDst[j].tmp);
                for (int j = movedToTmp.size() - 1; j >= 0; --j) dirOp.rename(movedToTmp[j].tmp, movedToTmp[j].src);
                for (int j = doneSoFar.size() - 1; j >= 0; --j) dirOp.rename(doneSoFar[j].second, doneSoFar[j].first);
                return false;
            }
            movedToDst.append(st);
            doneSoFar.append({st.src, st.dst});
            executed.append({st.src, st.dst});
        }
    }
    return true;
}

class RenameWindow final : public QWidget {
public:
    explicit RenameWindow(const QStringList &initialPaths) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("PowerRename — Пакетне перейменування · KDE PowerToys",
                              "PowerRename — Batch File Renamer · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("edit-rename"));
        resize(1120, 680);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        auto *addFilesBtn = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Файли…", "Add Files…"));
        auto *addDirBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Тека…", "Add Folder…"));
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        root->addWidget(pt::makeHeader(
            "edit-rename",
            "PowerRename Studio",
            pt::tr("Перетягніть файли чи теки сюди · живий перегляд Було → Стане · RegEx, токени, транслітерація UA → Latin і Undo в 1 клік",
                   "Drop files or folders anywhere · live Before → After preview · RegEx, metadata tokens, UA → Latin transliteration & 1-click Undo"),
            {addFilesBtn, addDirBtn, clearBtn}));

        auto *presetRow = new QHBoxLayout;
        presetRow->setSpacing(6);
        auto *pLbl = new QLabel(pt::tr("Швидкі пресети:", "Quick Presets:"));
        pLbl->setProperty("ptMuted", true);
        presetRow->addWidget(pLbl);
        auto addPreset = [&](const QString &lbl, std::function<void()> fn) {
            auto *b = new QPushButton(lbl);
            b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, std::move(fn));
            presetRow->addWidget(b);
        };
        addPreset(pt::tr("URL Slug", "URL Slugs"), [this] {
            resetRules(); transformBox_->setCurrentIndex(6);
        });
        addPreset(pt::tr("Нумерація 001_", "Numbered 001_"), [this] {
            resetRules(); prefixEdit_->setText("{00n}_");
        });
        addPreset(pt::tr("Фото: Дата + Розмір", "Photo: Date + Size"), [this] {
            resetRules(); prefixEdit_->setText("{date}_"); suffixEdit_->setText("_{w}x{h}");
        });
        addPreset(pt::tr("EPUB: Автор - Назва", "EPUB: Author - Title"), [this] {
            resetRules(); findEdit_->setText("^.*$"); regexCb_->setChecked(true); replaceEdit_->setText("{author} - {title}");
        });
        addPreset(pt::tr("Прибрати пробіли", "Spaces → _"), [this] {
            resetRules(); transformBox_->setCurrentIndex(7);
        });
        addPreset(pt::tr("Скинути правила", "Reset Rules"), [this] { resetRules(); });
        presetRow->addStretch();

        expandFoldersCb_ = new QCheckBox(pt::tr("Розгортати теки", "Expand dropped folders"));
        expandFoldersCb_->setChecked(true);
        recursiveCb_ = new QCheckBox(pt::tr("Підтеки", "Subfolders"));
        presetRow->addWidget(expandFoldersCb_);
        presetRow->addWidget(recursiveCb_);
        root->addLayout(presetRow);

        auto *splitter = new QSplitter(Qt::Horizontal);
        splitter->setChildrenCollapsible(false);

        auto *rulesScroll = new QScrollArea;
        rulesScroll->setWidgetResizable(true);
        rulesScroll->setMinimumWidth(330);
        rulesScroll->setMaximumWidth(400);
        auto *rulesWrap = new QWidget;
        auto *rl = new QVBoxLayout(rulesWrap);
        rl->setContentsMargins(0, 0, 6, 0);
        rl->setSpacing(10);

        auto *c1 = pt::makeCard();
        auto *c1l = new QVBoxLayout(c1);
        c1l->setContentsMargins(12, 10, 12, 10);
        c1l->setSpacing(7);
        auto *c1t = new QLabel(pt::tr("1. Пошук і заміна", "1. Search & Replace"));
        c1t->setProperty("ptSection", true);
        c1l->addWidget(c1t);

        findEdit_ = new QLineEdit;
        findEdit_->setPlaceholderText(pt::tr("Знайти текст або RegEx (напр. ^IMG_(\\d+))", "Find text or RegEx (e.g. ^IMG_(\\d+))"));
        replaceEdit_ = new QLineEdit;
        replaceEdit_->setPlaceholderText(pt::tr("Замінити на (\\1, {00n}, {date}…)", "Replace with (\\1, {00n}, {date}…)"));
        c1l->addWidget(findEdit_);
        c1l->addWidget(replaceEdit_);

        auto *fOpts = new QHBoxLayout;
        regexCb_ = new QCheckBox("RegEx");
        caseCb_ = new QCheckBox(pt::tr("Регістр", "Case"));
        extCb_ = new QCheckBox(pt::tr("З розширенням", "Incl. ext"));
        fOpts->addWidget(regexCb_);
        fOpts->addWidget(caseCb_);
        fOpts->addWidget(extCb_);
        fOpts->addStretch();
        c1l->addLayout(fOpts);
        rl->addWidget(c1);

        auto *c2 = pt::makeCard();
        auto *c2l = new QVBoxLayout(c2);
        c2l->setContentsMargins(12, 10, 12, 10);
        c2l->setSpacing(7);
        auto *c2t = new QLabel(pt::tr("2. Префікс, суфікс і нумерація", "2. Prefix, Suffix & Numbering"));
        c2t->setProperty("ptSection", true);
        c2l->addWidget(c2t);

        auto *psForm = new QFormLayout;
        psForm->setSpacing(6);
        prefixEdit_ = new QLineEdit;
        prefixEdit_->setPlaceholderText("{00n}_");
        suffixEdit_ = new QLineEdit;
        suffixEdit_->setPlaceholderText("_{date}");
        customExtEdit_ = new QLineEdit;
        customExtEdit_->setPlaceholderText(pt::tr("Залишити як є (або напр. jpg)", "Keep original (or e.g. jpg)"));
        psForm->addRow(pt::tr("Префікс:", "Prefix:"), prefixEdit_);
        psForm->addRow(pt::tr("Суфікс:", "Suffix:"), suffixEdit_);
        psForm->addRow(pt::tr("Розширення:", "Extension:"), customExtEdit_);
        c2l->addLayout(psForm);

        auto *numRow = new QHBoxLayout;
        startSpin_ = new QSpinBox; startSpin_->setRange(0, 999999); startSpin_->setValue(1);
        stepSpin_ = new QSpinBox; stepSpin_->setRange(1, 1000); stepSpin_->setValue(1);
        numRow->addWidget(new QLabel(pt::tr("Початок:", "Start:")));
        numRow->addWidget(startSpin_);
        numRow->addWidget(new QLabel(pt::tr("Крок:", "Step:")));
        numRow->addWidget(stepSpin_);
        numRow->addStretch();
        c2l->addLayout(numRow);

        auto *tokLbl = new QLabel(pt::tr("Натисніть, щоб вставити токен:", "Click to insert token:"));
        tokLbl->setProperty("ptMuted", true);
        c2l->addWidget(tokLbl);

        auto *tokGrid = new QGridLayout;
        tokGrid->setSpacing(4);
        const QStringList tokens = {"{n}", "{00n}", "{date}", "{w}x{h}", "{parent}", "{title}", "{author}", "{name}"};
        for (int i = 0; i < tokens.size(); ++i) {
            auto *tb = new QPushButton(tokens[i]);
            tb->setProperty("ptChip", true);
            connect(tb, &QPushButton::clicked, this, [this, tok = tokens[i]] {
                QLineEdit *target = lastFocused_ ? lastFocused_ : prefixEdit_;
                target->insert(tok);
                target->setFocus();
            });
            tokGrid->addWidget(tb, i / 4, i % 4);
        }
        c2l->addLayout(tokGrid);
        rl->addWidget(c2);

        auto *c3 = pt::makeCard();
        auto *c3l = new QVBoxLayout(c3);
        c3l->setContentsMargins(12, 10, 12, 10);
        c3l->setSpacing(7);
        auto *c3t = new QLabel(pt::tr("3. Регістр і транслітерація", "3. Case & Transliteration"));
        c3t->setProperty("ptSection", true);
        c3l->addWidget(c3t);

        transformBox_ = new QComboBox;
        transformBox_->addItem(pt::tr("Без змін", "Keep original"), 0);
        transformBox_->addItem(pt::tr("усі малі (lowercase)", "lowercase"), 1);
        transformBox_->addItem(pt::tr("УСІ ВЕЛИКІ (UPPERCASE)", "UPPERCASE"), 2);
        transformBox_->addItem(pt::tr("З Великої Літери (Title Case)", "Title Case"), 3);
        transformBox_->addItem(pt::tr("Як речення (Sentence case)", "Sentence case"), 4);
        transformBox_->addItem(pt::tr("UA → Latin (KMU 2010)", "UA → Latin Transliteration (KMU 2010)"), 5);
        transformBox_->addItem(pt::tr("URL Slug (kebab-case)", "URL Slug (ascii-kebab-case)"), 6);
        transformBox_->addItem(pt::tr("Пробіли → підкреслення (_)", "Spaces → underscores (_)"), 7);
        c3l->addWidget(transformBox_);
        rl->addWidget(c3);
        rl->addStretch();

        rulesScroll->setWidget(rulesWrap);
        splitter->addWidget(rulesScroll);

        auto *rightCard = pt::makeCard();
        auto *rightLay = new QVBoxLayout(rightCard);
        rightLay->setContentsMargins(12, 12, 12, 12);
        rightLay->setSpacing(8);

        auto *selBar = new QHBoxLayout;
        countBadge_ = pt::makeBadge(pt::tr("0 файлів", "0 files"));
        changedBadge_ = pt::makeBadge(pt::tr("0 змін", "0 changes"), "ptBadgeAccent");
        auto *selAllBtn = new QPushButton(pt::tr("Усі", "All"));
        selAllBtn->setProperty("ptChip", true);
        auto *selNoneBtn = new QPushButton(pt::tr("Жодного", "None"));
        selNoneBtn->setProperty("ptChip", true);
        auto *openDirBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати в Dolphin", "Reveal"));
        openDirBtn->setProperty("ptChip", true);
        selBar->addWidget(countBadge_);
        selBar->addWidget(changedBadge_);
        selBar->addStretch();
        selBar->addWidget(selAllBtn);
        selBar->addWidget(selNoneBtn);
        selBar->addWidget(openDirBtn);
        rightLay->addLayout(selBar);

        viewStack_ = new QStackedWidget;
        auto *drop = new pt::DropArea(
            "edit-rename",
            pt::tr("Перетягніть файли або теки сюди", "Drop files or folders here"),
            pt::tr("Або натисніть, щоб вибрати файли. Можна також викликати через ПКМ у Dolphin → PowerRename.",
                   "Or click to browse files. You can also right-click files in Dolphin → PowerRename."));
        drop->onDropped = [this](const QStringList &paths) { addPaths(paths); };
        drop->onClicked = [this] {
            addPaths(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати файли", "Select Files")));
        };

        table_ = new QTableWidget(0, 4);
        table_->setAlternatingRowColors(true);
        table_->setHorizontalHeaderLabels({
            "", pt::tr("Було", "Original"), pt::tr("Стане", "New Name"), pt::tr("Стан", "Status")
        });
        table_->verticalHeader()->setVisible(false);
        table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
        table_->setColumnWidth(0, 34);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);

        viewStack_->addWidget(drop);
        viewStack_->addWidget(table_);
        rightLay->addWidget(viewStack_, 1);

        splitter->addWidget(rightCard);
        splitter->setStretchFactor(0, 0);
        splitter->setStretchFactor(1, 1);
        root->addWidget(splitter, 1);

        auto *footer = new QHBoxLayout;
        status_ = new QLabel(pt::tr("Готово · додайте файли, щоб побачити попередній перегляд.",
                                    "Ready · drop or add files to preview changes live."));
        status_->setProperty("ptMuted", true);
        undoBtn_ = new QPushButton(QIcon::fromTheme("edit-undo"), pt::tr("Скасувати останнє", "Undo Last Rename"));
        undoBtn_->setEnabled(false);
        applyBtn_ = new QPushButton(QIcon::fromTheme("dialog-ok-apply"), pt::tr("Перейменувати", "Apply Rename"));
        applyBtn_->setProperty("ptPrimary", true);
        applyBtn_->setEnabled(false);
        footer->addWidget(status_, 1);
        footer->addWidget(undoBtn_);
        footer->addWidget(applyBtn_);
        root->addLayout(footer);

        for (QLineEdit *ed : {replaceEdit_, prefixEdit_, suffixEdit_}) {
            ed->installEventFilter(this);
        }

        auto bind = [this] { updatePreview(); };
        connect(findEdit_, &QLineEdit::textChanged, this, bind);
        connect(replaceEdit_, &QLineEdit::textChanged, this, bind);
        connect(prefixEdit_, &QLineEdit::textChanged, this, bind);
        connect(suffixEdit_, &QLineEdit::textChanged, this, bind);
        connect(customExtEdit_, &QLineEdit::textChanged, this, bind);
        connect(regexCb_, &QCheckBox::toggled, this, bind);
        connect(caseCb_, &QCheckBox::toggled, this, bind);
        connect(extCb_, &QCheckBox::toggled, this, bind);
        connect(transformBox_, qOverload<int>(&QComboBox::currentIndexChanged), this, bind);
        connect(startSpin_, qOverload<int>(&QSpinBox::valueChanged), this, bind);
        connect(stepSpin_, qOverload<int>(&QSpinBox::valueChanged), this, bind);

        connect(addFilesBtn, &QPushButton::clicked, this, [this] {
            addPaths(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати файли", "Select Files")));
        });
        connect(addDirBtn, &QPushButton::clicked, this, [this] {
            const QString dir = QFileDialog::getExistingDirectory(this, pt::tr("Вибрати теку", "Select Folder"));
            if (!dir.isEmpty()) addPaths({dir});
        });
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            files_.clear();
            updatePreview();
        });
        connect(selAllBtn, &QPushButton::clicked, this, [this] {
            for (auto &f : files_) f.included = true;
            updatePreview();
        });
        connect(selNoneBtn, &QPushButton::clicked, this, [this] {
            for (auto &f : files_) f.included = false;
            updatePreview();
        });
        connect(openDirBtn, &QPushButton::clicked, this, [this] {
            if (!files_.isEmpty()) pt::revealInDolphin(files_.first().path);
        });
        connect(applyBtn_, &QPushButton::clicked, this, &RenameWindow::applyNow);
        connect(undoBtn_, &QPushButton::clicked, this, &RenameWindow::undoLast);

        addPaths(initialPaths);
    }

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override {
        if (ev->type() == QEvent::FocusIn) {
            if (auto *ed = qobject_cast<QLineEdit *>(obj)) lastFocused_ = ed;
        }
        return QWidget::eventFilter(obj, ev);
    }
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
    }
    void dropEvent(QDropEvent *e) override {
        QStringList paths;
        for (const QUrl &u : e->mimeData()->urls()) {
            if (u.isLocalFile()) paths << u.toLocalFile();
        }
        if (!paths.isEmpty()) addPaths(paths);
        e->acceptProposedAction();
    }

private:
    void resetRules() {
        findEdit_->clear();
        replaceEdit_->clear();
        prefixEdit_->clear();
        suffixEdit_->clear();
        customExtEdit_->clear();
        regexCb_->setChecked(false);
        caseCb_->setChecked(false);
        extCb_->setChecked(false);
        transformBox_->setCurrentIndex(0);
        startSpin_->setValue(1);
        stepSpin_->setValue(1);
        updatePreview();
    }

    void addPaths(const QStringList &paths) {
        QSet<QString> seen;
        for (const auto &f : files_) seen.insert(f.path);

        auto addOne = [&](const QString &p) {
            const QString clean = QDir::cleanPath(QFileInfo(p).absoluteFilePath());
            if (!entryExistsOrSymlink(clean)) return;
            if (seen.contains(clean)) return;
            seen.insert(clean);
            files_.append(inspectFile(clean));
        };

        for (const QString &p : paths) {
            QFileInfo fi(p);
            if (!fi.exists() && !fi.isSymLink()) continue;
            if (fi.isDir() && !fi.isSymLink() && expandFoldersCb_->isChecked()) {
                if (recursiveCb_->isChecked()) {
                    QDirIterator it(fi.absoluteFilePath(), QDir::Files | QDir::NoDotAndDotDot | QDir::System, QDirIterator::Subdirectories);
                    while (it.hasNext()) addOne(it.next());
                } else {
                    QDir d(fi.absoluteFilePath());
                    for (const auto &child : d.entryInfoList(QDir::Files | QDir::NoDotAndDotDot | QDir::System, QDir::Name)) {
                        addOne(child.absoluteFilePath());
                    }
                }
            } else {
                addOne(fi.absoluteFilePath());
            }
        }
        updatePreview();
    }

    RenameRule currentRule() const {
        RenameRule r;
        r.find = findEdit_->text();
        r.replace = replaceEdit_->text();
        r.useRegex = regexCb_->isChecked();
        r.caseSensitive = caseCb_->isChecked();
        r.includeExt = extCb_->isChecked();
        r.prefix = prefixEdit_->text();
        r.suffix = suffixEdit_->text();
        r.customExt = customExtEdit_->text();
        r.transformMode = transformBox_->currentData().toInt();
        r.startNum = startSpin_->value();
        r.stepNum = stepSpin_->value();
        return r;
    }

    void updatePreview() {
        planned_.clear();
        viewStack_->setCurrentIndex(files_.isEmpty() ? 0 : 1);
        countBadge_->setText(pt::tr("%1 файлів", "%1 files").arg(files_.size()));
        if (files_.isEmpty()) {
            changedBadge_->setText(pt::tr("0 змін", "0 changes"));
            applyBtn_->setEnabled(false);
            return;
        }

        table_->setRowCount(files_.size());
        const RenameRule rule = currentRule();
        QString regexErr;

        QSet<QString> includedSources;
        for (const auto &f : files_) if (f.included) includedSources.insert(f.path);

        QHash<QString, int> targetCount;
        QStringList newNames(files_.size());
        int seq = 0;
        for (int i = 0; i < files_.size(); ++i) {
            if (!files_[i].included) {
                newNames[i] = files_[i].name;
                continue;
            }
            newNames[i] = computeNewName(files_[i], rule, seq++, &regexErr);
            targetCount[files_[i].dir + "/" + newNames[i]] += 1;
        }

        QFileIconProvider iconProv;
        int changed = 0, collisions = 0;
        for (int i = 0; i < files_.size(); ++i) {
            const auto &f = files_[i];
            const QString nn = newNames[i];
            const QString dst = f.dir + "/" + nn;

            auto *cb = new QCheckBox;
            cb->setChecked(f.included);
            auto *cbWrap = new QWidget;
            auto *cbLay = new QHBoxLayout(cbWrap);
            cbLay->setContentsMargins(0, 0, 0, 0);
            cbLay->setAlignment(Qt::AlignCenter);
            cbLay->addWidget(cb);
            connect(cb, &QCheckBox::toggled, this, [this, i](bool on) {
                if (i < files_.size()) { files_[i].included = on; updatePreview(); }
            });
            table_->setCellWidget(i, 0, cbWrap);

            auto *oldItem = new QTableWidgetItem(iconProv.icon(QFileInfo(f.path)), f.name);
            oldItem->setToolTip(f.path);
            auto *newItem = new QTableWidgetItem(nn);
            QString stText;
            QColor stColor;

            if (!f.included) {
                stText = pt::tr("Пропущено", "Skipped");
                stColor = palette().color(QPalette::PlaceholderText);
            } else {
                const bool isInvalid = nn.trimmed().isEmpty() || nn == "." || nn == "..";
                const bool dupTarget = targetCount.value(dst) > 1;
                const bool existsOutside = (dst != f.path) && !includedSources.contains(dst) &&
                                           entryExistsOrSymlink(dst) && !isSameFilesystemEntry(f.path, dst);
                if (isInvalid || dupTarget || existsOutside) {
                    ++collisions;
                    stText = isInvalid ? pt::tr("Порожнє ім'я", "Invalid name") : pt::tr("Конфлікт!", "Collision!");
                    stColor = QColor("#e74c3c");
                } else if (nn != f.name) {
                    ++changed;
                    stText = pt::tr("Зміниться", "Will rename");
                    stColor = QColor("#2ecc71");
                    QFont bf = newItem->font(); bf.setBold(true); newItem->setFont(bf);
                    newItem->setForeground(palette().color(QPalette::Highlight));
                    planned_.append({f.path, dst});
                } else {
                    stText = pt::tr("Без змін", "Unchanged");
                    stColor = palette().color(QPalette::PlaceholderText);
                }
            }

            auto *stItem = new QTableWidgetItem(stText);
            stItem->setForeground(stColor);
            table_->setItem(i, 1, oldItem);
            table_->setItem(i, 2, newItem);
            table_->setItem(i, 3, stItem);
        }

        changedBadge_->setText(pt::tr("%1 змін", "%1 changes").arg(changed));
        applyBtn_->setText(changed > 0
                               ? pt::tr("Перейменувати (%1)", "Rename (%1)").arg(changed)
                               : pt::tr("Перейменувати", "Apply Rename"));

        if (!regexErr.isEmpty()) {
            status_->setText(pt::tr("Помилка RegEx: %1", "RegEx error: %1").arg(regexErr));
            applyBtn_->setEnabled(false);
        } else if (collisions > 0) {
            status_->setText(pt::tr("Конфліктів імен: %1 — виправте правило перед застосуванням.",
                                    "%1 name collision(s) — fix rule before applying.").arg(collisions));
            applyBtn_->setEnabled(false);
        } else {
            status_->setText(pt::tr("Готово · файлів: %1 · буде перейменовано: %2",
                                    "Ready · files: %1 · will rename: %2").arg(files_.size()).arg(changed));
            applyBtn_->setEnabled(changed > 0);
        }
    }

    void applyNow() {
        if (planned_.isEmpty()) return;
        QList<QPair<QString, QString>> executed;
        QString err;
        if (!executeBatchRename(planned_, executed, err)) {
            QMessageBox::warning(this, pt::tr("Помилка перейменування", "Rename Failed"), err);
            return;
        }
        lastUndo_.clear();
        QHash<QString, QString> renamedMap;
        // Store undo pairs in reverse order so parent folders restore before children
        for (int i = executed.size() - 1; i >= 0; --i) {
            lastUndo_.append({executed[i].second, executed[i].first});
            renamedMap.insert(executed[i].first, executed[i].second);
        }
        undoBtn_->setEnabled(!lastUndo_.isEmpty());
        for (auto &f : files_) {
            if (renamedMap.contains(f.path)) {
                const bool inc = f.included;
                f = inspectFile(renamedMap.value(f.path));
                f.included = inc;
            }
        }
        updatePreview();
        status_->setText(pt::tr("Успішно перейменовано: %1", "Successfully renamed %1 item(s).").arg(executed.size()));
    }

    void undoLast() {
        if (lastUndo_.isEmpty()) return;
        QList<QPair<QString, QString>> executed;
        QString err;
        if (!executeBatchRename(lastUndo_, executed, err)) {
            QMessageBox::warning(this, pt::tr("Помилка скасування", "Undo Failed"), err);
            return;
        }
        QHash<QString, QString> restoredMap;
        for (const auto &[src, dst] : executed) restoredMap.insert(src, dst);
        for (auto &f : files_) {
            if (restoredMap.contains(f.path)) {
                const bool inc = f.included;
                f = inspectFile(restoredMap.value(f.path));
                f.included = inc;
            }
        }
        lastUndo_.clear();
        undoBtn_->setEnabled(false);
        updatePreview();
        status_->setText(pt::tr("Скасовано перейменування: %1", "Undid rename for %1 item(s).").arg(executed.size()));
    }

    QList<FileMeta> files_;
    QList<QPair<QString, QString>> planned_;
    QList<QPair<QString, QString>> lastUndo_;
    QLineEdit *findEdit_ = nullptr, *replaceEdit_ = nullptr, *prefixEdit_ = nullptr, *suffixEdit_ = nullptr, *customExtEdit_ = nullptr;
    QLineEdit *lastFocused_ = nullptr;
    QCheckBox *regexCb_ = nullptr, *caseCb_ = nullptr, *extCb_ = nullptr, *expandFoldersCb_ = nullptr, *recursiveCb_ = nullptr;
    QComboBox *transformBox_ = nullptr;
    QSpinBox *startSpin_ = nullptr, *stepSpin_ = nullptr;
    QStackedWidget *viewStack_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *countBadge_ = nullptr, *changedBadge_ = nullptr, *status_ = nullptr;
    QPushButton *undoBtn_ = nullptr, *applyBtn_ = nullptr;
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-rename");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    const QStringList args = app.arguments();
    if (args.contains("--test-slug") && args.size() >= 3) {
        const int idx = args.indexOf("--test-slug");
        QTextStream(stdout) << slugify(args.value(idx + 1)) << '\n';
        return 0;
    }

    QStringList paths;
    bool endOfOpts = false;
    for (int i = 1; i < args.size(); ++i) {
        if (!endOfOpts && args[i] == "--") { endOfOpts = true; continue; }
        if (endOfOpts || !args[i].startsWith("--")) paths << args[i];
    }

    RenameWindow w(paths);
    w.show();
    return app.exec();
}
