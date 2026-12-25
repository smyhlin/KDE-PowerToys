#include <QtWidgets>
#include <unistd.h>
#include "../theme_i18n.h"

namespace {

QString uniqueSibling(const QFileInfo &src, const QString &tag, const QString &ext) {
    for (int n = 1; n < 10000; ++n) {
        const QString num = n == 1 ? QString() : QString("-%1").arg(n);
        const QString dest = src.dir().filePath(QString("%1-%2%3.%4").arg(src.completeBaseName(), tag, num, ext));
        if (!QFileInfo::exists(dest)) return dest;
    }
    return {};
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
            if (buf.size() <= limitBytes) {
                best = buf;
                lo = q + 1;
            } else {
                hi = q - 1;
            }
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

class ImageWorker : public QThread {
    Q_OBJECT
public:
    QStringList files;
    QString action, lang;
    int limitKiB = 500;
signals:
    void message(const QString &msg);
protected:
    void run() override {
        for (const auto &srcPath : files) {
            if (isInterruptionRequested()) break;
            QFileInfo src(srcPath);
            QImageReader reader(srcPath);
            reader.setAutoTransform(true);
            const QImage img = reader.read();
            if (img.isNull()) {
                emit message(srcPath + ": " + reader.errorString());
                continue;
            }
            const QString ext = (action == "ocr") ? "txt"
                              : (action == "compress" || action == "webp") ? "webp"
                              : (action == "avif") ? "avif" : "png";
            const QString dest = uniqueSibling(src, action, ext);
            if (dest.isEmpty()) { emit message(srcPath + ": no free target name"); continue; }

            if (action == "ocr") {
                QTemporaryFile tmp(QDir::tempPath() + "/pt-img-ocr-XXXXXX.png");
                if (!tmp.open() || !img.save(&tmp, "PNG")) { emit message(srcPath + ": temp PNG failed"); continue; }
                tmp.close();
                QProcess p;
                p.start("tesseract", {tmp.fileName(), "stdout", "-l", lang});
                if (!p.waitForFinished(60000) || p.exitCode() != 0) {
                    emit message(srcPath + ": " + QString::fromUtf8(p.readAllStandardError()).trimmed());
                    continue;
                }
                const auto txt = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
                if (txt.isEmpty()) { emit message(srcPath + ": " + pt::tr("текст не знайдено", "no text found")); continue; }
                QSaveFile f(dest);
                if (f.open(QIODevice::WriteOnly)) { f.write(txt.toUtf8()); f.commit(); emit message(pt::tr("Збережено: ", "Saved: ") + dest); }
            } else if (action == "compress") {
                if (compressToTarget(img, dest, qint64(limitKiB) * 1024))
                    emit message(pt::tr("Збережено: ", "Saved: ") + dest);
                else
                    emit message(srcPath + ": " + pt::tr("не вдалося стиснути до ліміту", "could not reach target size"));
            } else if (action == "cut") {
                // Clean native edge-flood background removal (no external Python needed)
                QImage out = img.convertToFormat(QImage::Format_RGBA8888);
                const int w = out.width(), h = out.height();
                if (w < 4 || h < 4) { emit message(srcPath + ": too small"); continue; }
                const QRgb corner = out.pixel(0, 0);
                auto close = [&](QRgb c) {
                    return qAbs(qRed(c) - qRed(corner)) + qAbs(qGreen(c) - qGreen(corner)) + qAbs(qBlue(c) - qBlue(corner)) < 52;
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
                if (out.save(dest, "PNG")) emit message(pt::tr("Збережено: ", "Saved: ") + dest);
                else emit message(srcPath + ": save failed");
            } else if (action == "upscale") {
                // Use native Lanczos 2x/4x or realesrgan-ncnn-vulkan if installed on PATH
                if (!QStandardPaths::findExecutable("realesrgan-ncnn-vulkan").isEmpty()) {
                    QProcess p;
                    p.start("realesrgan-ncnn-vulkan", {"-i", srcPath, "-o", dest});
                    if (p.waitForFinished(180000) && p.exitCode() == 0) {
                        emit message(pt::tr("Збережено (AI 4×): ", "Saved (AI 4×): ") + dest);
                        continue;
                    }
                }
                const QImage scaled = img.scaled(img.size() * 2, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                if (scaled.save(dest, "PNG"))
                    emit message(pt::tr("Збережено (2× Smooth): ", "Saved (2× Smooth): ") + dest);
                else emit message(srcPath + ": save failed");
            } else {
                // png, webp, avif, clean (metadata stripped automatically by fresh QImage copy)
                QImage clean = img.convertToFormat(img.hasAlphaChannel() ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
                const QByteArray fmt = (action == "webp") ? "WEBP" : (action == "avif") ? "AVIF" : "PNG";
                QImageWriter writer(dest, fmt);
                if (fmt == "WEBP" || fmt == "AVIF") writer.setQuality(90);
                if (writer.write(clean)) emit message(pt::tr("Збережено: ", "Saved: ") + dest);
                else emit message(srcPath + ": " + writer.errorString());
            }
        }
    }
};

} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    pt::applyTheme(app);
    QStringList args = app.arguments().mid(1);
    QString initAction = "png";
    if (!args.isEmpty() && args.first().startsWith("--")) initAction = args.takeFirst().mid(2);

    QStringList files;
    for (const auto &a : args) files << QFileInfo(a).absoluteFilePath();

    QWidget win;
    win.setWindowTitle(pt::tr("Зображення · KDE PowerToys", "Images · KDE PowerToys"));
    win.resize(620, 420);
    auto *lay = new QVBoxLayout(&win);
    lay->setContentsMargins(16, 14, 16, 14);
    lay->setSpacing(10);

    auto *pick = new QPushButton(QIcon::fromTheme("document-open"), pt::tr("Вибрати зображення…", "Choose Images…"));
    lay->addWidget(pick);

    auto *form = new QFormLayout;
    auto *action = new QComboBox;
    action->addItem(pt::tr("Перетворити на PNG", "Convert to PNG"), "png");
    action->addItem(pt::tr("Перетворити на WebP", "Convert to WebP"), "webp");
    action->addItem(pt::tr("Перетворити на AVIF", "Convert to AVIF"), "avif");
    action->addItem(pt::tr("Видалити однорідний фон", "Remove Uniform Background"), "cut");
    action->addItem(pt::tr("Збільшити (realesrgan-ncnn / 2× Smooth)", "Upscale (realesrgan-ncnn / 2× Smooth)"), "upscale");
    action->addItem(pt::tr("Розпізнати текст (OCR)", "Extract Text (OCR)"), "ocr");
    action->addItem(pt::tr("Очистити EXIF / метадані (PNG)", "Strip EXIF / Metadata (PNG)"), "clean");
    action->addItem(pt::tr("Стиснути до заданого розміру (WebP)", "Compress to Target Size (WebP)"), "compress");
    action->setCurrentIndex(qMax(0, action->findData(initAction)));
    form->addRow(pt::tr("Дія", "Action"), action);

    auto *sizeSpin = new QSpinBox;
    sizeSpin->setRange(1, 1000000);
    sizeSpin->setValue(500);
    form->addRow(pt::tr("Ліміт, КіБ", "Limit, KiB"), sizeSpin);

    auto *langBox = new QComboBox;
    langBox->setEditable(true);
    langBox->addItems({"ukr+eng", "eng", "ukr", "rus"});
    form->addRow(pt::tr("Мови Tesseract", "Tesseract Languages"), langBox);
    lay->addLayout(form);

    auto *log = new QPlainTextEdit;
    log->setReadOnly(true);
    lay->addWidget(log, 1);

    auto *go = new QPushButton(QIcon::fromTheme("system-run"), pt::tr("Виконати", "Run"));
    lay->addWidget(go);

    auto syncOpts = [&] {
        const auto k = action->currentData().toString();
        form->setRowVisible(sizeSpin, k == "compress");
        form->setRowVisible(langBox, k == "ocr");
    };
    auto syncFiles = [&] {
        log->setPlainText(files.join('\n'));
        go->setEnabled(!files.isEmpty());
    };
    QObject::connect(action, &QComboBox::currentIndexChanged, &win, syncOpts);
    QObject::connect(pick, &QPushButton::clicked, &win, [&] {
        const auto f = QFileDialog::getOpenFileNames(&win, pt::tr("Зображення", "Images"), {},
            "Images (*.png *.jpg *.jpeg *.webp *.avif *.bmp *.tif *.tiff *.psd);;All (*)");
        if (!f.isEmpty()) { files = f; syncFiles(); }
    });

    ImageWorker *worker = nullptr;
    QObject::connect(go, &QPushButton::clicked, &win, [&] {
        if (worker) { worker->requestInterruption(); go->setEnabled(false); return; }
        worker = new ImageWorker;
        worker->files = files;
        worker->action = action->currentData().toString();
        worker->lang = langBox->currentText();
        worker->limitKiB = sizeSpin->value();
        QObject::connect(worker, &ImageWorker::message, log, &QPlainTextEdit::appendPlainText);
        QObject::connect(worker, &QThread::finished, &win, [&] {
            worker->deleteLater();
            worker = nullptr;
            pick->setEnabled(true); action->setEnabled(true); go->setEnabled(true);
            go->setText(pt::tr("Виконати", "Run"));
        });
        pick->setEnabled(false); action->setEnabled(false);
        go->setText(pt::tr("Зупинити", "Stop"));
        worker->start();
    });

    syncOpts();
    syncFiles();
    win.show();
    return app.exec();
}

#include "main.moc"
