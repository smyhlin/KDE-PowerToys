#!/usr/bin/python -I
import os
from pathlib import Path
import posixpath
import sys
from urllib.parse import unquote, urlsplit
from xml.etree import ElementTree as XML
from zipfile import BadZipFile, ZipFile

from PySide6.QtCore import QEvent, QLocale, QMimeDatabase, QProcess, Qt, QUrl
from PySide6.QtGui import (QFont, QFontDatabase, QImageReader, QPainter, QPalette,
                           QTextDocument)
from PySide6.QtWidgets import (QApplication, QComboBox, QFileDialog, QHBoxLayout,
                               QLabel, QMainWindow, QPlainTextEdit, QPushButton,
                               QSlider, QTextBrowser, QVBoxLayout, QWidget)


class Picture(QWidget):
    def __init__(self, path):
        super().__init__()
        reader = QImageReader(str(path))
        reader.setAutoTransform(True)
        if reader.format() == b'svg':
            reader.setScaledSize(reader.size().scaled(2400, 2400, Qt.KeepAspectRatio))
        self.image = reader.read()
        if self.image.isNull():
            raise ValueError(reader.errorString())

    def paintEvent(self, event):
        size = self.image.size().scaled(self.size(), Qt.KeepAspectRatio)
        target = self.rect()
        target.setSize(size)
        target.moveCenter(self.rect().center())
        with QPainter(self) as painter:
            painter.setRenderHint(QPainter.SmoothPixmapTransform)
            painter.drawImage(target, self.image)


class LocalText(QTextBrowser):
    def __init__(self):
        super().__init__()
        self.setOpenLinks(False)
        self.document().setDocumentMargin(22)

    def loadResource(self, kind, url):
        # Never resolve document resources against the host filesystem or network.
        return None


def member(book, name):
    if book.getinfo(name).file_size > 16 * 1024 * 1024:
        raise ValueError('Завеликий розділ EPUB')
    return book.read(name)


def relative(base, href):
    return posixpath.normpath(posixpath.join(posixpath.dirname(base),
                                            unquote(urlsplit(href).path)))


class Chapter(LocalText):
    def loadResource(self, kind, url):
        if kind == QTextDocument.ImageResource and url.isRelative():
            try:
                return self.book_image(url)
            except (KeyError, ValueError, BadZipFile, RuntimeError, OSError):
                pass
        return None

    def book_image(self, url):
        from PySide6.QtGui import QImage
        with ZipFile(self.path) as book:
            return QImage.fromData(member(book, relative(self.name, url.toString())))


def epub(path):
    with ZipFile(path) as book:
        container = XML.fromstring(member(book, 'META-INF/container.xml'))
        opf = container.findall('.//{*}rootfile')[0].attrib['full-path']
        package = XML.fromstring(member(book, opf))
        manifest = {item.attrib['id']: relative(opf, item.attrib['href'])
                    for item in package.findall('{*}manifest/{*}item')}
        names = [manifest[item.attrib['idref']] for item in package.findall('{*}spine/{*}itemref')]
    if not names:
        raise ValueError('У книзі немає розділів')
    panel = QWidget()
    layout = QVBoxLayout(panel)
    select = QComboBox()
    text = Chapter()
    text.path = path
    select.addItems([f'{i} · {Path(name).name}' for i, name in enumerate(names, 1)])
    layout.addWidget(select)
    layout.addWidget(text)

    def show_chapter(index):
        text.name = names[index]
        try:
            with ZipFile(path) as book:
                text.setHtml(member(book, text.name).decode('utf-8-sig', 'replace'))
        except (OSError, BadZipFile, ValueError, KeyError, RuntimeError) as error:
            text.setPlainText(f'Не вдалося відкрити розділ: {error}')

    select.currentIndexChanged.connect(show_chapter)
    show_chapter(0)
    return panel


def pdf(path):
    from PySide6.QtPdf import QPdfDocument
    from PySide6.QtPdfWidgets import QPdfView
    view = QPdfView()
    doc = QPdfDocument(view)
    if doc.load(str(path)) != QPdfDocument.Error.None_:
        raise ValueError('Не вдалося відкрити PDF. Файл пошкоджений або захищений паролем.')
    view.setDocument(doc)
    view.setPageMode(QPdfView.PageMode.MultiPage)
    view.setZoomMode(QPdfView.ZoomMode.FitToWidth)
    return view


def video(path):
    from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
    from PySide6.QtMultimediaWidgets import QVideoWidget
    panel = QWidget()
    layout = QVBoxLayout(panel)
    screen = QVideoWidget()
    layout.addWidget(screen, 1)
    player = QMediaPlayer(panel)
    player.setVideoOutput(screen)
    player.setAudioOutput(QAudioOutput(player))
    controls = QHBoxLayout()
    layout.addLayout(controls)
    play = QPushButton('Відтворити')
    play.clicked.connect(lambda: player.pause() if player.isPlaying() else player.play())
    player.playingChanged.connect(lambda yes: play.setText('Пауза' if yes else 'Відтворити'))
    seek = QSlider(Qt.Horizontal)
    player.durationChanged.connect(seek.setMaximum)
    player.positionChanged.connect(lambda ms: None if seek.isSliderDown() else seek.setValue(ms))
    seek.sliderMoved.connect(player.setPosition)
    controls.addWidget(play)
    controls.addWidget(seek, 1)
    error = QLabel()
    player.errorOccurred.connect(lambda: error.setText(player.errorString()))
    controls.addWidget(error)
    player.setSource(QUrl.fromLocalFile(str(path)))
    player.play()
    return panel


def archive(path):
    text = QPlainTextEdit('Читання архіву…')
    text.setReadOnly(True)
    process = QProcess(text)
    listing = bytearray()
    limit = 1024 * 1024

    def collect():
        listing.extend(process.readAllStandardOutput().data())
        if len(listing) > limit:
            process.kill()

    def finish(code, status):
        collect()
        if len(listing) > limit:
            listing[limit:] = '\n… Показано лише початок списку'.encode()
        elif code:
            listing.extend(process.readAllStandardError().data())
        text.setPlainText(listing.decode('utf8', 'replace') or 'Порожній архів')

    process.readyReadStandardOutput.connect(collect)
    process.finished.connect(finish)
    process.errorOccurred.connect(lambda: text.setPlainText(process.errorString()))
    process.start('bsdtar', ['-tf', str(path)])
    return text


def font_sample(path):
    handle = QFontDatabase.addApplicationFont(str(path))
    if handle < 0:
        raise ValueError('Не вдалося завантажити шрифт')
    text = LocalText()
    text.destroyed.connect(lambda: QFontDatabase.removeApplicationFont(handle))
    family = QFontDatabase.applicationFontFamilies(handle)[0]
    text.setFont(QFont(family, 26))
    text.setPlainText(f'{family}\n\nЩе й ґедзь дзижчить над їжаком.\n'
                      'АБВГҐДЕЄЖЗИІЇЙКЛМНОПРСТУФХЦЧШЩЬЮЯ\n'
                      'абвгґдеєжзиіїйклмнопрстуфхцчшщьюя\n\n'
                      'The quick brown fox jumps over the lazy dog.\n0123456789 !? — «»')
    return text


MODEL = b'''
import QtQuick
import QtQuick3D
import QtQuick3D.AssetUtils
Item {
    View3D {
        anchors.fill: parent
        environment: SceneEnvironment { backgroundMode: SceneEnvironment.Color; clearColor: "#292c32" }
        PerspectiveCamera { id: camera; z: 350; clipNear: 0.1; clipFar: 5000 }
        DirectionalLight { eulerRotation: Qt.vector3d(-35,-35,0); ambientColor: "#888888" }
        Node {
            id: pivot
            property real size: Math.max(mesh.bounds.maximum.minus(mesh.bounds.minimum).length(), 0.0001)
            scale: Qt.vector3d(1,1,1).times(200 / size)
            RuntimeLoader {
                id: mesh
                source: modelFile
                position: bounds.maximum.plus(bounds.minimum).times(-0.5)
            }
        }
    }
    MouseArea {
        anchors.fill: parent
        property point last
        onPressed: mouse => last = Qt.point(mouse.x,mouse.y)
        onPositionChanged: mouse => {
            pivot.eulerRotation.y += mouse.x - last.x
            pivot.eulerRotation.x += mouse.y - last.y
            last = Qt.point(mouse.x,mouse.y)
        }
        onWheel: wheel => camera.z = Math.max(10,Math.min(2500,camera.z*Math.pow(0.999,wheel.angleDelta.y)))
    }
    Text {
        anchors.centerIn: parent; color: "white"
        text: mesh.status === RuntimeLoader.Error ? mesh.errorString : ""
    }
}
'''


def model(path):
    from PySide6.QtQuickWidgets import QQuickWidget
    from PySide6.QtQml import QQmlComponent
    view = QQuickWidget()
    view.setResizeMode(QQuickWidget.SizeRootObjectToView)
    view.rootContext().setContextProperty('modelFile', QUrl.fromLocalFile(str(path)))
    component = QQmlComponent(view.engine(), view)
    component.setData(MODEL, QUrl())
    if component.isError():
        raise ValueError(component.errorString())
    view.setContent(QUrl(), component, component.create())
    return view


def document(path, suffix):
    with path.open('rb') as stream:
        data = stream.read(1024 * 1024 + 1)
    if b'\0' in data:
        raise ValueError('Попередній перегляд цього формату недоступний')
    source = data[:1024 * 1024].decode('utf-8-sig', 'replace')
    if len(data) > 1024 * 1024:
        source += '\n… Показано лише початок файлу'
    text = LocalText()
    if suffix in ('md', 'markdown', 'mdown'):
        text.document().setMarkdown(source, QTextDocument.MarkdownDialectGitHub | QTextDocument.MarkdownNoHTML)
    else:
        from pygments import highlight
        from pygments.formatters import HtmlFormatter
        from pygments.lexers import get_lexer_for_filename
        from pygments.util import ClassNotFound
        text.setFont(QFontDatabase.systemFont(QFontDatabase.FixedFont))
        text.setLineWrapMode(QTextBrowser.NoWrap)
        try:
            lexer = get_lexer_for_filename(path.name)
        except ClassNotFound:
            text.setPlainText(source)
        else:
            dark = text.palette().color(QPalette.Base).lightness() < 128
            formatter = HtmlFormatter(noclasses=True, style='monokai' if dark else 'default')
            text.setHtml(highlight(source, lexer, formatter))
    return text


def preview(path):
    ext = path.suffix.lower().lstrip('.')
    if ext == 'epub':
        return epub(path)
    if ext == 'pdf':
        return pdf(path)
    if ext in ('ttf', 'otf', 'ttc', 'woff', 'woff2'):
        return font_sample(path)
    if ext in ('gltf', 'glb', 'obj', 'stl', 'fbx', 'dae', 'ply'):
        return model(path)
    if ext in ('zip', 'rar', '7z', 'tar', 'tgz', 'gz', 'xz', 'bz2', 'zst', 'tbz2', 'txz', 'jar', 'cbz', 'cbr'):
        return archive(path)
    mime = QMimeDatabase().mimeTypeForFile(str(path)).name()
    if mime.startswith('image/') or ext in ('psd', 'svg'):
        return Picture(path)
    if mime.startswith('video/'):
        return video(path)
    return document(path, ext)


class Viewer(QMainWindow):
    def __init__(self, paths):
        super().__init__()
        self.resize(900, 680)
        self.setWindowTitle('Швидкий перегляд')
        self.paths = []
        self.index = 0
        toolbar = self.addToolBar('Навігація')
        toolbar.setMovable(False)
        toolbar.addAction('Вибрати файл…', self.choose)
        self.back = toolbar.addAction('← Назад', lambda: self.step(-1))
        self.next = toolbar.addAction('Далі →', lambda: self.step(1))
        self.statusBar().addPermanentWidget(QLabel('Пробіл / Esc — закрити'))
        QApplication.instance().installEventFilter(self)
        self.load(paths)

    def choose(self):
        paths, _ = QFileDialog.getOpenFileNames(self, 'Виберіть файли')
        if paths:
            self.load(paths)

    def load(self, paths):
        self.paths = [Path(p).absolute() for p in paths if Path(p).is_file()]
        self.index = 0
        if len(self.paths) == 1:
            first = self.paths[0]
            try:
                with os.scandir(first.parent) as entries:
                    siblings = [Path(e.path) for e in entries if not e.name.startswith('.') and e.is_file()]
                if first in siblings:
                    self.paths = sorted(siblings, key=lambda p: p.name.casefold())
                    self.index = self.paths.index(first)
            except OSError:
                pass
        self.step(0)

    def step(self, delta):
        if delta and not 0 <= self.index + delta < len(self.paths):
            return
        self.index += delta
        self.back.setEnabled(self.index > 0)
        self.next.setEnabled(self.index + 1 < len(self.paths))
        if not self.paths:
            self.message('Файл недоступний' if sys.argv[1:] else 'Виберіть файл для швидкого перегляду')
            return
        path = self.paths[self.index]
        self.setWindowTitle(f'{path.name} — Швидкий перегляд')
        try:
            size = QLocale().formattedDataSize(path.stat().st_size)
            self.statusBar().showMessage(f'{self.index + 1} / {len(self.paths)}   ·   {size}   ·   {path.name}')
            self.setCentralWidget(preview(path))
        except (OSError, ValueError, RuntimeError, KeyError, IndexError, BadZipFile, XML.ParseError, ImportError) as error:
            self.message(f'Не вдалося переглянути файл: {error}')

    def message(self, value):
        label = QLabel(value)
        label.setTextFormat(Qt.PlainText)
        label.setAlignment(Qt.AlignCenter)
        label.setWordWrap(True)
        self.setCentralWidget(label)

    def eventFilter(self, obj, event):
        if event.type() == QEvent.KeyPress and self.isActiveWindow() and not QApplication.activePopupWidget():
            if event.key() in (Qt.Key_Space, Qt.Key_Escape):
                self.close()
                return True
            if event.key() in (Qt.Key_Left, Qt.Key_Right):
                self.step(1 if event.key() == Qt.Key_Right else -1)
                return True
        return False


if __name__ == '__main__':
    app = QApplication(sys.argv[:1])
    window = Viewer(sys.argv[1:])
    window.show()
    sys.exit(app.exec())
