#include <QtWidgets>
#include <QtXml/QDomDocument>
#include <QImageReader>
#include <QRegularExpression>
#include <QUuid>
#include <KZip>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <utility>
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

struct EntryIdentity {
    dev_t device;
    ino_t inode;

    bool matches(const QString &path) const {
        struct stat st{};
        return ::lstat(QFile::encodeName(path).constData(), &st) == 0
            && device == st.st_dev && inode == st.st_ino;
    }
};

bool entryExistsOrSymlink(const QString &path) {
    struct stat st{};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0;
}

struct FileMeta {
    EntryIdentity identity;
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
    auto rootFiles = contDoc.elementsByTagNameNS("urn:oasis:names:tc:opendocument:xmlns:container", "rootfile");
    if (rootFiles.isEmpty()) rootFiles = contDoc.elementsByTagName("rootfile");
    if (rootFiles.isEmpty()) return;
    QString opfPath = QDir::cleanPath(rootFiles.at(0).toElement().attribute("full-path"));
    while (opfPath.startsWith("./")) opfPath.remove(0, 2);
    while (opfPath.startsWith('/')) opfPath.remove(0, 1);
    if (opfPath.isEmpty()) return;
    const auto *opfEntry = root->entry(opfPath);
    if (!opfEntry || !opfEntry->isFile()) return;
    QDomDocument opfDoc;
    if (!opfDoc.setContent(static_cast<const KArchiveFile *>(opfEntry)->data(),
                           QDomDocument::ParseOption::UseNamespaceProcessing)) return;
    auto findText = [&](const QString &localName) -> QString {
        auto nodes = opfDoc.elementsByTagNameNS("http://purl.org/dc/elements/1.1/", localName);
        if (nodes.isEmpty()) nodes = opfDoc.elementsByTagName(localName);
        for (int i = 0; i < nodes.size(); ++i) {
            const QString txt = nodes.at(i).toElement().text().simplified();
            if (!txt.isEmpty()) return txt;
        }
        return {};
    };
    title = sanitizeFilenamePart(findText("title"));
    author = sanitizeFilenamePart(findText("creator"));
}

FileMeta inspectFile(const QString &path, EntryIdentity identity) {
    QFileInfo fi(path);
    FileMeta m;
    m.identity = identity;
    m.path = path;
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
    if (!fi.isFile() || fi.isSymLink()) return m;
    if (QStringList({".png", ".jpg", ".jpeg", ".webp", ".avif", ".bmp", ".gif", ".tif", ".tiff"}).contains(lowExt)) {
        QImageReader reader(m.path);
        const QSize sz = reader.size();
        if (sz.isValid()) m.dims = QString("%1x%2").arg(sz.width()).arg(sz.height());
    } else if (lowExt == ".epub") {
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

using RenamePairs = QList<QPair<QString, QString>>;
using ChangedNames = QHash<QString, QString>;

// Keys are paths before the batch. Replace components from the leaf up so
// each lookup still sees the original prefix, even when siblings swap names.
QString renamedPath(QString path, const ChangedNames &names, bool includeLeaf = true) {
    if (names.isEmpty()) return path;
    qsizetype end = includeLeaf ? path.size() : path.lastIndexOf('/');
    while (end > 0) {
        const qsizetype slash = path.lastIndexOf('/', end - 1);
        const auto it = names.constFind(path.left(end));
        if (it != names.cend()) path.replace(slash + 1, end - slash - 1, it.value());
        end = slash;
    }
    return path;
}

// Never substitute a check followed by an overwriting rename, including
// during rollback: another process may have just occupied the destination.
int renameNoReplace(const QString &from, const QString &to) {
    const QByteArray source = QFile::encodeName(from);
    const QByteArray target = QFile::encodeName(to);
    return ::renameat2(AT_FDCWD, source.constData(), AT_FDCWD, target.constData(), RENAME_NOREPLACE) == 0
        ? 0 : errno;
}

struct RenameResult {
    ChangedNames changed;
    RenamePairs undo; // actual current path -> original absolute path
    QString error;
};

enum class RenameDirection { Apply, Undo };

RenameResult executeBatchRename(const RenamePairs &pairs, RenameDirection direction,
                                int (*moveEntry)(const QString &, const QString &) = renameNoReplace) {
    // All on-disk moves are between siblings in the original parent.
    // Apply reaches it before its ancestors move; undo restores them first.
    struct Step {
        QString before, original, start, tmp, dst, current;
    };
    const bool undoing = direction == RenameDirection::Undo;
    QMap<qsizetype, QList<Step>> groups;
    const QString tag = QUuid::createUuid().toString(QUuid::Id128);
    qsizetype index = 0;
    for (const auto &[src, dst] : pairs) {
        if (src == dst) continue;
        const QString &original = undoing ? dst : src;
        const QDir parent = QFileInfo(original).dir();
        const QString start = undoing ? parent.filePath(QFileInfo(src).fileName()) : src;
        if (start == dst) continue;
        const QString tmp = parent.filePath(QString(".pt-rename-%1-%2.tmp").arg(tag).arg(index++));
        const qsizetype depth = original.count('/');
        groups[undoing ? depth : -depth].append({src, original, start, tmp, dst, start});
    }

    RenameResult result;
    ChangedNames displaced;
    auto move = [&](Step &step, const QString &to) {
        const QString fromPath = renamedPath(step.current, displaced, false);
        const QString toPath = renamedPath(to, displaced, false);
        const int error = moveEntry(fromPath, toPath);
        if (error) {
            if (result.error.isEmpty())
                result.error = pt::tr("Не вдалося перейменувати %1 на %2: %3",
                                      "Failed to rename %1 to %2: %3")
                                   .arg(fromPath, toPath, QString::fromLocal8Bit(std::strerror(error)));
            return false;
        }
        step.current = to;
        return true;
    };

    for (auto it = groups.begin(); it != groups.end(); ++it) {
        auto runPhase = [&](bool stage) {
            for (Step &step : it.value())
                if (!move(step, stage ? step.tmp : step.dst)) return false;
            return true;
        };
        if (runPhase(true) && runPhase(false)) continue;

        // Reverse both phases for every touched depth, not just the failing
        // one. Direct destination -> source moves would collide on cycles.
        for (;;) {
            auto &group = it.value();
            for (Step &step : group)
                if (step.current == step.dst) move(step, step.tmp);
            for (Step &step : group) {
                if (step.current == step.tmp) move(step, step.start);
                // A failed reversal leaves current untouched. While reversing
                // apply, subsequent child moves must follow this displaced parent.
                if (!undoing && step.current != step.start)
                    displaced.insert(step.original, QFileInfo(step.current).fileName());
            }
            if (it == groups.begin()) break;
            --it;
        }
        break;
    }

    for (const auto &group : std::as_const(groups)) {
        for (const Step &step : group)
            if (step.current != step.start)
                result.changed.insert(step.before, QFileInfo(step.current).fileName());
    }
    if (!result.error.isEmpty() && result.changed.isEmpty()) return result;
    for (const auto &group : std::as_const(groups)) {
        for (const Step &step : group)
            if (step.current != step.original)
                result.undo.append({renamedPath(step.before, result.changed), step.original});
    }
    return result;
}

QString saveRecoveryRecord(const RenamePairs &undo) {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (dir.isEmpty() || !QDir().mkpath(dir)) return {};
    QTemporaryFile file(QDir(dir).filePath("rename-recovery-XXXXXX.json"));
    if (!file.open()) return {};
    QJsonArray entries;
    for (const auto &[current, original] : undo)
        entries.append(QJsonObject{{"current", current}, {"original", original}});
    const QByteArray data = QJsonDocument(entries).toJson();
    if (file.write(data) != data.size() || !file.flush()) return {};
    file.setAutoRemove(false);
    return file.fileName();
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
        addFilesBtn->setShortcut(QKeySequence::Open);
        clearBtn_ = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        root->addWidget(pt::makeHeader(
            "edit-rename",
            "PowerRename Studio",
            pt::tr("Перевірте нові назви. Буде перейменовано лише позначені елементи.",
                   "Review the new names. Only checked items will be renamed."),
            {addFilesBtn, addDirBtn, clearBtn_}));

        auto *presets = new QGridLayout;
        presets->setSpacing(6);
        int presetIndex = 0;
        auto addPreset = [&](const QString &lbl, std::function<void()> fn) {
            auto *b = new QPushButton(lbl);
            b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, std::move(fn));
            presets->addWidget(b, presetIndex / 3, presetIndex % 3);
            ++presetIndex;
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
        presets->setColumnStretch(3, 1);

        expandFoldersCb_ = new QCheckBox(pt::tr("Додавати вміст тек", "Add folder contents"));
        expandFoldersCb_->setChecked(true);
        recursiveCb_ = new QCheckBox(pt::tr("Включати підтеки", "Include subfolders"));
        connect(expandFoldersCb_, &QCheckBox::toggled, recursiveCb_, &QCheckBox::setEnabled);
        presets->addWidget(expandFoldersCb_, 0, 4);
        presets->addWidget(recursiveCb_, 1, 4);
        root->addLayout(presets);

        auto *splitter = new QSplitter(Qt::Horizontal);
        splitter->setChildrenCollapsible(false);

        auto *rulesScroll = new QScrollArea;
        rulesScroll->setAccessibleName(pt::tr("Правила перейменування", "Rename rules"));
        rulesScroll->setFrameShape(QFrame::NoFrame);
        rulesScroll->setWidgetResizable(true);
        rulesScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        rulesScroll->setMinimumWidth(240);
        auto *rulesWrap = new QWidget;
        auto *rl = new QVBoxLayout(rulesWrap);
        rl->setSizeConstraint(QLayout::SetMinimumSize);
        rl->setContentsMargins(0, 0, 6, 6);
        rl->setSpacing(10);

        auto *c1 = pt::makeCard();
        auto *c1l = new QVBoxLayout(c1);
        c1l->setContentsMargins(12, 10, 12, 10);
        c1l->setSpacing(7);
        auto *c1t = new QLabel(pt::tr("1. Пошук і заміна", "1. Search & Replace"));
        c1t->setProperty("ptSection", true);
        c1l->addWidget(c1t);

        findEdit_ = new QLineEdit;
        findEdit_->setAccessibleName(pt::tr("Знайти", "Find"));
        findEdit_->setPlaceholderText(pt::tr("Знайти текст або RegEx (напр. ^IMG_(\\d+))", "Find text or RegEx (e.g. ^IMG_(\\d+))"));
        replaceEdit_ = new QLineEdit;
        replaceEdit_->setAccessibleName(pt::tr("Замінити на", "Replace with"));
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
        auto *startLabel = new QLabel(pt::tr("Початок:", "Start:"));
        startLabel->setBuddy(startSpin_);
        auto *stepLabel = new QLabel(pt::tr("Крок:", "Step:"));
        stepLabel->setBuddy(stepSpin_);
        numRow->addWidget(startLabel);
        numRow->addWidget(startSpin_);
        numRow->addWidget(stepLabel);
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
        transformBox_->setAccessibleName(c3t->text());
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

        selectionBar_ = new QWidget;
        auto *selBar = new QHBoxLayout(selectionBar_);
        selBar->setContentsMargins(0, 0, 0, 0);
        countBadge_ = pt::makeBadge(pt::tr("0 файлів", "0 files"));
        changedBadge_ = pt::makeBadge(pt::tr("0 змін", "0 changes"), "ptBadgeAccent");
        auto *selAllBtn = new QPushButton(pt::tr("Усі", "All"));
        selAllBtn->setProperty("ptChip", true);
        auto *selNoneBtn = new QPushButton(pt::tr("Жодного", "None"));
        selNoneBtn->setProperty("ptChip", true);
        auto *openDirBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати", "Reveal"));
        openDirBtn->setToolTip(pt::tr("Показати поточний елемент у Dolphin", "Reveal the current item in Dolphin"));
        openDirBtn->setProperty("ptChip", true);
        selBar->addWidget(countBadge_);
        selBar->addWidget(changedBadge_);
        selBar->addStretch();
        selBar->addWidget(selAllBtn);
        selBar->addWidget(selNoneBtn);
        selBar->addWidget(openDirBtn);
        rightLay->addWidget(selectionBar_);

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
        table_->setAccessibleName(pt::tr("Перегляд перейменувань", "Rename preview"));
        table_->setTextElideMode(Qt::ElideMiddle);
        table_->setTabKeyNavigation(false);
        table_->setHorizontalHeaderLabels({
            "", pt::tr("Було", "Original"), pt::tr("Стане", "New Name"), pt::tr("Стан", "Status")
        });
        table_->verticalHeader()->setVisible(false);
        table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
        table_->setColumnWidth(0, table_->style()->pixelMetric(QStyle::PM_IndicatorWidth) + 24);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);

        viewStack_->addWidget(drop);
        viewStack_->addWidget(table_);
        rightLay->addWidget(viewStack_, 1);

        splitter->addWidget(rightCard);
        splitter->setStretchFactor(0, 0);
        splitter->setStretchFactor(1, 1);
        splitter->setSizes({360, 720});
        root->addWidget(splitter, 1);

        auto *footer = new QHBoxLayout;
        status_ = new QLabel;
        status_->setProperty("ptMuted", true);
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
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
        connect(clearBtn_, &QPushButton::clicked, this, [this] {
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
            const int row = table_->currentRow();
            if (row >= 0) pt::revealInDolphin(files_.at(row).path);
        });
        connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
            if (item->column() != 0) return;
            files_[item->row()].included = item->checkState() == Qt::Checked;
            updatePreview();
        });
        auto *toggle = new QShortcut(QKeySequence(Qt::Key_Space), table_);
        toggle->setContext(Qt::WidgetShortcut);
        connect(toggle, &QShortcut::activated, this, [this] {
            const int row = table_->currentRow();
            if (row < 0) return;
            const bool include = !files_.at(row).included;
            const auto rows = table_->selectionModel()->selectedRows();
            if (rows.isEmpty()) files_[row].included = include;
            else for (const auto &index : rows) files_[index.row()].included = include;
            updatePreview();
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
        const qsizetype before = files_.size();
        QSet<QString> seen;
        for (const auto &f : files_) seen.insert(f.path);

        auto addOne = [&](const QString &p) {
            const QString clean = QDir::cleanPath(QFileInfo(p).absoluteFilePath());
            if (seen.contains(clean) || clean == "/") return;
            struct stat st{};
            if (::lstat(QFile::encodeName(clean).constData(), &st) != 0) return;
            if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode)) return;
            seen.insert(clean);
            files_.append(inspectFile(clean, {st.st_dev, st.st_ino}));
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
        if (!paths.isEmpty() && before == files_.size())
            status_->setText(pt::tr("Немає нових елементів. Щоб перейменувати саму теку, вимкніть «Додавати вміст тек».",
                                    "No new items. To rename a folder itself, turn off Add folder contents."));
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
        const QSignalBlocker blockTable(table_);
        table_->setRowCount(files_.size());
        viewStack_->setCurrentIndex(files_.isEmpty() ? 0 : 1);
        clearBtn_->setEnabled(!files_.isEmpty());
        selectionBar_->setVisible(!files_.isEmpty());
        if (files_.isEmpty()) {
            applyBtn_->setText(pt::tr("Перейменувати", "Apply Rename"));
            applyBtn_->setEnabled(false);
            status_->clear();
            return;
        }
        const RenameRule rule = currentRule();
        QString regexErr;

        QSet<QString> includedSources;
        for (const auto &f : files_) if (f.included) includedSources.insert(f.path);

        countBadge_->setText(pt::tr("Вибрано: %1 / %2", "Checked: %1 / %2").arg(includedSources.size()).arg(files_.size()));

        QHash<QString, int> targetCount;
        ChangedNames previewNames;
        QStringList newNames(files_.size());
        int seq = 0;
        for (int i = 0; i < files_.size(); ++i) {
            if (!files_[i].included) {
                newNames[i] = files_[i].name;
                continue;
            }
            newNames[i] = computeNewName(files_[i], rule, seq++, &regexErr);
            targetCount[QDir(files_[i].dir).filePath(newNames[i])] += 1;
            if (files_[i].name != newNames[i]) previewNames.insert(files_[i].path, newNames[i]);
        }

        QFileIconProvider iconProv;
        int changed = 0, collisions = 0;
        for (int i = 0; i < files_.size(); ++i) {
            const auto &f = files_[i];
            const QString nn = newNames[i];
            const QString dst = QDir(f.dir).filePath(nn);

            auto *check = table_->item(i, 0);
            if (!check) {
                check = new QTableWidgetItem;
                table_->setItem(i, 0, check);
                table_->setItem(i, 1, new QTableWidgetItem);
                table_->setItem(i, 2, new QTableWidgetItem);
                table_->setItem(i, 3, new QTableWidgetItem);
            }
            check->setCheckState(f.included ? Qt::Checked : Qt::Unchecked);
            auto *oldItem = table_->item(i, 1);
            if (oldItem->data(Qt::UserRole).toString() != f.path) {
                check->setData(Qt::AccessibleTextRole, pt::tr("Перейменувати %1", "Rename %1").arg(f.name));
                oldItem->setData(Qt::UserRole, f.path);
                oldItem->setText(f.name);
                oldItem->setIcon(iconProv.icon(QFileInfo(f.path)));
                oldItem->setToolTip(f.path.toHtmlEscaped());
            }
            auto *newItem = table_->item(i, 2);
            newItem->setText(nn);
            newItem->setToolTip(renamedPath(f.path, previewNames).toHtmlEscaped());
            QString stText;
            QIcon statusIcon;

            if (!f.included) {
                stText = pt::tr("Пропущено", "Skipped");
            } else {
                const bool isInvalid = nn.trimmed().isEmpty() || nn == "." || nn == ".." || nn.contains(QChar::Null);
                const bool dupTarget = targetCount.value(dst) > 1;
                const bool existsOutside = (dst != f.path) && !includedSources.contains(dst) &&
                                           entryExistsOrSymlink(dst) && !f.identity.matches(dst);
                if (isInvalid || dupTarget || existsOutside) {
                    ++collisions;
                    stText = isInvalid ? pt::tr("Порожнє ім'я", "Invalid name") : pt::tr("Конфлікт!", "Collision!");
                    statusIcon = QIcon::fromTheme("dialog-error");
                } else if (nn != f.name) {
                    ++changed;
                    stText = pt::tr("Зміниться", "Will rename");
                    statusIcon = QIcon::fromTheme("edit-rename");
                    planned_.append({f.path, dst});
                } else {
                    stText = pt::tr("Без змін", "Unchanged");
                }
            }

            auto *stItem = table_->item(i, 3);
            stItem->setText(stText);
            stItem->setIcon(statusIcon);
        }
        if (table_->currentRow() < 0) table_->setCurrentCell(0, 0);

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
            status_->setText(includedSources.isEmpty()
                ? pt::tr("Позначте елементи для перейменування.", "Check items to rename.")
                : pt::tr("Пробіл — змінити позначки вибраних рядків.", "Space toggles the selected rows."));
            applyBtn_->setEnabled(changed > 0);
        }
    }

    void applyNow() { runRename(RenameDirection::Apply); }
    void undoLast() { runRename(RenameDirection::Undo); }

    void runRename(RenameDirection direction) {
        const bool undoing = direction == RenameDirection::Undo;
        const auto &pairs = undoing ? lastUndo_ : planned_;
        if (pairs.isEmpty()) return;
        auto showError = [&](const QString &message, const QString &details = {}) {
            const QString title = undoing ? pt::tr("Помилка скасування", "Undo Failed")
                                          : pt::tr("Помилка перейменування", "Rename Failed");
            auto *warning = new QMessageBox(details.isEmpty() ? QMessageBox::Warning : QMessageBox::Critical,
                                            title, {}, QMessageBox::Ok, this);
            warning->setAttribute(Qt::WA_DeleteOnClose);
            warning->setTextFormat(Qt::PlainText);
            warning->setText(message);
            if (!details.isEmpty()) warning->setDetailedText(details);
            warning->open();
        };
        // Keep the undo identity even if the user clears the preview and adds other files.
        QHash<QString, EntryIdentity> sources;
        if (undoing) sources = undoSources_;
        else for (const auto &file : std::as_const(files_))
            if (file.included) sources.insert(file.path, file.identity);
        for (const auto &[src, dst] : pairs) {
            const auto id = sources.constFind(src);
            if (id == sources.cend() || !id->matches(src)) {
                showError(pt::tr("Елемент замінено або він недоступний. Імена не змінено: %1",
                                 "Item replaced or unavailable. No names were changed: %1").arg(src));
                return;
            }
        }
        RenameResult result = executeBatchRename(pairs, direction);
        if (!result.error.isEmpty() && result.changed.isEmpty()) {
            updatePreview();
            showError(result.error);
            return;
        }

        undoSources_.clear();
        if (!result.undo.isEmpty()) {
            for (const auto &pair : pairs)
                undoSources_.insert(renamedPath(pair.first, result.changed), sources.value(pair.first));
        }
        lastUndo_ = std::move(result.undo);
        undoBtn_->setEnabled(!lastUndo_.isEmpty());
        for (auto &f : files_) {
            const QString path = renamedPath(f.path, result.changed);
            if (path == f.path) continue;
            const bool included = f.included;
            f = inspectFile(path, f.identity);
            f.included = included;
        }
        updatePreview();
        if (!result.error.isEmpty()) {
            const QString record = saveRecoveryRecord(lastUndo_);
            QString message = result.error + "\n\n" +
                pt::tr("Відкат не завершено. Скористайтеся скасуванням, щоб відновити початкові назви. Перелік шляхів — у подробицях.",
                       "Rollback incomplete. Use Undo to restore the original names. See Details for unrecovered paths.");
            QString details = pt::tr("Невідновлені шляхи (поточний → початковий):",
                                     "Unrecovered paths (current → original):");
            for (const auto &[current, original] : std::as_const(lastUndo_))
                details += "\n" + current + " → " + original;
            message += "\n\n" + (record.isEmpty()
                ? pt::tr("Не вдалося зберегти запис відновлення. Скопіюйте ці шляхи перед закриттям.",
                         "Could not save a recovery record. Copy these paths before closing.")
                : pt::tr("Запис відновлення: %1", "Recovery record: %1").arg(record));
            showError(message, details);
            return;
        }
        status_->setText((undoing ? pt::tr("Скасовано перейменування: %1", "Undid rename for %1 item(s).")
                                  : pt::tr("Успішно перейменовано: %1", "Successfully renamed %1 item(s)."))
                             .arg(result.changed.size()));
    }

    QList<FileMeta> files_;
    RenamePairs planned_;
    RenamePairs lastUndo_;
    QHash<QString, EntryIdentity> undoSources_;
    QWidget *selectionBar_ = nullptr;
    QPushButton *clearBtn_ = nullptr;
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

#ifndef PT_RENAME_TEST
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
#endif
