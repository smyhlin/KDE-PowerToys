#include <QtWidgets>
#include <QtXml/QDomDocument>
#include <QImageReader>
#include <QRegularExpression>
#include <QUuid>
#include <KZip>
#include "../theme_i18n.h"

namespace {

QString transliterateUaToLat(const QString &s) {
    // Official Ukrainian KMU 2010 passport transliteration (simplified word-boundary aware)
    static const QHash<QChar, QString> map = {
        {u'а', "a"}, {u'б', "b"}, {u'в', "v"}, {u'г', "h"}, {u'ґ', "g"},
        {u'д', "d"}, {u'е', "e"}, {u'є', "ie"}, {u'ж', "zh"}, {u'з', "z"},
        {u'и', "y"}, {u'і', "i"}, {u'ї', "i"}, {u'й', "i"}, {u'к', "k"},
        {u'л', "l"}, {u'м', "m"}, {u'н', "n"}, {u'о', "o"}, {u'п', "p"},
        {u'р', "r"}, {u'с', "s"}, {u'т', "t"}, {u'у', "u"}, {u'ф', "f"},
        {u'х', "kh"}, {u'ц', "ts"}, {u'ч', "ch"}, {u'ш', "sh"}, {u'щ', "shch"},
        {u'ь', ""}, {u'ю', "iu"}, {u'я', "ia"}, {u'\'', ""},
        {u'А', "A"}, {u'Б', "B"}, {u'В', "V"}, {u'Г', "H"}, {u'Ґ', "G"},
        {u'Д', "D"}, {u'Е', "E"}, {u'Є', "Ye"}, {u'Ж', "Zh"}, {u'З', "Z"},
        {u'И', "Y"}, {u'І', "I"}, {u'Ї', "Yi"}, {u'Й', "Y"}, {u'К', "K"},
        {u'Л', "L"}, {u'М', "M"}, {u'Н', "N"}, {u'О', "O"}, {u'П', "P"},
        {u'Р', "R"}, {u'С', "S"}, {u'Т', "T"}, {u'У', "U"}, {u'Ф', "F"},
        {u'Х', "Kh"}, {u'Ц', "Ts"}, {u'Ч', "Ch"}, {u'Ш', "Sh"}, {u'Щ', "Shch"},
        {u'Ь', ""}, {u'Ю', "Yu"}, {u'Я', "Ya"},
        // Also handle occasional Russian chars gracefully
        {u'ы', "y"}, {u'э', "e"}, {u'ё', "yo"}, {u'ъ', ""},
        {u'Ы', "Y"}, {u'Э', "E"}, {u'Ё', "Yo"}, {u'Ъ', ""}
    };
    QString out;
    out.reserve(s.size() * 2);
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s[i];
        const bool startOfWord = (i == 0 || !s[i - 1].isLetter());
        if (startOfWord) {
            if (c == u'є') { out += "ye"; continue; }
            if (c == u'ї') { out += "yi"; continue; }
            if (c == u'й') { out += "y"; continue; }
            if (c == u'ю') { out += "yu"; continue; }
            if (c == u'я') { out += "ya"; continue; }
        }
        auto it = map.constFind(c);
        out += (it != map.cend()) ? it.value() : QString(c);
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
            if (newWord) {
                out[i] = out[i].toUpper();
                newWord = false;
            }
        } else {
            newWord = true;
        }
    }
    return out;
}

QString sanitizeFilenamePart(QString s) {
    static const QRegularExpression bad(QStringLiteral(R"([/\\:*?"<>|]+)"));
    s.replace(bad, " ");
    return s.simplified();
}

struct FileMeta {
    QString path;
    QString dir;
    QString name;
    QString stem;
    QString ext; // includes leading dot if any
    QString date;
    QString dims;
    QString title;
    QString author;
};

void readEpubMeta(const QString &path, QString &title, QString &author) {
    KZip zip(path);
    if (!zip.open(QIODevice::ReadOnly)) return;
    const auto *root = zip.directory();
    if (!root) return;

    const auto *contEntry = root->entry("META-INF/container.xml");
    if (!contEntry || !contEntry->isFile()) return;
    QDomDocument contDoc;
    if (!contDoc.setContent(static_cast<const KArchiveFile *>(contEntry)->data())) return;
    const auto rootfiles = contDoc.elementsByTagName("rootfile");
    if (rootfiles.isEmpty()) return;
    const QString opfPath = rootfiles.at(0).toElement().attribute("full-path");
    const auto *opfEntry = root->entry(opfPath);
    if (!opfEntry || !opfEntry->isFile()) return;

    QDomDocument opfDoc;
    if (!opfDoc.setContent(static_cast<const KArchiveFile *>(opfEntry)->data())) return;
    auto findText = [&](const QString &localName) -> QString {
        const auto all = opfDoc.elementsByTagName("*");
        for (int i = 0; i < all.size(); ++i) {
            const auto el = all.at(i).toElement();
            const QString tag = el.tagName();
            if (tag == localName || tag.endsWith(":" + localName)) {
                const QString txt = el.text().simplified();
                if (!txt.isEmpty()) return txt;
            }
        }
        return {};
    };
    title = sanitizeFilenamePart(findText("title"));
    author = sanitizeFilenamePart(findText("creator"));
}

FileMeta inspectFile(const QString &path) {
    QFileInfo fi(path);
    FileMeta m;
    m.path = fi.absoluteFilePath();
    m.dir = fi.absolutePath();
    m.name = fi.fileName();
    if (fi.isDir()) {
        m.stem = fi.fileName();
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
    int transformMode = 0; // 0=none, 1=lower, 2=upper, 3=title, 4=ua->lat, 5=slug
    int startNum = 1;
    int stepNum = 1;
};

QString expandTokens(QString tpl, const FileMeta &m, int num) {
    tpl.replace("{n}", QString::number(num));
    tpl.replace("{0n}", QString("%1").arg(num, 2, 10, QChar('0')));
    tpl.replace("{00n}", QString("%1").arg(num, 3, 10, QChar('0')));
    tpl.replace("{000n}", QString("%1").arg(num, 4, 10, QChar('0')));
    tpl.replace("{date}", m.date);
    tpl.replace("{w}x{h}", m.dims);
    tpl.replace("{title}", m.title);
    tpl.replace("{author}", m.author);
    return tpl;
}

QString computeNewName(const FileMeta &m, const RenameRule &rule, int index, QString *regexError = nullptr) {
    QString target = rule.includeExt ? m.name : m.stem;
    if (!rule.find.isEmpty()) {
        if (rule.useRegex) {
            QRegularExpression::PatternOptions opts = rule.caseSensitive
                ? QRegularExpression::NoPatternOption
                : QRegularExpression::CaseInsensitiveOption;
            QRegularExpression re(rule.find, opts);
            if (!re.isValid()) {
                if (regexError) *regexError = re.errorString();
                return m.name;
            }
            target.replace(re, rule.replace);
        } else {
            target.replace(rule.find, rule.replace,
                           rule.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive);
        }
    }

    const int num = rule.startNum + index * rule.stepNum;
    if (!rule.prefix.isEmpty()) target = expandTokens(rule.prefix, m, num) + target;
    if (!rule.suffix.isEmpty()) target = target + expandTokens(rule.suffix, m, num);

    switch (rule.transformMode) {
        case 1: target = target.toLower(); break;
        case 2: target = target.toUpper(); break;
        case 3: target = toTitleCase(target); break;
        case 4: target = transliterateUaToLat(target); break;
        case 5: target = slugify(target); break;
        default: break;
    }

    QString finalName = rule.includeExt ? target : (target + m.ext);
    finalName.replace('/', '_');
    return finalName.trimmed();
}

bool executeBatchRename(const QList<QPair<QString, QString>> &pairs,
                        QList<QPair<QString, QString>> &executed,
                        QString &errOut) {
    // Two-phase rename via unique temporary names to avoid collisions during swaps/cycles
    struct Step {
        QString src;
        QString tmp;
        QString dst;
    };
    QList<Step> steps;
    const QString tag = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int i = 0;
    for (const auto &[src, dst] : pairs) {
        if (src == dst) continue;
        QFileInfo fi(src);
        steps.append({src, fi.absolutePath() + QString("/.pt-rename-%1-%2.tmp").arg(tag).arg(i++), dst});
    }
    if (steps.isEmpty()) return true;

    // Phase 1: src -> tmp
    QList<Step> movedToTmp;
    for (const auto &st : steps) {
        if (!QFile::rename(st.src, st.tmp)) {
            errOut = pt::tr("Не вдалося перейменувати %1", "Failed to rename %1").arg(st.src);
            for (int j = movedToTmp.size() - 1; j >= 0; --j) {
                QFile::rename(movedToTmp[j].tmp, movedToTmp[j].src);
            }
            return false;
        }
        movedToTmp.append(st);
    }

    // Phase 2: tmp -> dst
    QList<Step> movedToDst;
    for (const auto &st : movedToTmp) {
        if (!QFile::rename(st.tmp, st.dst)) {
            errOut = pt::tr("Не вдалося завершити перейменування у %1", "Failed to finalize rename to %1").arg(st.dst);
            // Rollback
            for (int j = movedToDst.size() - 1; j >= 0; --j) {
                QFile::rename(movedToDst[j].dst, movedToDst[j].tmp);
            }
            for (int j = movedToTmp.size() - 1; j >= 0; --j) {
                QFile::rename(movedToTmp[j].tmp, movedToTmp[j].src);
            }
            return false;
        }
        movedToDst.append(st);
        executed.append({st.src, st.dst});
    }
    return true;
}

class RenameWindow final : public QWidget {
public:
    explicit RenameWindow(const QStringList &initialPaths) {
        setWindowTitle(pt::tr("PowerRename — Пакетне перейменування", "PowerRename — Batch File Renamer"));
        setWindowIcon(QIcon::fromTheme("edit-rename"));
        resize(920, 620);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(10);

        // Top toolbar
        auto *top = new QHBoxLayout();
        auto *title = new QLabel(pt::tr("PowerRename", "PowerRename"));
        QFont tf = title->font();
        tf.setPointSize(tf.pointSize() + 4);
        tf.setBold(true);
        title->setFont(tf);
        auto *addFilesBtn = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Додати файли…", "Add Files…"));
        auto *addDirBtn = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Додати теку…", "Add Folder…"));
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        top->addWidget(title, 1);
        top->addWidget(addFilesBtn);
        top->addWidget(addDirBtn);
        top->addWidget(clearBtn);
        root->addLayout(top);

        // Rules form
        auto *rulesBox = new QGroupBox(pt::tr("Правила перейменування", "Rename Rules"));
        auto *grid = new QGridLayout(rulesBox);
        grid->setSpacing(8);

        findEdit_ = new QLineEdit();
        findEdit_->setPlaceholderText(pt::tr("Знайти (текст або RegEx)…", "Find (plain text or RegEx)…"));
        replaceEdit_ = new QLineEdit();
        replaceEdit_->setPlaceholderText(pt::tr("Замінити на (підтримує \\1 у RegEx)…", "Replace with (supports \\1 in RegEx)…"));

        regexCb_ = new QCheckBox(pt::tr("RegEx", "RegEx"));
        caseCb_ = new QCheckBox(pt::tr("Регістр", "Case-sensitive"));
        extCb_ = new QCheckBox(pt::tr("Включати розширення", "Include extension"));

        prefixEdit_ = new QLineEdit();
        prefixEdit_->setPlaceholderText(pt::tr("Напр.: {00n}_ або {date}_", "e.g. {00n}_ or {date}_"));
        suffixEdit_ = new QLineEdit();
        suffixEdit_->setPlaceholderText(pt::tr("Напр.: _{w}x{h} або _{author}", "e.g. _{w}x{h} or _{author}"));

        transformBox_ = new QComboBox();
        transformBox_->addItem(pt::tr("Без зміни регістру", "Keep original"), 0);
        transformBox_->addItem(pt::tr("усі малі (lowercase)", "lowercase"), 1);
        transformBox_->addItem(pt::tr("УСІ ВЕЛИКІ (UPPERCASE)", "UPPERCASE"), 2);
        transformBox_->addItem(pt::tr("З Великої Літери (Title Case)", "Title Case"), 3);
        transformBox_->addItem(pt::tr("UA → Latin (Транслітерація)", "UA → Latin Transliteration"), 4);
        transformBox_->addItem(pt::tr("URL Slug (kebab-case)", "URL Slug (ascii-kebab-case)"), 5);

        startSpin_ = new QSpinBox();
        startSpin_->setRange(0, 999999);
        startSpin_->setValue(1);
        stepSpin_ = new QSpinBox();
        stepSpin_->setRange(1, 1000);
        stepSpin_->setValue(1);

        grid->addWidget(new QLabel(pt::tr("Знайти:", "Find:")), 0, 0);
        grid->addWidget(findEdit_, 0, 1);
        grid->addWidget(new QLabel(pt::tr("Замінити:", "Replace:")), 0, 2);
        grid->addWidget(replaceEdit_, 0, 3);

        auto *optRow = new QHBoxLayout();
        optRow->addWidget(regexCb_);
        optRow->addWidget(caseCb_);
        optRow->addWidget(extCb_);
        optRow->addStretch();
        grid->addLayout(optRow, 1, 1, 1, 3);

        grid->addWidget(new QLabel(pt::tr("Префікс:", "Prefix:")), 2, 0);
        grid->addWidget(prefixEdit_, 2, 1);
        grid->addWidget(new QLabel(pt::tr("Суфікс:", "Suffix:")), 2, 2);
        grid->addWidget(suffixEdit_, 2, 3);

        grid->addWidget(new QLabel(pt::tr("Перетворення:", "Transform:")), 3, 0);
        grid->addWidget(transformBox_, 3, 1);

        auto *numRow = new QHBoxLayout();
        numRow->addWidget(new QLabel(pt::tr("Початок:", "Start:")));
        numRow->addWidget(startSpin_);
        numRow->addWidget(new QLabel(pt::tr("Крок:", "Step:")));
        numRow->addWidget(stepSpin_);
        numRow->addStretch();
        grid->addLayout(numRow, 3, 2, 1, 2);

        auto *tokenHint = new QLabel(pt::tr(
            "Токени для префікса/суфікса: {n}, {0n}, {00n}, {date}, {w}x{h} (зображення), {title}, {author} (EPUB).",
            "Prefix/suffix tokens: {n}, {0n}, {00n}, {date}, {w}x{h} (images), {title}, {author} (EPUB)."));
        tokenHint->setWordWrap(true);
        grid->addWidget(tokenHint, 4, 0, 1, 4);

        root->addWidget(rulesBox);

        // Live preview table
        table_ = new QTableWidget(0, 3);
        table_->setHorizontalHeaderLabels({
            pt::tr("Було", "Original"),
            pt::tr("Стане", "New Name"),
            pt::tr("Стан", "Status")
        });
        table_->verticalHeader()->setVisible(false);
        table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        root->addWidget(table_, 1);

        // Footer
        auto *footer = new QHBoxLayout();
        status_ = new QLabel();
        undoBtn_ = new QPushButton(QIcon::fromTheme("edit-undo"), pt::tr("Скасувати останнє", "Undo Last Rename"));
        undoBtn_->setEnabled(false);
        applyBtn_ = new QPushButton(QIcon::fromTheme("dialog-ok-apply"), pt::tr("Перейменувати", "Apply Rename"));
        applyBtn_->setDefault(true);
        footer->addWidget(status_, 1);
        footer->addWidget(undoBtn_);
        footer->addWidget(applyBtn_);
        root->addLayout(footer);

        auto bind = [this] { updatePreview(); };
        connect(findEdit_, &QLineEdit::textChanged, this, bind);
        connect(replaceEdit_, &QLineEdit::textChanged, this, bind);
        connect(prefixEdit_, &QLineEdit::textChanged, this, bind);
        connect(suffixEdit_, &QLineEdit::textChanged, this, bind);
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
            if (!dir.isEmpty()) {
                QDir d(dir);
                QStringList entries;
                for (const auto &fi : d.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name)) {
                    entries << fi.absoluteFilePath();
                }
                addPaths(entries);
            }
        });
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            files_.clear();
            updatePreview();
        });
        connect(applyBtn_, &QPushButton::clicked, this, &RenameWindow::applyNow);
        connect(undoBtn_, &QPushButton::clicked, this, &RenameWindow::undoLast);

        addPaths(initialPaths);
    }

private:
    void addPaths(const QStringList &paths) {
        QSet<QString> seen;
        for (const auto &f : files_) seen.insert(f.path);
        for (const QString &p : paths) {
            QFileInfo fi(p);
            if (!fi.exists()) continue;
            const QString abs = fi.absoluteFilePath();
            if (seen.contains(abs)) continue;
            seen.insert(abs);
            files_.append(inspectFile(abs));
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
        r.transformMode = transformBox_->currentData().toInt();
        r.startNum = startSpin_->value();
        r.stepNum = stepSpin_->value();
        return r;
    }

    void updatePreview() {
        planned_.clear();
        table_->setRowCount(files_.size());
        const RenameRule rule = currentRule();
        QString regexErr;

        QSet<QString> sourcePaths;
        for (const auto &f : files_) sourcePaths.insert(f.path);

        QHash<QString, int> targetCount;
        QStringList newNames;
        newNames.reserve(files_.size());
        for (int i = 0; i < files_.size(); ++i) {
            const QString nn = computeNewName(files_[i], rule, i, &regexErr);
            newNames.append(nn);
            targetCount[files_[i].dir + "/" + nn] += 1;
        }

        int changed = 0;
        int collisions = 0;
        for (int i = 0; i < files_.size(); ++i) {
            const auto &f = files_[i];
            const QString nn = newNames[i];
            const QString dst = f.dir + "/" + nn;

            auto *oldItem = new QTableWidgetItem(f.name);
            auto *newItem = new QTableWidgetItem(nn);
            QString stText;
            QColor stColor;

            const bool isInvalid = nn.isEmpty() || nn == "." || nn == "..";
            const bool dupTarget = targetCount.value(dst) > 1;
            const bool existsOutside = (dst != f.path) && !sourcePaths.contains(dst) && QFileInfo::exists(dst);

            if (isInvalid || dupTarget || existsOutside) {
                ++collisions;
                stText = isInvalid ? pt::tr("Порожнє ім'я", "Invalid name")
                                   : pt::tr("Конфлікт!", "Collision!");
                stColor = QColor("#e74c3c");
            } else if (nn != f.name) {
                ++changed;
                stText = pt::tr("Зміниться", "Will rename");
                stColor = QColor("#2ecc71");
                planned_.append({f.path, dst});
            } else {
                stText = pt::tr("Без змін", "Unchanged");
                stColor = palette().color(QPalette::PlaceholderText);
            }

            auto *stItem = new QTableWidgetItem(stText);
            stItem->setForeground(stColor);
            if (nn != f.name && !isInvalid && !dupTarget && !existsOutside) {
                QFont bf = newItem->font();
                bf.setBold(true);
                newItem->setFont(bf);
            }

            table_->setItem(i, 0, oldItem);
            table_->setItem(i, 1, newItem);
            table_->setItem(i, 2, stItem);
        }

        if (!regexErr.isEmpty()) {
            status_->setText(pt::tr("Помилка RegEx: %1", "RegEx error: %1").arg(regexErr));
            applyBtn_->setEnabled(false);
        } else if (collisions > 0) {
            status_->setText(pt::tr("Конфліктів імен: %1 — виправте правило перед застосуванням.",
                                    "%1 name collision(s) — fix rule before applying.").arg(collisions));
            applyBtn_->setEnabled(false);
        } else {
            status_->setText(pt::tr("Файлів: %1 · Буде перейменовано: %2", "Files: %1 · Will rename: %2")
                                 .arg(files_.size()).arg(changed));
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
        for (const auto &[src, dst] : executed) {
            lastUndo_.append({dst, src});
            renamedMap.insert(src, dst);
        }
        undoBtn_->setEnabled(!lastUndo_.isEmpty());
        for (auto &f : files_) {
            if (renamedMap.contains(f.path)) {
                f = inspectFile(renamedMap.value(f.path));
            }
        }
        updatePreview();
        status_->setText(pt::tr("Успішно перейменовано файлів: %1", "Renamed %1 file(s).").arg(executed.size()));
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
                f = inspectFile(restoredMap.value(f.path));
            }
        }
        lastUndo_.clear();
        undoBtn_->setEnabled(false);
        updatePreview();
        status_->setText(pt::tr("Скасовано перейменування для %1 файлів.", "Undid rename for %1 file(s).").arg(executed.size()));
    }

    QList<FileMeta> files_;
    QList<QPair<QString, QString>> planned_;
    QList<QPair<QString, QString>> lastUndo_;
    QLineEdit *findEdit_ = nullptr;
    QLineEdit *replaceEdit_ = nullptr;
    QCheckBox *regexCb_ = nullptr;
    QCheckBox *caseCb_ = nullptr;
    QCheckBox *extCb_ = nullptr;
    QLineEdit *prefixEdit_ = nullptr;
    QLineEdit *suffixEdit_ = nullptr;
    QComboBox *transformBox_ = nullptr;
    QSpinBox *startSpin_ = nullptr;
    QSpinBox *stepSpin_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *status_ = nullptr;
    QPushButton *undoBtn_ = nullptr;
    QPushButton *applyBtn_ = nullptr;
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-rename");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyTheme(app);

    const QStringList args = app.arguments();
    if (args.contains("--test-slug") && args.size() >= 3) {
        const int idx = args.indexOf("--test-slug");
        QTextStream(stdout) << slugify(args.value(idx + 1)) << '\n';
        return 0;
    }

    QStringList paths;
    for (int i = 1; i < args.size(); ++i) {
        if (!args[i].startsWith("--")) paths << args[i];
    }

    RenameWindow w(paths);
    w.show();
    return app.exec();
}
