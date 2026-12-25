#include <QtWidgets>
#include <vector>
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
    const size_t total = size_t(w) * size_t(h);
    if (total > 120000000ULL) return out; // safety guard against huge allocations

    // Pick first opaque border pixel as reference color (don't treat transparent (0,0) as opaque black!)
    auto pixelAt = [&](int x, int y) -> const uchar * { return out.constScanLine(y) + size_t(x) * 4; };
    uchar refR = 0, refG = 0, refB = 0;
    bool foundRef = false;
    auto tryRef = [&](int x, int y) {
        if (foundRef) return;
        const uchar *px = pixelAt(x, y);
        if (px[3] >= 128) { refR = px[0]; refG = px[1]; refB = px[2]; foundRef = true; }
    };
    for (int x = 0; x < w && !foundRef; ++x) { tryRef(x, 0); tryRef(x, h - 1); }
    for (int y = 0; y < h && !foundRef; ++y) { tryRef(0, y); tryRef(w - 1, y); }
    if (!foundRef) return out;

    auto close = [&](const uchar *px) {
        if (px[3] < 16) return true; // traverse already-transparent border
        return qAbs(int(px[0]) - int(refR)) + qAbs(int(px[1]) - int(refG)) + qAbs(int(px[2]) - int(refB)) <= tolerance;
    };

    std::vector<uint8_t> vis(total, 0);
    QQueue<QPoint> q;
    auto push = [&](int x, int y) {
        if (x >= 0 && y >= 0 && x < w && y < h) {
            const size_t idx = size_t(y) * size_t(w) + size_t(x);
            if (!vis[idx] && close(pixelAt(x, y))) {
                vis[idx] = 1;
                q.enqueue({x, y});
            }
        }
    };
    for (int x = 0; x < w; ++x) { push(x, 0); push(x, h - 1); }
    for (int y = 0; y < h; ++y) { push(0, y); push(w - 1, y); }
    while (!q.isEmpty()) {
        const QPoint pt = q.dequeue();
        uchar *px = out.scanLine(pt.y()) + size_t(pt.x()) * 4;
        px[0] = px[1] = px[2] = px[3] = 0;
        push(pt.x() + 1, pt.y()); push(pt.x() - 1, pt.y());
        push(pt.x(), pt.y() + 1); push(pt.x(), pt.y() - 1);
    }
    return out;
}

bool compressToTarget(const QImage &orig, const QString &outPath, qint64 limitBytes) {
    if (orig.isNull()) return false;
    double scale = 1.0;
    QImage cur = orig;
    while (true) {
        int lo = 1, hi = 100;
        QByteArray best;
        while (lo <= hi) {
            const int q = (lo + hi) / 2;
            QByteArray buf;
            QBuffer dev(&buf);
            dev.open(QIODevice::WriteOnly);
            if (!cur.save(&dev, "WEBP", q)) return false;
            if (buf.size() <= limitBytes) { best = buf; lo = q + 1; }
            else hi = q - 1;
        }
        if (!best.isEmpty()) {
            QSaveFile f(outPath);
            if (!f.open(QIODevice::WriteOnly)) return false;
            f.write(best);
            return f.commit();
        }
        if (cur.width() <= 1 && cur.height() <= 1) return false;
        scale *= 0.75;
        const int nw = qMax(1, qRound(orig.width() * scale));
        const int nh = qMax(1, qRound(orig.height() * scale));
        cur = orig.scaled(nw, nh, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
}

struct ImageBatchJob {
    QStringList targets;
    int tab = 0;
    QString fmt = "webp";
    int quality = 88;
    bool resize = false;
    int maxDim = 1920;
    bool stripMeta = true;
    int targetKb = 500;
    int tolerance = 52;
    int scaleFactor = 2;
    QString ocrLangs = "ukr+eng+rus";
};

class ImageWorker : public QThread {
    Q_OBJECT
public:
    ImageBatchJob job;
    int okCount = 0;
    QString lastOut;
    QString lastOcrText;
    QString lastErr;
signals:
    void stepDone(int index, int total);
protected:
    void run() override {
        okCount = 0;
        lastOut.clear();
        lastOcrText.clear();
        lastErr.clear();

        for (int i = 0; i < job.targets.size(); ++i) {
            if (isInterruptionRequested()) break;
            const QString srcPath = job.targets[i];
            QFileInfo fi(srcPath);
            QImageReader r(srcPath);
            r.setAutoTransform(true);
            QImage img = r.read();
            if (img.isNull()) {
                lastErr = fi.fileName() + ": " + r.errorString();
                emit stepDone(i + 1, job.targets.size());
                continue;
            }

            if (job.tab == 0) {
                if (job.resize && (img.width() > job.maxDim || img.height() > job.maxDim)) {
                    img = img.scaled(job.maxDim, job.maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
                if (job.stripMeta) {
                    // Copy clean pixel buffer to drop any embedded PNG tEXt/iTXt chunks too
                    QImage clean(img.size(), img.format());
                    clean.fill(Qt::transparent);
                    QPainter cp(&clean);
                    cp.drawImage(0, 0, img);
                    img = clean;
                }
                const QByteArray fmtBytes = job.fmt.toLower().toLatin1();
                const QByteArray qtFmt = (fmtBytes == "jpg") ? QByteArray("JPEG") : fmtBytes.toUpper();
                if (!QImageWriter::supportedImageFormats().contains(fmtBytes) &&
                    !QImageWriter::supportedImageFormats().contains(qtFmt.toLower())) {
                    lastErr = QString("Image format '%1' is not supported by installed Qt6 imageformats plugins.").arg(job.fmt.toUpper());
                    emit stepDone(i + 1, job.targets.size());
                    continue;
                }
                if (fmtBytes == "jpg" && img.hasAlphaChannel()) {
                    QImage flat(img.size(), QImage::Format_RGB32);
                    flat.fill(Qt::white);
                    QPainter p(&flat);
                    p.drawImage(0, 0, img);
                    img = flat;
                }
                const int saveQuality = (fmtBytes == "png") ? -1 : job.quality;
                const QString dst = uniqueSibling(fi, job.stripMeta ? "clean" : job.fmt, job.fmt);
                QImageWriter w(dst, qtFmt);
                w.setQuality(saveQuality);
                if (w.write(img)) { lastOut = dst; ++okCount; }
                else lastErr = w.errorString();
            } else if (job.tab == 1) {
                if (!QImageWriter::supportedImageFormats().contains("webp")) {
                    lastErr = "WebP encoder not available (install qt6-imageformats).";
                } else {
                    const QString dst = uniqueSibling(fi, QString("%1kb").arg(job.targetKb), "webp");
                    if (compressToTarget(img, dst, qint64(job.targetKb) * 1024LL)) { lastOut = dst; ++okCount; }
                    else lastErr = "Could not reach target size for " + fi.fileName();
                }
            } else if (job.tab == 2) {
                QImage cut = floodCutBackground(img, job.tolerance);
                const QString dst = uniqueSibling(fi, "nobg", "png");
                if (cut.save(dst, "PNG")) { lastOut = dst; ++okCount; }
                else lastErr = "Failed to write " + dst;
            } else if (job.tab == 3) {
                const QString dst = uniqueSibling(fi, QString("%1x").arg(job.scaleFactor), "png");
                bool done = false;
                if (job.scaleFactor == 4 && !QStandardPaths::findExecutable("realesrgan-ncnn-vulkan").isEmpty()) {
                    QTemporaryFile inPng(QDir::tempPath() + "/pt-esrgan-in-XXXXXX.png");
                    if (inPng.open() && img.save(&inPng, "PNG")) {
                        const QString inName = inPng.fileName();
                        inPng.close();
                        QProcess p;
                        p.start("realesrgan-ncnn-vulkan", {"-i", inName, "-o", dst, "-s", "4"});
                        if (p.waitForFinished(120000) && p.exitStatus() == QProcess::NormalExit &&
                            p.exitCode() == 0 && QFileInfo::exists(dst)) {
                            done = true;
                        } else {
                            if (p.state() != QProcess::NotRunning) { p.kill(); p.waitForFinished(500); }
                            QFile::remove(dst);
                        }
                    }
                }
                if (!done) {
                    QImage up = img.scaled(img.size() * job.scaleFactor, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                    done = up.save(dst, "PNG");
                }
                if (done) { lastOut = dst; ++okCount; }
                else lastErr = "Upscale failed for " + fi.fileName();
            } else if (job.tab == 4) {
                QTemporaryFile tmp(QDir::tempPath() + "/pt-img-ocr-XXXXXX.png");
                if (tmp.open() && img.save(&tmp, "PNG")) {
                    const QString tmpName = tmp.fileName();
                    tmp.close();
                    QStringList tArgs{tmpName, "stdout"};
                    if (!job.ocrLangs.isEmpty()) tArgs << "-l" << job.ocrLangs;
                    QProcess p;
                    p.start("tesseract", tArgs);
                    if (!p.waitForFinished(60000)) {
                        p.kill(); p.waitForFinished(500);
                        lastErr = "tesseract timed out";
                    } else if (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
                        const QString txt = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
                        lastOcrText = txt;
                        const QString dst = uniqueSibling(fi, "ocr", "txt");
                        QSaveFile f(dst);
                        if (f.open(QIODevice::WriteOnly)) {
                            f.write(txt.toUtf8());
                            if (f.commit()) { lastOut = dst; ++okCount; }
                            else lastErr = f.errorString();
                        }
                    } else {
                        const QString se = QString::fromUtf8(p.readAllStandardError()).trimmed();
                        lastErr = se.isEmpty() ? p.errorString() : se.left(200);
                    }
                }
            }
            emit stepDone(i + 1, job.targets.size());
        }
    }
};

class ImageStudio : public QWidget {
    Q_OBJECT
    QStringList files_;
    QImage curImg_;
    QString lastOut_;
    ImageWorker *worker_ = nullptr;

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
    QPushButton *addBtn_ = nullptr, *clearBtn_ = nullptr;
    QPushButton *revealBtn_ = nullptr, *runOneBtn_ = nullptr, *runAllBtn_ = nullptr, *cancelBtn_ = nullptr;

    void addFiles(const QStringList &paths) {
        if (worker_) return;
        for (const QString &raw : paths) {
            const QFileInfo fi(raw);
            const QString p = fi.absoluteFilePath();
            if (!fi.isFile() || files_.contains(p)) continue;
            QImageReader r(p);
            r.setAutoTransform(true);
            if (!r.canRead()) continue;
            const QSize sz = r.size();
            if (sz.isValid()) r.setScaledSize(sz.scaled(48, 48, Qt::KeepAspectRatio));
            else r.setScaledSize({48, 48});
            const QImage th = r.read();
            if (th.isNull()) continue;
            files_ << p;
            const QSize eff = sz.isValid() ? sz : th.size();
            auto *it = new QListWidgetItem(
                QIcon(QPixmap::fromImage(th)),
                QString("%1\n%2×%3 · %4").arg(fi.fileName(), QString::number(eff.width()),
                                              QString::number(eff.height()), pt::formatBytes(fi.size())));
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
                              .arg(QFileInfo(p).fileName().toHtmlEscaped(),
                                   QString::number(curImg_.width()),
                                   QString::number(curImg_.height()),
                                   pt::formatBytes(QFileInfo(p).size())));
        showPreview();
    }

    void runBatch(bool allFiles) {
        if (worker_) return;
        QStringList targets;
        if (allFiles) targets = files_;
        else if (auto *it = queueList_->currentItem()) targets << it->data(Qt::UserRole).toString();
        if (targets.isEmpty()) return;

        lastOut_.clear();
        revealBtn_->setEnabled(false);
        addBtn_->setEnabled(false);
        clearBtn_->setEnabled(false);
        runOneBtn_->setEnabled(false);
        runAllBtn_->setEnabled(false);
        cancelBtn_->setEnabled(true);
        progBar_->setRange(0, targets.size());
        progBar_->setValue(0);
        statusLbl_->setText(pt::tr("Обробка зображень…", "Processing images…"));

        worker_ = new ImageWorker;
        worker_->job = {
            targets, tabs_->currentIndex(), fmtBox_->currentData().toString(),
            qualSlider_->value(), resizeCb_->isChecked(), maxDimSpin_->value(),
            stripCb_->isChecked(), targetKbSpin_->value(), tolSlider_->value(),
            scaleBox_->currentData().toInt(), ocrLangEdit_->text().trimmed()
        };
        connect(worker_, &ImageWorker::stepDone, this, [this](int done, int total) {
            progBar_->setRange(0, total);
            progBar_->setValue(done);
        });
        connect(worker_, &QThread::finished, this, [this] {
            if (!worker_) return;
            lastOut_ = worker_->lastOut;
            if (!worker_->lastOcrText.isEmpty()) ocrOut_->setPlainText(worker_->lastOcrText);
            const int ok = worker_->okCount;
            const int total = worker_->job.targets.size();
            const QString err = worker_->lastErr;
            revealBtn_->setEnabled(!lastOut_.isEmpty());
            addBtn_->setEnabled(true);
            clearBtn_->setEnabled(true);
            runOneBtn_->setEnabled(true);
            runAllBtn_->setEnabled(true);
            cancelBtn_->setEnabled(false);
            if (ok == 0 && !err.isEmpty()) {
                statusLbl_->setText(pt::tr("Помилка: %1", "Error: %1").arg(err));
            } else {
                statusLbl_->setText(pt::tr("Оброблено: %1 з %2 · Останній: %3", "Processed %1 of %2 · Last: %3")
                                        .arg(QString::number(ok), QString::number(total), QFileInfo(lastOut_).fileName()));
            }
            worker_->deleteLater();
            worker_ = nullptr;
        });
        worker_->start();
    }

public:
    ImageStudio(const QStringList &initialFiles, int initialTab, const QString &initialFmt, bool initialStrip) {
        setProperty("ptRoot", true);
        setAcceptDrops(true);
        setWindowTitle(pt::tr("Студія зображень · KDE PowerToys", "Image Studio · KDE PowerToys"));
        setWindowIcon(QIcon::fromTheme("image-x-generic"));
        resize(1080, 680);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        addBtn_ = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Додати фото…", "Add Images…"));
        clearBtn_ = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        root->addWidget(pt::makeHeader(
            "image-x-generic",
            pt::tr("Студія зображень", "Image Studio"),
            pt::tr("Конвертація PNG/WebP/AVIF/JPEG, стиснення до точного розміру, видалення фону з живим прев’ю, масштабування та OCR",
                   "Convert PNG/WebP/AVIF/JPEG, target-size compression, live background removal preview, upscaling & OCR"),
            {addBtn_, clearBtn_}));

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

        auto *qCard = pt::makeCard();
        qCard->setMinimumWidth(210);
        qCard->setMaximumWidth(260);
        auto *ql = new QVBoxLayout(qCard);
        ql->setContentsMargins(10, 10, 10, 10);
        auto *qt = new QLabel(pt::tr("Черга зображень", "Image Queue")); qt->setProperty("ptSection", true);
        queueList_ = new QListWidget; queueList_->setIconSize({42, 42}); queueList_->setSpacing(3);
        ql->addWidget(qt); ql->addWidget(queueList_, 1);
        split->addWidget(qCard);

        auto *pCard = pt::makeCard();
        auto *pl = new QVBoxLayout(pCard);
        pl->setContentsMargins(12, 12, 12, 12);
        pl->setSpacing(8);
        metaLbl_ = new QLabel;
        auto *chk = pt::makeCheckerboardPreview(previewLbl_, 320);
        pl->addWidget(metaLbl_);
        pl->addWidget(chk, 1);
        split->addWidget(pCard);

        auto *tCard = pt::makeCard();
        tCard->setMinimumWidth(320);
        tCard->setMaximumWidth(370);
        auto *tl = new QVBoxLayout(tCard);
        tl->setContentsMargins(10, 10, 10, 10);

        tabs_ = new QTabWidget;

        auto *t0 = new QWidget;
        auto *f0 = new QFormLayout(t0);
        f0->setSpacing(9);
        fmtBox_ = new QComboBox;
        fmtBox_->addItem("WebP (modern web)", "webp");
        fmtBox_->addItem("PNG (lossless)", "png");
        fmtBox_->addItem("AVIF (ultra-compact)", "avif");
        fmtBox_->addItem("JPEG", "jpg");
        if (!initialFmt.isEmpty()) {
            const int idx = fmtBox_->findData(initialFmt);
            if (idx >= 0) fmtBox_->setCurrentIndex(idx);
        }
        auto *qRow = new QHBoxLayout;
        qualSlider_ = new QSlider(Qt::Horizontal); qualSlider_->setRange(10, 100); qualSlider_->setValue(88);
        qualLbl_ = new QLabel("88%");
        connect(qualSlider_, &QSlider::valueChanged, this, [this](int v) { qualLbl_->setText(QString("%1%").arg(v)); });
        qRow->addWidget(qualSlider_, 1); qRow->addWidget(qualLbl_);
        resizeCb_ = new QCheckBox(pt::tr("Зменшити до макс. сторони:", "Resize max side:"));
        maxDimSpin_ = new QSpinBox; maxDimSpin_->setRange(64, 8192); maxDimSpin_->setValue(1920); maxDimSpin_->setSuffix(" px");
        stripCb_ = new QCheckBox(pt::tr("Очистити EXIF / метадані", "Strip EXIF / metadata"));
        stripCb_->setChecked(initialStrip);
        f0->addRow(pt::tr("Формат:", "Format:"), fmtBox_);
        f0->addRow(pt::tr("Якість:", "Quality:"), qRow);
        f0->addRow(resizeCb_, maxDimSpin_);
        f0->addRow(stripCb_);
        tabs_->addTab(t0, pt::tr("Формат", "Convert"));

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

        auto *t3 = new QWidget;
        auto *f3 = new QFormLayout(t3);
        scaleBox_ = new QComboBox;
        scaleBox_->addItem("2× Lanczos Smooth", 2);
        scaleBox_->addItem("4× (RealESRGAN AI / Lanczos)", 4);
        f3->addRow(pt::tr("Масштаб:", "Scale:"), scaleBox_);
        tabs_->addTab(t3, pt::tr("Апскейл", "Upscale"));

        auto *t4 = new QWidget;
        auto *l4 = new QVBoxLayout(t4);
        ocrLangEdit_ = new QLineEdit("ukr+eng");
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

        auto *footer = new QHBoxLayout;
        statusLbl_ = new QLabel(pt::tr("Готово · оригінали ніколи не перезаписуються.", "Ready · originals are never overwritten."));
        statusLbl_->setProperty("ptMuted", true);
        revealBtn_ = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати результат", "Reveal Output"));
        revealBtn_->setEnabled(false);
        cancelBtn_ = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Скасувати", "Cancel"));
        cancelBtn_->setEnabled(false);
        runOneBtn_ = new QPushButton(QIcon::fromTheme("dialog-ok-apply"), pt::tr("Обробити вибране", "Run Selected"));
        runAllBtn_ = new QPushButton(QIcon::fromTheme("media-playback-start"), pt::tr("Обробити всі", "Run All"));
        runAllBtn_->setProperty("ptPrimary", true);
        footer->addWidget(statusLbl_, 1);
        footer->addWidget(revealBtn_);
        footer->addWidget(cancelBtn_);
        footer->addWidget(runOneBtn_);
        footer->addWidget(runAllBtn_);
        root->addLayout(footer);

        connect(addBtn_, &QPushButton::clicked, this, [this] {
            addFiles(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати зображення", "Select Images")));
        });
        connect(clearBtn_, &QPushButton::clicked, this, [this] {
            if (worker_) return;
            files_.clear(); queueList_->clear(); curImg_ = {}; mainStack_->setCurrentIndex(0);
        });
        connect(queueList_, &QListWidget::currentRowChanged, this, &ImageStudio::selectRow);
        connect(cancelBtn_, &QPushButton::clicked, this, [this] { if (worker_) worker_->requestInterruption(); });
        connect(runOneBtn_, &QPushButton::clicked, this, [this] { runBatch(false); });
        connect(runAllBtn_, &QPushButton::clicked, this, [this] { runBatch(true); });
        connect(revealBtn_, &QPushButton::clicked, this, [this] { pt::revealInDolphin(lastOut_); });

        addFiles(initialFiles);
    }

    ~ImageStudio() override {
        if (worker_) {
            worker_->disconnect(this);
            worker_->requestInterruption();
            worker_->wait(5000);
            delete worker_;
            worker_ = nullptr;
        }
    }

protected:
    void closeEvent(QCloseEvent *e) override {
        if (worker_) {
            worker_->requestInterruption();
            worker_->wait(5000);
        }
        QWidget::closeEvent(e);
    }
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
    QString fmt = "webp";
    bool strip = true;
    bool endOpts = false;
    QStringList files;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (!endOpts && a == "--") { endOpts = true; continue; }
        if (!endOpts && a == "--png") { tab = 0; fmt = "png"; }
        else if (!endOpts && a == "--webp") { tab = 0; fmt = "webp"; }
        else if (!endOpts && a == "--avif") { tab = 0; fmt = "avif"; }
        else if (!endOpts && a == "--jpg") { tab = 0; fmt = "jpg"; }
        else if (!endOpts && a == "--clean") { tab = 0; fmt = "png"; strip = true; }
        else if (!endOpts && a == "--compress") tab = 1;
        else if (!endOpts && a == "--cut") tab = 2;
        else if (!endOpts && a == "--upscale") tab = 3;
        else if (!endOpts && a == "--ocr") tab = 4;
        else if (endOpts || !a.startsWith("--")) files << a;
    }

    ImageStudio w(files, tab, fmt, strip);
    w.show();
    return app.exec();
}

#include "main.moc"
