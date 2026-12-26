#pragma once

#include <QProcess>
#include <QTimer>
#include <functional>
#include <utility>
#include "theme_i18n.h"

namespace pt {

// Pipe the payload, never put clipboard contents in argv. Only readers and
// filters need stdout: clipboard owners fork and may keep an inherited pipe.
inline void clipboardCommand(QObject *owner, const QString &program, const QStringList &args,
                             const QByteArray &input, std::function<void(bool, QByteArray)> done,
                             bool readOutput = true) {
    auto *p = new QProcess(owner);
    p->setStandardErrorFile(QProcess::nullDevice());
    if (!readOutput) p->setStandardOutputFile(QProcess::nullDevice());
    auto finish = [p, readOutput, done = std::move(done)](bool ok) {
        p->disconnect();
        p->deleteLater();
        done(ok, ok && readOutput ? p->readAllStandardOutput() : QByteArray());
    };
    QObject::connect(p, &QProcess::errorOccurred, owner, [p, finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(false);
        else if (p->state() != QProcess::NotRunning) p->kill();
    });
    QObject::connect(p, &QProcess::finished, owner, [p, finish](int code, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit && code == 0 && !p->bytesToWrite() &&
               p->error() == QProcess::UnknownError);
    });
    QTimer::singleShot(5000, p, [p] { if (p->state() != QProcess::NotRunning) p->kill(); });
    p->start(program, args);
    if (p->state() == QProcess::NotRunning) return;
    if (!input.isEmpty() && p->write(input) != input.size()) p->kill();
    p->closeWriteChannel();
}

inline bool useX11() {
    return QGuiApplication::platformName() == "xcb" && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
}

// The provider must outlive both a closed window and a one-shot shortcut.
// wl-copy and xclip fork a serving process on successful publication.
inline void writeClipboardData(QObject *owner, const QByteArray &data, const QString &mimeType,
                               std::function<void(bool)> done) {
    if (data.isEmpty()) return done(false);
    const bool x11 = useX11();
    QStringList args;
    if (x11) args = {"-selection", "clipboard", "-in", "-target", mimeType.isEmpty() ? QStringLiteral("UTF8_STRING") : mimeType};
    else if (!mimeType.isEmpty()) args = {"--type", mimeType};
    clipboardCommand(owner, x11 ? "xclip" : "wl-copy", args, data,
                     [done = std::move(done)](bool ok, const QByteArray &) { done(ok); }, false);
}

inline void writeClipboardText(QObject *owner, const QString &text, std::function<void(bool)> done) {
    writeClipboardData(owner, text.toUtf8(), {}, std::move(done));
}

inline QString copyError() {
    return useX11()
        ? tr("Не вдалося скопіювати. Перевірте xclip і сеанс X11.", "Copy failed. Check xclip and your X11 session.")
        : tr("Не вдалося скопіювати. Перевірте wl-copy і сеанс Wayland.", "Copy failed. Check wl-copy and your Wayland session.");
}

} // namespace pt
