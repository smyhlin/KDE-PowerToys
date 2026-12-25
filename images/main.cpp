#include <QtWidgets>
#include "../ui_kit.h"

namespace {

QString uniqueSibling(const QFileInfo &src, const QString &tag, const QString &ext) {
    for (int n = 1; n < 10000; ++n) {
        const QString num = n == 1 ? QString() : QString("-%1").arg(n);
        const QString dest = src.dir().filePath(QString("%1-%2%3.%4").arg(src.completeBaseName(), tag, num, ext));
        if (!QFileInfo::exists(dest)) return dest;
    }
    return {};
}

QImage floodCutBackground(const QImage &src, int tolerance) {
    QImage out = src.convertToFormat(QImage::Format_RGBA8888);
    const int w = out.width(), h = out.height();
    if (w < 4 || h < 4) return out;
    const QRgb c0 = out.pixel(0, 0);
    auto close = [&](QRgb c) {
        return qAbs(qRed(c) - qRed(c0)) + qAbs(qGreen(c) - qGreen(c0)) + qAbs(qBlue(c) - qBlue(c0)) <= tolerance;
    };
    QVector<bool> vis(w * h, false);
    QQueue<QPoint> q;
    auto push = [&](int x, int y) {
        if (x >= 0 && y >= 0 && x < w && y < h && !vis[y * w + x] && close(out.pixel(x, y))) {
            vis[y * w + x] = true;
            q.enqueue({x, y});
        }
    };
    for (int x = 0; x < w; ++x) { push(x, 0); push(x, h - 1); }
    for (int y = 0; y < h; ++y) { push(0, y); push(w - 1, y); }
    while (!q.isEmpty()) {
        const QPoint pt = q.dequeue();
        out.setPixel(pt, qRgba(0, 0, 0, 0));
        push(pt.x() + 1, pt.y()); push(pt.x() - 1, pt.y());
        push(pt.x(), pt.y() + 1); push(pt.x(), pt.y() - 1);
    }
    return out;
}

bool compressToTarget(QImage img, const QString &outPath, qint64 limitBytes) {
    while (true) {
        int lo = 1, hi = 100;
        QByteArray best;
        while (lo <= hi) {
            const int q = (lo + hi) / 2;
            QByteArray buf;
            QBuffer dev(&buf);
            dev.open(QIODevice::WriteOnly);
            if (!img.save(&dev, "WEBP", q)) return false;
            if (buf.size() <= limitBytes) { best = buf; lo = q + 1; }
            else hi = q - 1;
        }
        if (!best.isEmpty()) {
            QSaveFile f(outPath);
            if (!f.open(QIODevice::WriteOnly)) return false;
            f.write(best);
            return f.commit();
        }
        if (img.width() <= 1 && img.height() <= 1) return false;
        img = img.scaled(qMax(1, img.width() * 3 / 4), qMax(1, img.height() * 3 / 4),
                         Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
}

class ImageStudio : public QWidget {
    Q_OBJECT
    QStringList files_;
    QImage curImg_;
    QString lastOut_;

    QStackedWidget *mainStack_ = nullptr;
    QListWidget *queueList_ = nullptr;
    QLabel *previewLbl_ = nullptr, *metaLbl_ = nullptr, *statusLbl_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QComboBox *fmtBox_ = nullptr;
    QSlider *qualSlider_ = nullptr, *tolSlider_ = nullptr;
    QLabel *qualLbl_ = nullptr, *tolLbl_ = nullptr;
    QCheckBox *resizeCb_ = nullptr, *stripCb_ = nullptr;
    QSpinBox *maxDimSpin_ = nullptr, *targetKbSpin_ = nullptr;
    QComboBox *scaleBox_ = nullptr;
    QLineEdit *ocrLangEdit_ = nullptr;
    QPlainTextEdit *ocrOut_ = nullptr;
    QProgressBar *progBar_ = nullptr;
    QPushButton *revealBtn_ = nullptr;

    void addFiles(const QStringList &paths) {
        for (const QString &p : paths) {
            if (!QFileInfo(p).isFile() || files_.contains(p)) continue;
            QImageReader r(p);
            r.setAutoTransform(true);
            const QSize sz = r.size();
            r.setScaledSize({48, 48});
            const QImage th = r.read();
            files_ << p;
            auto *it = new QListWidgetItem(
                th.isNull() ? QIcon::fromTheme("image-x-generic") : QIcon(QPixmap::fromImage(th)),
                QString("%1\n%2×%3 · %4").arg(QFileInfo(p).fileName()).arg(sz.width()).arg(sz.height()).arg(pt::formatBytes(QFileInfo(p).size())));
            it->setData(Qt::UserRole, p);
            queueList_->addItem(it);
        }
        mainStack_->setCurrentIndex(files_.isEmpty() ? 0 : 1);
        if (!files_.isEmpty() && queueList_->currentRow() < 0) queueList_->setCurrentRow(0);
    }

    void showPreview(const QImage &overrideImg = {}) {
        const QImage &img = overrideImg.isNull() ? curImg_ : overrideImg;
        if (img.isNull()) { previewLbl_->clear(); return; }
        previewLbl_->setPixmap(pt::compositeOnCheckerboard(img, {440, 340}));
    }

    void selectRow(int r) {
        if (r < 0 || r >= queueList_->count()) return;
        const QString p = queueList_->item(r)->data(Qt::UserRole).toString();
        QImageReader reader(p);
        reader.setAutoTransform(true);
        curImg_ = reader.read();
        metaLbl_->setText(QString("<b>%1</b>  ·  %2×%3  ·  %4")
                              .arg(QFileInfo(p).fileName().toHtmlEscaped())
                              .arg(curImg_.width()).arg(curImg_.height()).arg(pt::formatBytes(QFileInfo(p).size())));
        showPreview();
    }

    void runBatch(bool allFiles) {
        QStringList targets;
        if (allFiles) targets = files_;
        else if (auto *it = queueList_->currentItem()) targets << it->data(Qt::UserRole).toString();
        if (targets.isEmpty()) return;

        const int tab = tabs_->currentIndex();
        progBar_->setRange(0, targets.size());
        progBar_->setValue(0);
        int ok = 0;

        for (int i = 0; i < targets.size(); ++i) {
            const QString srcPath = targets[i];
            QFileInfo fi(srcPath);
            QImageReader r(srcPath);
            r.setAutoTransform(true);
            QImage img = r.read();
            if (img.isNull()) continue;

            if (tab == 0) { // Convert / Resize / Strip EXIF
                if (resizeCb_->isChecked()) {
                    const int m = maxDimSpin_->value();
                    if (img.width() > m || img.height() > m)
                        img = img.scaled(m, m, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
                const QString fmt = fmtBox_->currentData().toString();
                const QString dst = uniqueSibling(fi, stripCb_->isChecked() ? "clean" : fmt, fmt);
                if (img.save(dst, fmt.toUpper().toLatin1().constData(), qualSlider_->value())) {
                    lastOut_ = dst; ++ok;
                }
            } else if (tab == 1) { // Target Size WebP
                const QString dst = uniqueSibling(fi, QString("%1kb").arg(targetKbSpin_->value()), "webp");
                if (compressToTarget(img, dst, qint64(targetKbSpin_->value()) * 1024LL)) {
                    lastOut_ = dst; ++ok;
                }
            } else if (tab == 2) { // Background Cut
                QImage cut = floodCutBackground(img, tolSlider_->value());
                const QString dst = uniqueSibling(fi, "nobg", "png");
                if (cut.save(dst, "PNG")) { lastOut_ = dst; ++ok; }
            } else if (tab == 3) { // Upscale
                const int factor = scaleBox_->currentData().toInt();
                const QString dst = uniqueSibling(fi, QString("%1x").arg(factor), "png");
                bool done = false;
                if (factor == 4 && !QStandardPaths::findExecutable("realesrgan-ncnn-vulkan").isEmpty()) {
                    QProcess p;
                    p.start("realesrgan-ncnn-vulkan", {"-i", srcPath, "-o", dst, "-s", "4"});
                    done = p.waitForFinished(120000) && p.exitCode() == 0 && QFileInfo::exists(dst);
                }
                if (!done) {
                    QImage up = img.scaled(img.size() * factor, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                    done = up.save(dst, "PNG");
                }
                if (done) { lastOut_ = dst; ++ok; }
            } else if (tab == 4) { // OCR
                QTemporaryFile tmp(QDir::tempPath() + "/pt-img-ocr-XXXXXX.png");
                if (tmp.open() && img.save(&tmp, "PNG")) {
                    tmp.close();
                    QProcess p;
                    p.start("tesseract", {tmp.fileName(), "stdout", "-l", ocrLangEdit_->text().trimmed()});
                    if (p.waitForFinished(60000) && p.exitCode() == 0) {
                        const QString txt = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
                        ocrOut_->setPlainText(txt);
                        const QString dst = uniqueSibling(fi, "ocr", "txt");
                        QSaveFile f(dst);
                        if (f.open(QIODevice::WriteOnly)) { f.write(txt.toUtf8()); f.commit(); lastOut_ = dst; ++ok; }
                    }
                }
            }
            progBar_->setValue(i + 1);
            QApplication::processEvents();
        }
        revealBtn_->setEnabled(!lastOut_.isEmpty());
        statusLbl_->setText(pt::tr("Оброблено: %1 з %2 · Останній: %3", "Processed %1 of %2 · Last: %3")
                                .arg(ok).arg(targets.size()).arg(QFileInfo(lastOut_).fileName()));
    }

public:
    ImageStudio(const QStringList &initialFiles, int initialTab) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("Студія зображень · KDE PowerToys", "Image Studio · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("image-x-generic"));
        resize(1080, 680);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        auto *addBtn = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Додати фото…", "Add Images…"));
        auto *clearBtn = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        root->addWidget(pt::makeHeader(
            "image-x-generic",
            pt::tr("Студія зображень", "Image Studio"),
            pt::tr("Конвертація PNG/WebP/AVIF/JPEG, стиснення до точного розміру, видалення фону з живим прев’ю, масштабування та OCR",
                   "Convert PNG/WebP/AVIF/JPEG, target-size compression, live background removal preview, upscaling & OCR"),
            {addBtn, clearBtn}));

        mainStack_ = new QStackedWidget;
        auto *drop = new pt::DropArea(
            "image-x-generic",
            pt::tr("Перетягніть зображення сюди", "Drop images here"),
            pt::tr("PNG, JPEG, WebP, AVIF, BMP, TIFF · Оригінали ніколи не змінюються.",
                   "PNG, JPEG, WebP, AVIF, BMP, TIFF · Originals are never overwritten."));
        drop->onDropped = [this](const QStringList &p) { addFiles(p); };
        drop->onClicked = [this] { addFiles(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати зображення", "Select Images"))); };
        mainStack_->addWidget(drop);

        auto *work = new QWidget;
        auto *wl = new QVBoxLayout(work);
        wl->setContentsMargins(0, 0, 0, 0);
        wl->setSpacing(10);

        auto *split = new QSplitter(Qt::Horizontal);
        split->setChildrenCollapsible(false);

        // Left: Queue
        auto *qCard = pt::makeCard();
        qCard->setMinimumWidth(210);
        qCard->setMaximumWidth(260);
        auto *ql = new QVBoxLayout(qCard);
        ql->setContentsMargins(10, 10, 10, 10);
        auto *qt = new QLabel(pt::tr("Черга зображень", "Image Queue")); qt->setProperty("ptSection", true);
        queueList_ = new QListWidget; queueList_->setIconSize({42, 42}); queueList_->setSpacing(3);
        ql->addWidget(qt); ql->addWidget(queueList_, 1);
        split->addWidget(qCard);

        // Center: Live Preview on Checkerboard
        auto *pCard = pt::makeCard();
        auto *pl = new QVBoxLayout(pCard);
        pl->setContentsMargins(12, 12, 12, 12);
        pl->setSpacing(8);
        metaLbl_ = new QLabel;
        auto *chk = pt::makeCheckerboardPreview(previewLbl_, 320);
        pl->addWidget(metaLbl_);
        pl->addWidget(chk, 1);
        split->addWidget(pCard);

        // Right: Tools Tabs
        auto *tCard = pt::makeCard();
        tCard->setMinimumWidth(320);
        tCard->setMaximumWidth(370);
        auto *tl = new QVBoxLayout(tCard);
        tl->setContentsMargins(10, 10, 10, 10);

        tabs_ = new QTabWidget;

        // Tab 0: Convert & Resize
        auto *t0 = new QWidget;
        auto *f0 = new QFormLayout(t0);
        f0->setSpacing(9);
        fmtBox_ = new QComboBox;
        fmtBox_->addItem("WebP (modern web)", "webp");
        fmtBox_->addItem("PNG (lossless)", "png");
        fmtBox_->addItem("AVIF (ultra-compact)", "avif");
        fmtBox_->addItem("JPEG", "jpg");
        auto *qRow = new QHBoxLayout;
        qualSlider_ = new QSlider(Qt::Horizontal); qualSlider_->setRange(10, 100); qualSlider_->setValue(88);
        qualLbl_ = new QLabel("88%");
        connect(qualSlider_, &QSlider::valueChanged, this, [this](int v) { qualLbl_->setText(QString("%1%").arg(v)); });
        qRow->addWidget(qualSlider_, 1); qRow->addWidget(qualLbl_);
        resizeCb_ = new QCheckBox(pt::tr("Зменшити до макс. сторони:", "Resize max side:"));
        maxDimSpin_ = new QSpinBox; maxDimSpin_->setRange(64, 8192); maxDimSpin_->setValue(1920); maxDimSpin_->setSuffix(" px");
        stripCb_ = new QCheckBox(pt::tr("Очистити EXIF / метадані", "Strip EXIF / metadata"));
        stripCb_->setChecked(true);
        f0->addRow(pt::tr("Формат:", "Format:"), fmtBox_);
        f0->addRow(pt::tr("Якість:", "Quality:"), qRow);
        f0->addRow(resizeCb_, maxDimSpin_);
        f0->addRow(stripCb_);
        tabs_->addTab(t0, pt::tr("Формат", "Convert"));

        // Tab 1: Target Size
        auto *t1 = new QWidget;
        auto *l1 = new QVBoxLayout(t1);
        targetKbSpin_ = new QSpinBox; targetKbSpin_->setRange(10, 50000); targetKbSpin_->setValue(500); targetKbSpin_->setSuffix(" KB");
        auto *chips1 = new QHBoxLayout;
        for (int kb : {100, 250, 500, 1024}) {
            auto *b = new QPushButton(kb >= 1024 ? "1 MB" : QString("%1 KB").arg(kb));
            b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, [this, kb] { targetKbSpin_->setValue(kb); });
            chips1->addWidget(b);
        }
        l1->addWidget(new QLabel(pt::tr("Стиснути у WebP до точного ліміту:", "Optimize WebP to exact target size:")));
        l1->addLayout(chips1);
        l1->addWidget(targetKbSpin_);
        l1->addStretch();
        tabs_->addTab(t1, pt::tr("Розмір", "Compress"));

        // Tab 2: Background Cut (with LIVE checkerboard preview!)
        auto *t2 = new QWidget;
        auto *l2 = new QVBoxLayout(t2);
        auto *tolRow = new QHBoxLayout;
        tolSlider_ = new QSlider(Qt::Horizontal); tolSlider_->setRange(10, 140); tolSlider_->setValue(52);
        tolLbl_ = new QLabel("52");
        tolRow->addWidget(new QLabel(pt::tr("Поріг:", "Tolerance:")));
        tolRow->addWidget(tolSlider_, 1);
        tolRow->addWidget(tolLbl_);
        auto *prevCutBtn = new QPushButton(QIcon::fromTheme("document-preview"), pt::tr("Попередній перегляд вирізу", "Live Cut Preview"));
        connect(tolSlider_, &QSlider::valueChanged, this, [this](int v) { tolLbl_->setText(QString::number(v)); });
        connect(prevCutBtn, &QPushButton::clicked, this, [this] {
            if (!curImg_.isNull()) showPreview(floodCutBackground(curImg_, tolSlider_->value()));
        });
        auto *resetPrevBtn = new QPushButton(pt::tr("Показати оригінал", "Show Original"));
        resetPrevBtn->setProperty("ptChip", true);
        connect(resetPrevBtn, &QPushButton::clicked, this, [this] { showPreview(); });
        l2->addLayout(tolRow);
        l2->addWidget(prevCutBtn);
        l2->addWidget(resetPrevBtn);
        l2->addStretch();
        tabs_->addTab(t2, pt::tr("Фон", "Cut BG"));

        // Tab 3: Upscale
        auto *t3 = new QWidget;
        auto *f3 = new QFormLayout(t3);
        scaleBox_ = new QComboBox;
        scaleBox_->addItem("2× Lanczos Smooth", 2);
        scaleBox_->addItem("4× (RealESRGAN AI / Lanczos)", 4);
        f3->addRow(pt::tr("Масштаб:", "Scale:"), scaleBox_);
        tabs_->addTab(t3, pt::tr("Апскейл", "Upscale"));

        // Tab 4: OCR
        auto *t4 = new QWidget;
        auto *l4 = new QVBoxLayout(t4);
        ocrLangEdit_ = new QLineEdit("ukr+eng+rus");
        ocrOut_ = new QPlainTextEdit;
        ocrOut_->setPlaceholderText(pt::tr("Розпізнаний текст з’явиться тут…", "Recognized text will appear here…"));
        auto *copyOcr = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати текст", "Copy Text"));
        connect(copyOcr, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(ocrOut_->toPlainText()); });
        l4->addWidget(new QLabel(pt::tr("Мови Tesseract:", "Tesseract languages:")));
        l4->addWidget(ocrLangEdit_);
        l4->addWidget(ocrOut_, 1);
        l4->addWidget(copyOcr);
        tabs_->addTab(t4, "OCR");

        tabs_->setCurrentIndex(qBound(0, initialTab, tabs_->count() - 1));
        tl->addWidget(tabs_, 1);
        split->addWidget(tCard);

        split->setStretchFactor(0, 0);
        split->setStretchFactor(1, 1);
        split->setStretchFactor(2, 0);
        wl->addWidget(split, 1);

        progBar_ = new QProgressBar;
        progBar_->setValue(0);
        wl->addWidget(progBar_);
        mainStack_->addWidget(work);
        root->addWidget(mainStack_, 1);

        // Footer
        auto *footer = new QHBoxLayout;
        statusLbl_ = new QLabel(pt::tr("Готово · оригінали ніколи не перезаписуються.", "Ready · originals are never overwritten."));
        statusLbl_->setProperty("ptMuted", true);
        revealBtn_ = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати результат", "Reveal Output"));
        revealBtn_->setEnabled(false);
        auto *runOneBtn = new QPushButton(QIcon::fromTheme("dialog-ok-apply"), pt::tr("Обробити вибране", "Run Selected"));
        auto *runAllBtn = new QPushButton(QIcon::fromTheme("media-playback-start"), pt::tr("Обробити всі", "Run All"));
        runAllBtn->setProperty("ptPrimary", true);
        footer->addWidget(statusLbl_, 1);
        footer->addWidget(revealBtn_);
        footer->addWidget(runOneBtn);
        footer->addWidget(runAllBtn);
        root->addLayout(footer);

        connect(addBtn, &QPushButton::clicked, this, [this] {
            addFiles(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати зображення", "Select Images")));
        });
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            files_.clear(); queueList_->clear(); curImg_ = {}; mainStack_->setCurrentIndex(0);
        });
        connect(queueList_, &QListWidget::currentRowChanged, this, &ImageStudio::selectRow);
        connect(runOneBtn, &QPushButton::clicked, this, [this] { runBatch(false); });
        connect(runAllBtn, &QPushButton::clicked, this, [this] { runBatch(true); });
        connect(revealBtn_, &QPushButton::clicked, this, [this] { pt::revealInDolphin(lastOut_); });

        addFiles(initialFiles);
    }

protected:
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override {
        QStringList ps;
        for (const QUrl &u : e->mimeData()->urls()) if (u.isLocalFile()) ps << u.toLocalFile();
        addFiles(ps);
        e->acceptProposedAction();
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("pt-images");
    app.setDesktopFileName("local.kde-powertoys");
    pt::applyModernStyle(app);

    int tab = 0;
    QStringList files;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == "--compress") tab = 1;
        else if (a == "--cut") tab = 2;
        else if (a == "--upscale") tab = 3;
        else if (a == "--ocr") tab = 4;
        else if (!a.startsWith("--")) files << a;
    }

    ImageStudio w(files, tab);
    w.show();
    return app.exec();
}

#include "main.moc"
