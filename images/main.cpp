#include <QtWidgets>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>
#include <vector>
#include "../ui_kit.h"

namespace {

// The staging directory is private and on the output filesystem. Claim the
// final name and publish the complete file in one operation, even for symlinks.
bool publishExclusive(const QByteArray &from, const QByteArray &to) {
#ifdef SYS_renameat2
    if (::syscall(SYS_renameat2, AT_FDCWD, from.constData(), AT_FDCWD, to.constData(), RENAME_NOREPLACE) == 0)
        return true;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return false;
#endif
    // QTemporaryDir removes the staging link after publication.
    return ::link(from.constData(), to.constData()) == 0;
}

QString publishSibling(const QFileInfo &src, const QString &staged, const QString &tag,
                       const QString &ext, QString &published) {
    const QByteArray from = QFile::encodeName(staged);
    const QString base = src.dir().filePath(src.completeBaseName() + "-" + tag);
    for (int n = 1; n < 10000; ++n) {
        if (QThread::currentThread()->isInterruptionRequested()) return {};
        const QString num = n == 1 ? QString() : QString("-%1").arg(n);
        const QString dest = base + num + "." + ext;
        const QByteArray to = QFile::encodeName(dest);
        if (publishExclusive(from, to)) {
            published = dest;
            return {};
        }
        const int error = errno;
        if (error != EEXIST)
            return pt::tr("Не вдалося зберегти результат: %1", "Cannot publish output: %1")
                .arg(QString::fromStdString(std::error_code(error, std::generic_category()).message()));
    }
    return pt::tr("Немає вільного імені файлу.", "No unused output name available.");
}

template<class Cancelled>
QImage floodCutBackground(const QImage &src, int tolerance, Cancelled cancelled) {
    const int w = src.width(), h = src.height();
    const size_t total = size_t(w) * size_t(h);
    if (total > 120000000ULL || cancelled()) return {};
    QImage out = src.convertToFormat(QImage::Format_RGBA8888);
    if (out.isNull() || w < 4 || h < 4) return out;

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
    size_t processed = 0;
    while (!q.isEmpty()) {
        if ((processed++ & 4095) == 0 && cancelled()) return {};
        const QPoint pt = q.dequeue();
        uchar *px = out.scanLine(pt.y()) + size_t(pt.x()) * 4;
        px[0] = px[1] = px[2] = px[3] = 0;
        push(pt.x() + 1, pt.y()); push(pt.x() - 1, pt.y());
        push(pt.x(), pt.y() + 1); push(pt.x(), pt.y() - 1);
    }
    return out;
}

QByteArray compressToTarget(const QImage &orig, qint64 limitBytes) {
    double scale = 1.0;
    QImage cur = orig;
    while (true) {
        int lo = 1, hi = 100;
        QByteArray best;
        while (lo <= hi) {
            if (QThread::currentThread()->isInterruptionRequested()) return {};
            const int q = (lo + hi) / 2;
            QByteArray buf;
            QBuffer dev(&buf);
            dev.open(QIODevice::WriteOnly);
            if (!cur.save(&dev, "WEBP", q)) return {};
            if (buf.size() <= limitBytes) { best = buf; lo = q + 1; }
            else hi = q - 1;
        }
        if (!best.isEmpty()) return best;
        if (cur.width() <= 1 && cur.height() <= 1) return {};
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
    QString ocrLangs;
};

QString writeImage(const QString &path, const QImage &image, const QByteArray &format, int quality = -1) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return file.errorString();
    QImageWriter writer(&file, format);
    writer.setQuality(quality);
    if (!writer.write(image)) return writer.errorString();
    if (!file.flush()) return file.errorString();
    return {};
}

QString writeBytes(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        file.write(bytes) != bytes.size() || !file.flush()) return file.errorString();
    return {};
}

class ImageWorker : public QThread {
    Q_OBJECT
public:
    ImageBatchJob job;
    int okCount = 0;
    bool cancelled = false;
    QString lastOut;
    QString lastOcrText;
    QStringList issues;
signals:
    void stepDone(int index, int total);
private:
    QString runTool(QProcess &process, const QString &program, const QStringList &args, int timeoutMs) {
        QDeadlineTimer deadline(timeoutMs);
        process.start(program, args);
        while (process.state() != QProcess::NotRunning) {
            if (isInterruptionRequested() || deadline.hasExpired()) {
                process.kill();
                process.waitForFinished(-1);
                return pt::tr("Перевищено час очікування: %1", "%1 timed out").arg(program);
            }
            process.waitForFinished(100);
        }
        if (process.error() == QProcess::FailedToStart)
            return program + ": " + process.errorString();
        if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0) return {};
        const QString detail = QString::fromUtf8(process.readAllStandardError()).trimmed().left(300);
        return detail.isEmpty() ? pt::tr("Помилка %1 (код %2)", "%1 failed (exit code %2)")
                                      .arg(program).arg(process.exitCode())
                                : program + ": " + detail;
    }

    QString processFile(const QFileInfo &fi, QString &published) {
        QImageReader reader(fi.filePath());
        reader.setAutoTransform(true);
        QImage img = reader.read();
        if (img.isNull()) return reader.errorString();
        if (isInterruptionRequested()) return {};

        QTemporaryDir stage(fi.dir().filePath(".pt-images-XXXXXX"));
        if (!stage.isValid()) return stage.errorString();
        QString tag;
        QString ext = "png";
        QString staged = stage.filePath("result.png");
        QString error;
        if (job.tab == 0) {
            if (job.resize && (img.width() > job.maxDim || img.height() > job.maxDim))
                img = img.scaled(job.maxDim, job.maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            const QByteArray fmt = job.fmt.toLower().toLatin1();
            const bool flatten = fmt == "jpg" && img.hasAlphaChannel();
            if (job.stripMeta || flatten) {
                QImage clean(img.size(), flatten ? QImage::Format_RGB32 : img.format());
                if (clean.isNull()) return pt::tr("Не вдалося створити зображення.", "Cannot allocate image.");
                if (flatten) {
                    clean.fill(Qt::white);
                    QPainter painter(&clean);
                    painter.drawImage(0, 0, img);
                } else {
                    // Copy pixels, not metadata. Painting onto indexed or monochrome
                    // targets can lose the palette or silently produce a blank image.
                    if (img.colorCount()) clean.setColorTable(img.colorTable());
                    const qsizetype bytes = (qsizetype(img.width()) * img.depth() + 7) / 8;
                    for (int y = 0; y < img.height(); ++y)
                        std::memcpy(clean.scanLine(y), img.constScanLine(y), bytes);
                }
                img = std::move(clean);
            }
            if (isInterruptionRequested()) return {};
            tag = job.stripMeta ? "clean" : job.fmt;
            ext = job.fmt;
            staged = stage.filePath("result." + ext);
            error = writeImage(staged, img, fmt == "jpg" ? QByteArray("JPEG") : fmt.toUpper(),
                               fmt == "png" ? -1 : job.quality);
        } else if (job.tab == 1) {
            if (!QImageWriter::supportedImageFormats().contains("webp"))
                return pt::tr("Кодек WebP недоступний. Установіть qt6-imageformats.",
                              "WebP encoder unavailable. Install qt6-imageformats.");
            tag = QString("%1kb").arg(job.targetKb);
            ext = "webp";
            staged = stage.filePath("result.webp");
            const QByteArray bytes = compressToTarget(img, qint64(job.targetKb) * 1024);
            if (bytes.isEmpty()) return pt::tr("Не вдалося стиснути до заданого розміру.", "Cannot compress to target size.");
            error = writeBytes(staged, bytes);
        } else if (job.tab == 2) {
            tag = "nobg";
            const QImage cut = floodCutBackground(img, job.tolerance, [this] { return isInterruptionRequested(); });
            if (cut.isNull()) return pt::tr("Зображення завелике для видалення фону.", "Image too large for background removal.");
            error = writeImage(staged, cut, "PNG");
        } else {
            const bool ocr = job.tab == 4;
            const QString ai = !ocr && job.scaleFactor == 4
                ? QStandardPaths::findExecutable("realesrgan-ncnn-vulkan") : QString();
            const QString input = stage.filePath("input.png");
            if (ocr || !ai.isEmpty()) {
                error = writeImage(input, img, "PNG");
                if (!error.isEmpty() || isInterruptionRequested()) return error;
            }
            if (ocr) {
                QStringList args{input, "stdout"};
                if (!job.ocrLangs.isEmpty()) args << "-l" << job.ocrLangs;
                QProcess process;
                error = runTool(process, "tesseract", args, 60000);
                if (!error.isEmpty() || isInterruptionRequested()) return error;
                const QByteArray text = process.readAllStandardOutput().trimmed();
                if (text.isEmpty()) return pt::tr("Тексту не знайдено.", "No text detected.");
                tag = "ocr";
                ext = "txt";
                staged = stage.filePath("result.txt");
                error = writeBytes(staged, text);
                if (!error.isEmpty()) return error;
                error = publishSibling(fi, staged, tag, ext, published);
                if (!published.isEmpty()) lastOcrText = QString::fromUtf8(text);
                return error;
            } else {
                tag = QString("%1x").arg(job.scaleFactor);
                bool done = false;
                if (!ai.isEmpty()) {
                    QProcess process;
                    error = runTool(process, ai, {"-i", input, "-o", staged, "-s", "4"}, 120000);
                    if (isInterruptionRequested()) return {};
                    if (error.isEmpty() && QFileInfo(staged).size() > 0) {
                        done = true;
                    } else {
                        if (error.isEmpty()) error = pt::tr("Немає результату RealESRGAN.", "RealESRGAN produced no output.");
                        issues << fi.filePath() + ": " + error + " " +
                            pt::tr("Спроба звичайного масштабування.", "Trying smooth scaling instead.");
                    }
                }
                if (!done) {
                    staged = stage.filePath("smooth.png");
                    const QImage up = img.scaled(img.size() * job.scaleFactor, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                    if (isInterruptionRequested()) return {};
                    error = writeImage(staged, up, "PNG");
                }
            }
        }
        if (!error.isEmpty()) return error;
        return publishSibling(fi, staged, tag, ext, published);
    }

protected:
    void run() override {
        for (int i = 0; i < job.targets.size(); ++i) {
            if (isInterruptionRequested()) { cancelled = true; break; }
            const QFileInfo fi(job.targets.at(i));
            QString published;
            const QString error = processFile(fi, published);
            if (!published.isEmpty()) {
                lastOut = std::move(published);
                ++okCount;
            } else if (isInterruptionRequested()) {
                cancelled = true;
                break;
            } else {
                issues << fi.filePath() + ": " + error;
            }
            emit stepDone(i + 1, job.targets.size());
        }
    }
};

class ImageStudio : public QWidget {
    Q_OBJECT
    QStringList files_;
    QThreadPool previews_;
    std::atomic<quint64> previewId_{0};
    quint64 queueId_ = 0;
    const QList<QByteArray> formats_ = QImageWriter::supportedImageFormats();
    QImage previewImage_;
    QTimer cutTimer_;
    QCheckBox *previewCut_ = nullptr;
    bool canEncode_ = false;
    QSplitter *split_ = nullptr;
    QString lastOut_;
    ImageWorker *worker_ = nullptr;
    QPlainTextEdit *issues_ = nullptr;
    bool closing_ = false;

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

    void updatePreviewSize() {
        if (!previewImage_.isNull())
            previewLbl_->setPixmap(pt::compositeOnCheckerboard(previewImage_, previewLbl_->contentsRect().size()));
    }

    void updateActions() {
        const bool ready = !files_.isEmpty() && !worker_;
        addBtn_->setEnabled(!worker_);
        clearBtn_->setEnabled(ready);
        queueList_->setEnabled(!worker_);
        tabs_->setEnabled(!worker_);
        const bool canRun = ready && (tabs_->currentIndex() != 0 || canEncode_) &&
                            (tabs_->currentIndex() != 1 || formats_.contains("webp"));
        runOneBtn_->setEnabled(canRun);
        runAllBtn_->setEnabled(canRun);
        runOneBtn_->setVisible(files_.size() > 1 && !worker_);
        runAllBtn_->setVisible(!worker_);
        runAllBtn_->setText(files_.size() > 1 ? pt::tr("Обробити всі (%1)", "Run All (%1)").arg(files_.size())
                                              : pt::tr("Обробити", "Run"));
        cancelBtn_->setVisible(worker_ != nullptr);
        cancelBtn_->setEnabled(worker_ != nullptr);
        revealBtn_->setVisible(!lastOut_.isEmpty());
        revealBtn_->setToolTip(lastOut_);
    }

    void loadPreview(int row, bool thumbnail, int tolerance = 0) {
        const QString path = files_.at(row);
        const quint64 queue = queueId_;
        const quint64 id = thumbnail ? 0 : ++previewId_;
        if (!thumbnail) {
            previewImage_ = {};
            metaLbl_->clear();
            previewLbl_->setText(pt::tr("Завантаження…", "Loading…"));
        }
        // Prioritize the selection over queued thumbnails. Only pass bounded
        // images to the GUI; the cut itself uses the original pixel grid.
        previews_.start([this, path, row, queue, thumbnail, tolerance, id] {
            auto stale = [this, id] { return id && id != previewId_.load(); };
            if (stale()) return;
            QImageReader reader(path);
            reader.setAutoTransform(true);
            QSize size = reader.size();
            const bool rotated = reader.transformation().testFlag(QImageIOHandler::TransformationRotate90);
            if (rotated) size.transpose();
            const QSize bounds = thumbnail ? QSize(48, 48) : QSize(440, 340);
            if (!tolerance && !size.isEmpty() && bounds.expandedTo(size) != bounds) {
                QSize scaled = size.scaled(bounds, Qt::KeepAspectRatio).expandedTo({1, 1});
                if (rotated) scaled.transpose();
                reader.setScaledSize(scaled);
            }
            QImage image = reader.read();
            if (stale()) return;
            if (size.isEmpty()) size = image.size();
            QString error = image.isNull() ? reader.errorString() : QString();
            if (tolerance && !image.isNull()) {
                image = floodCutBackground(image, tolerance, stale);
                if (image.isNull()) error = pt::tr("Зображення завелике для видалення фону.", "Image too large for background removal.");
            }
            if (stale()) return;
            if (!image.isNull() && bounds.expandedTo(image.size()) != bounds)
                image = image.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            const QFileInfo fi(path);
            const QString info = QString("%1×%2 · %3").arg(size.width()).arg(size.height()).arg(pt::formatBytes(fi.size()));
            QMetaObject::invokeMethod(this, [this, path, row, queue, id, thumbnail, image, info, error, name = fi.fileName()] {
                if (queue != queueId_ || (id && id != previewId_.load())) return;
                if (thumbnail) {
                    // Removing a previous row can shift this thumbnail while it decodes.
                    const int current = files_.value(row) == path ? row : files_.indexOf(path);
                    if (current < 0) return;
                    auto *item = queueList_->item(current);
                    item->setText(name + "\n" + (image.isNull() ? error : info));
                    if (!image.isNull()) item->setIcon(QIcon(QPixmap::fromImage(image)));
                } else {
                    metaLbl_->setText(image.isNull() ? QString() : info);
                    metaLbl_->setToolTip(name);
                    if (image.isNull()) previewLbl_->setText(error);
                    else {
                        previewImage_ = image;
                        updatePreviewSize();
                    }
                }
            }, Qt::QueuedConnection);
        }, thumbnail ? 0 : 1);
    }

    void addFiles(const QStringList &paths) {
        if (worker_) return;
        for (const QString &raw : paths) {
            const QFileInfo fi(raw);
            const QString p = fi.absoluteFilePath();
            if (!fi.isFile() || files_.contains(p)) continue;
            files_ << p;
            auto *it = new QListWidgetItem(fi.fileName());
            it->setData(Qt::UserRole, p);
            it->setToolTip(p);
            queueList_->addItem(it);
            loadPreview(queueList_->count() - 1, true);
        }
        mainStack_->setCurrentIndex(files_.isEmpty() ? 0 : 1);
        if (!files_.isEmpty() && queueList_->currentRow() < 0) queueList_->setCurrentRow(0);
        updateActions();
    }

    void selectRow(int row) {
        cutTimer_.stop();
        if (row >= 0 && row < queueList_->count())
            loadPreview(row, false, tabs_->currentIndex() == 2 && previewCut_->isChecked() ? tolSlider_->value() : 0);
    }

    void discardPreviews() {
        ++previewId_;
        ++queueId_;
        cutTimer_.stop();
        previewImage_ = {};
        previewLbl_->clear();
        previews_.clear();
    }

    void runBatch(bool allFiles) {
        if (worker_) return;
        QStringList targets;
        if (allFiles) targets = files_;
        else if (auto *it = queueList_->currentItem()) targets << it->data(Qt::UserRole).toString();
        if (targets.isEmpty()) return;

        lastOut_.clear();
        if (tabs_->currentIndex() == 4) ocrOut_->clear();
        issues_->clear();
        issues_->hide();
        progBar_->show();
        progBar_->setRange(0, targets.size());
        progBar_->setValue(0);
        statusLbl_->setText(pt::tr("Обробка зображень…", "Processing images…"));

        worker_ = new ImageWorker;
        worker_->setParent(this);
        updateActions();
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
            if (worker_->job.tab == 4) {
                ocrOut_->setPlainText(worker_->lastOcrText);
                ocrOut_->setToolTip(lastOut_);
            }
            const int ok = worker_->okCount;
            const int total = worker_->job.targets.size();
            progBar_->hide();
            const QString summary = worker_->cancelled
                ? pt::tr("Скасовано · Збережено: %1 з %2", "Cancelled · Saved %1 of %2")
                : pt::tr("Збережено: %1 з %2", "Saved %1 of %2");
            statusLbl_->setText(summary.arg(ok).arg(total));
            if (!worker_->issues.isEmpty()) {
                issues_->setPlainText(worker_->issues.join('\n'));
                issues_->show();
            }
            worker_->deleteLater();
            worker_ = nullptr;
            updateActions();
            if (closing_) close();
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
        previews_.setMaxThreadCount(1);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 12);
        root->setSpacing(12);

        addBtn_ = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Додати фото…", "Add Images…"));
        clearBtn_ = new QPushButton(QIcon::fromTheme("edit-clear"), pt::tr("Очистити", "Clear"));
        root->addWidget(pt::makeHeader(
            "image-x-generic",
            pt::tr("Студія зображень", "Image Studio"),
            pt::tr("Копії зберігаються поруч з оригіналами.", "Copies are saved next to the originals."),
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

        split_ = new QSplitter(Qt::Horizontal);
        split_->setChildrenCollapsible(false);

        auto *qCard = pt::makeCard();
        auto *ql = new QVBoxLayout(qCard);
        ql->setContentsMargins(10, 10, 10, 10);
        auto *qt = new QLabel(pt::tr("Черга зображень", "Image Queue")); qt->setProperty("ptSection", true);
        queueList_ = new QListWidget; queueList_->setIconSize({42, 42}); queueList_->setSpacing(3);
        queueList_->setAccessibleName(qt->text());
        queueList_->setContextMenuPolicy(Qt::ActionsContextMenu);
        auto *remove = queueList_->addAction(QIcon::fromTheme("list-remove"), pt::tr("Вилучити з черги", "Remove from Queue"));
        remove->setShortcut(QKeySequence::Delete);
        remove->setShortcutContext(Qt::WidgetShortcut);
        connect(remove, &QAction::triggered, this, [this] {
            const int row = queueList_->currentRow();
            if (worker_ || row < 0) return;
            if (files_.size() == 1) return clearBtn_->click();
            const QSignalBlocker block(queueList_);
            files_.removeAt(row);
            delete queueList_->takeItem(row);
            queueList_->setCurrentRow(qMin(row, queueList_->count() - 1));
            selectRow(queueList_->currentRow());
            updateActions();
        });
        ql->addWidget(qt); ql->addWidget(queueList_, 1);
        split_->addWidget(qCard);

        auto *pCard = pt::makeCard();
        auto *pl = new QVBoxLayout(pCard);
        pl->setContentsMargins(12, 12, 12, 12);
        pl->setSpacing(8);
        metaLbl_ = new QLabel;
        metaLbl_->setTextFormat(Qt::PlainText);
        metaLbl_->setWordWrap(true);
        auto *chk = pt::makeCheckerboardPreview(previewLbl_, 110);
        previewLbl_->setTextFormat(Qt::PlainText);
        previewLbl_->setWordWrap(true);
        previewLbl_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        previewLbl_->installEventFilter(this);
        pl->addWidget(metaLbl_);
        pl->addWidget(chk, 1);
        split_->addWidget(pCard);

        tabs_ = new QTabWidget;
        tabs_->setUsesScrollButtons(true);

        auto *t0 = new QWidget;
        auto *f0 = new QFormLayout(t0);
        f0->setSpacing(9);
        f0->setRowWrapPolicy(QFormLayout::WrapLongRows);
        fmtBox_ = new QComboBox;
        fmtBox_->addItem("WebP", "webp");
        fmtBox_->addItem("PNG", "png");
        fmtBox_->addItem("AVIF", "avif");
        fmtBox_->addItem("JPEG", "jpg");
        if (!initialFmt.isEmpty()) fmtBox_->setCurrentIndex(fmtBox_->findData(initialFmt));
        else if (!formats_.contains("webp")) fmtBox_->setCurrentIndex(fmtBox_->findData("png"));
        auto *qRow = new QHBoxLayout;
        qualSlider_ = new QSlider(Qt::Horizontal); qualSlider_->setRange(10, 100); qualSlider_->setValue(88);
        qualLbl_ = new QLabel("88%");
        connect(qualSlider_, &QSlider::valueChanged, this, [this](int v) { qualLbl_->setText(QString("%1%").arg(v)); });
        qRow->addWidget(qualSlider_, 1); qRow->addWidget(qualLbl_);
        qualSlider_->setAccessibleName(pt::tr("Якість", "Quality"));
        resizeCb_ = new QCheckBox(pt::tr("Макс. сторона:", "Limit long edge:"));
        maxDimSpin_ = new QSpinBox; maxDimSpin_->setRange(64, 8192); maxDimSpin_->setValue(1920); maxDimSpin_->setSuffix(" px");
        maxDimSpin_->setAccessibleName(resizeCb_->text());
        maxDimSpin_->setEnabled(false);
        connect(resizeCb_, &QCheckBox::toggled, maxDimSpin_, &QWidget::setEnabled);
        stripCb_ = new QCheckBox(pt::tr("Очистити EXIF / метадані", "Strip EXIF / metadata"));
        stripCb_->setChecked(initialStrip);
        f0->addRow(pt::tr("Формат:", "Format:"), fmtBox_);
        f0->addRow(pt::tr("Якість:", "Quality:"), qRow);
        f0->addRow(resizeCb_, maxDimSpin_);
        f0->addRow(stripCb_);
        auto *formatHint = new QLabel;
        formatHint->setWordWrap(true);
        f0->addRow(formatHint);
        const auto updateFormat = [this, formatHint] {
            const auto format = fmtBox_->currentData().toByteArray();
            qualSlider_->setEnabled(format != "png");
            qualLbl_->setText(format == "png" ? pt::tr("Без втрат", "Lossless") : QString("%1%").arg(qualSlider_->value()));
            const bool supported = formats_.contains(format == "jpg" ? QByteArray("jpeg") : format);
            formatHint->setVisible(!supported || format == "jpg");
            formatHint->setText(supported ? pt::tr("Прозорі ділянки стануть білими.", "Transparent areas become white.")
                : pt::tr("Кодек %1 недоступний. Виберіть інший формат.", "%1 encoder unavailable. Choose another format.").arg(fmtBox_->currentText()));
            canEncode_ = supported;
        };
        connect(fmtBox_, &QComboBox::currentIndexChanged, this, updateFormat);
        updateFormat();
        tabs_->addTab(t0, pt::tr("Формат", "Convert"));

        auto *t1 = new QWidget;
        auto *l1 = new QVBoxLayout(t1);
        targetKbSpin_ = new QSpinBox; targetKbSpin_->setRange(10, 50000); targetKbSpin_->setValue(500); targetKbSpin_->setSuffix(" KB");
        auto *chips1 = new QGridLayout;
        for (int kb : {100, 250, 500, 1024}) {
            auto *b = new QPushButton(QString("%1 KB").arg(kb));
            b->setProperty("ptChip", true);
            connect(b, &QPushButton::clicked, this, [this, kb] { targetKbSpin_->setValue(kb); });
            const int index = chips1->count();
            chips1->addWidget(b, index / 2, index % 2);
        }
        auto *limit = new QLabel(pt::tr("Ліміт WebP (1 КБ = 1024 байти). За потреби роздільність зменшиться.",
                                        "WebP limit (1 KB = 1,024 bytes). Resolution may be reduced."));
        if (!formats_.contains("webp"))
            limit->setText(pt::tr("Кодек WebP недоступний. Установіть qt6-imageformats.",
                                  "WebP encoder unavailable. Install qt6-imageformats."));
        limit->setWordWrap(true);
        limit->setBuddy(targetKbSpin_);
        l1->addWidget(limit);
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
        tolSlider_->setAccessibleName(pt::tr("Поріг", "Tolerance"));
        previewCut_ = new QCheckBox(pt::tr("Перегляд без фону", "Preview without background"));
        previewCut_->setChecked(true);
        cutTimer_.setSingleShot(true);
        cutTimer_.setInterval(180);
        const auto refresh = [this] { selectRow(queueList_->currentRow()); };
        connect(&cutTimer_, &QTimer::timeout, this, refresh);
        connect(previewCut_, &QCheckBox::toggled, this, refresh);
        connect(tolSlider_, &QSlider::valueChanged, this, [this](int v) {
            tolLbl_->setText(QString::number(v));
            if (previewCut_->isChecked()) cutTimer_.start();
        });
        l2->addLayout(tolRow);
        l2->addWidget(previewCut_);
        auto *cutHint = new QLabel(pt::tr("Видаляє однорідний фон від країв. Результат — прозорий PNG.",
                                          "Removes a solid background from the edges. Saves a transparent PNG."));
        cutHint->setWordWrap(true);
        l2->addWidget(cutHint);
        l2->addStretch();
        tabs_->addTab(t2, pt::tr("Фон", "Cut BG"));

        auto *t3 = new QWidget;
        auto *f3 = new QFormLayout(t3);
        scaleBox_ = new QComboBox;
        f3->setRowWrapPolicy(QFormLayout::WrapLongRows);
        scaleBox_->addItem("2×", 2);
        scaleBox_->addItem("4×", 4);
        f3->addRow(pt::tr("Масштаб:", "Scale:"), scaleBox_);
        auto *scaleHint = new QLabel(QStandardPaths::findExecutable("realesrgan-ncnn-vulkan").isEmpty()
            ? pt::tr("Плавне масштабування. Для 4× із ШІ встановіть realesrgan-ncnn-vulkan.",
                     "Smooth scaling. Install realesrgan-ncnn-vulkan for 4× AI upscaling.")
            : pt::tr("2× — плавне масштабування. 4× — RealESRGAN.", "2× uses smooth scaling. 4× uses RealESRGAN."));
        scaleHint->setWordWrap(true);
        f3->addRow(scaleHint);
        tabs_->addTab(t3, pt::tr("Апскейл", "Upscale"));

        auto *t4 = new QWidget;
        auto *l4 = new QVBoxLayout(t4);
        ocrLangEdit_ = new QLineEdit(pt::isUkrainian() ? "ukr+eng" : "eng");
        ocrOut_ = new QPlainTextEdit;
        ocrOut_->setAccessibleName(pt::tr("Останній розпізнаний текст", "Last recognized text"));
        ocrOut_->setTabChangesFocus(true);
        ocrOut_->setPlaceholderText(pt::tr("Розпізнаний текст з’явиться тут…", "Recognized text will appear here…"));
        auto *copyOcr = new QPushButton(QIcon::fromTheme("edit-copy"), pt::tr("Копіювати текст", "Copy Text"));
        copyOcr->setEnabled(false);
        connect(ocrOut_, &QPlainTextEdit::textChanged, copyOcr, [this, copyOcr] { copyOcr->setEnabled(!ocrOut_->document()->isEmpty()); });
        connect(copyOcr, &QPushButton::clicked, this, [this] {
            QApplication::clipboard()->setText(ocrOut_->toPlainText());
            statusLbl_->setText(pt::tr("Текст скопійовано.", "Text copied."));
        });
        auto *languages = new QLabel(pt::tr("Мови Tesseract:", "Tesseract languages:"));
        languages->setBuddy(ocrLangEdit_);
        l4->addWidget(languages);
        l4->addWidget(ocrLangEdit_);
        l4->addWidget(ocrOut_, 1);
        l4->addWidget(copyOcr);
        tabs_->addTab(t4, "OCR");

        tabs_->setCurrentIndex(qBound(0, initialTab, tabs_->count() - 1));
        split_->setStretchFactor(0, 0);
        split_->setStretchFactor(1, 1);
        auto *panes = new QHBoxLayout;
        panes->addWidget(split_, 2);
        panes->addWidget(tabs_, 1);
        wl->addLayout(panes, 1);

        progBar_ = new QProgressBar;
        progBar_->hide();
        wl->addWidget(progBar_);
        issues_ = new QPlainTextEdit;
        issues_->setReadOnly(true);
        issues_->setMaximumHeight(110);
        issues_->hide();
        wl->addWidget(issues_);
        mainStack_->addWidget(work);
        root->addWidget(mainStack_, 1);

        auto *footer = new QHBoxLayout;
        statusLbl_ = new QLabel;
        statusLbl_->setProperty("ptMuted", true);
        statusLbl_->setTextFormat(Qt::PlainText);
        statusLbl_->setWordWrap(true);
        revealBtn_ = new QPushButton(QIcon::fromTheme("folder-open"), pt::tr("Показати результат", "Reveal Output"));
        cancelBtn_ = new QPushButton(QIcon::fromTheme("process-stop"), pt::tr("Скасувати", "Cancel"));
        runOneBtn_ = new QPushButton(QIcon::fromTheme("dialog-ok-apply"), pt::tr("Обробити вибране", "Run Selected"));
        runAllBtn_ = new QPushButton(QIcon::fromTheme("media-playback-start"), QString());
        runAllBtn_->setProperty("ptPrimary", true);
        footer->addWidget(statusLbl_, 1);
        footer->addWidget(revealBtn_);
        footer->addWidget(cancelBtn_);
        footer->addWidget(runOneBtn_);
        footer->addWidget(runAllBtn_);
        wl->addLayout(footer);
        addBtn_->setShortcut(QKeySequence::Open);
        connect(tabs_, &QTabWidget::currentChanged, this, [this, refresh, previous = tabs_->currentIndex()](int tab) mutable {
            if (previewCut_->isChecked() && (tab == 2 || previous == 2)) refresh();
            previous = tab;
            updateActions();
        });
        connect(fmtBox_, &QComboBox::currentIndexChanged, this, &ImageStudio::updateActions);

        connect(addBtn_, &QPushButton::clicked, this, [this] {
            addFiles(QFileDialog::getOpenFileNames(this, pt::tr("Вибрати зображення", "Select Images")));
        });
        connect(clearBtn_, &QPushButton::clicked, this, [this] {
            if (worker_) return;
            discardPreviews();
            files_.clear();
            queueList_->clear();
            ocrOut_->clear();
            ocrOut_->setToolTip({});
            issues_->clear();
            issues_->hide();
            lastOut_.clear();
            statusLbl_->clear();
            updateActions();
            mainStack_->setCurrentIndex(0);
        });
        connect(queueList_, &QListWidget::currentRowChanged, this, &ImageStudio::selectRow);
        connect(cancelBtn_, &QPushButton::clicked, this, [this] {
            if (!worker_) return;
            cancelBtn_->setEnabled(false);
            statusLbl_->setText(pt::tr("Скасування…", "Cancelling…"));
            worker_->requestInterruption();
        });
        connect(runOneBtn_, &QPushButton::clicked, this, [this] { runBatch(false); });
        connect(runAllBtn_, &QPushButton::clicked, this, [this] { runBatch(true); });
        connect(revealBtn_, &QPushButton::clicked, this, [this] { pt::revealInDolphin(lastOut_); });

        addFiles(initialFiles);
    }

    ~ImageStudio() override {
        discardPreviews();
        if (worker_) {
            worker_->disconnect(this);
            worker_->requestInterruption();
            worker_->wait();
            delete worker_;
        }
        previews_.waitForDone();
    }

protected:
    bool eventFilter(QObject *obj, QEvent *event) override {
        if (obj == previewLbl_ && event->type() == QEvent::Resize) updatePreviewSize();
        return QWidget::eventFilter(obj, event);
    }
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        split_->setOrientation(width() < fontMetrics().horizontalAdvance('M') * 72 ? Qt::Vertical : Qt::Horizontal);
    }
    void closeEvent(QCloseEvent *e) override {
        discardPreviews();
        if (worker_) {
            closing_ = true;
            worker_->requestInterruption();
            statusLbl_->setText(pt::tr("Скасування…", "Cancelling…"));
            setEnabled(false);
            e->ignore();
            return;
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
    QString fmt;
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
