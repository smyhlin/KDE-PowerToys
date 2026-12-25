#!/usr/bin/env python3
import hashlib
import html
import ipaddress
import os
import secrets
import stat
import subprocess
import sys
import time
from collections import defaultdict
from urllib.parse import quote

from PySide6.QtCore import QThread, QTimer, Qt, Signal
from PySide6.QtGui import QPixmap
from PySide6.QtNetwork import QHostAddress, QNetworkInterface, QTcpServer
from PySide6.QtWidgets import (QApplication, QComboBox, QDialog, QFileDialog,
    QHBoxLayout, QLabel, QLineEdit, QListWidget, QMessageBox, QPlainTextEdit,
    QPushButton, QVBoxLayout, QWidget)


def regular(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    if not stat.S_ISREG(os.fstat(fd).st_mode):
        os.close(fd)
        raise OSError(f'Потрібен звичайний файл: {path}')
    return os.fdopen(fd, 'rb', buffering=0)


class Scan(QThread):
    result = Signal(str, str)

    def __init__(self, paths, duplicates):
        super().__init__()
        self.paths = paths
        self.duplicates = duplicates

    def run(self):
        errors = []
        sizes = defaultdict(list)
        seen = set()

        def error(exc):
            errors.append(str(exc))

        def candidates():
            for path in self.paths:
                if self.duplicates and os.path.isdir(path) and not os.path.islink(path):
                    for root, _, names in os.walk(path, onerror=error):
                        if self.isInterruptionRequested():
                            return
                        for name in names:
                            yield os.path.join(root, name)
                else:
                    yield path

        for path in candidates():
            if self.isInterruptionRequested():
                return
            try:
                info = os.lstat(path)
                if not stat.S_ISREG(info.st_mode):
                    if not self.duplicates:
                        errors.append(f'Не звичайний файл: {path}')
                    continue
                key = info.st_dev, info.st_ino
                if self.duplicates and key in seen:
                    continue
                seen.add(key)
                sizes[info.st_size].append(path)
            except OSError as exc:
                error(exc)

        groups = defaultdict(list)
        lines = []
        for size, paths in sizes.items():
            if self.duplicates and len(paths) < 2:
                continue
            for path in paths:
                if self.isInterruptionRequested():
                    return
                try:
                    digest = hashlib.sha256()
                    with regular(path) as f:
                        before = os.fstat(f.fileno())
                        while block := f.read(1024 * 1024):
                            if self.isInterruptionRequested():
                                return
                            digest.update(block)
                        after = os.fstat(f.fileno())
                        if size != after.st_size or before.st_mtime_ns != after.st_mtime_ns:
                            raise OSError(f'Файл змінився: {path}')
                    value = digest.hexdigest()
                    if self.duplicates:
                        groups[value].append(path)
                    else:
                        lines.append(value if len(self.paths) == 1 else f'{value}  {path}')
                except OSError as exc:
                    error(exc)
        if self.duplicates:
            for value, paths in groups.items():
                if len(paths) > 1:
                    lines.extend([f'SHA-256: {value}', *paths, ''])
            if not lines:
                lines.append('Дублікатів не знайдено.')
        text = '\n'.join(lines)
        clipboard = text if not self.duplicates and not errors else ''
        self.result.emit('\n'.join([text, *errors]), clipboard)


class Share(QDialog):
    def __init__(self, parent, paths):
        super().__init__(parent)
        self.setWindowTitle('Локальний доступ на 10 хвилин')
        self.paths = paths
        self.files = {}
        self.clients = set()
        self.server = QTcpServer(self)
        self.server.newConnection.connect(self.accept_client)
        self.timer = QTimer(self)
        self.timer.timeout.connect(self.tick)
        self.finished.connect(self.stop)
        layout = QVBoxLayout(self)
        layout.addWidget(QLabel('HTTP без шифрування. Кожен із посиланням у цій мережі\n'
                                'зможе завантажити вибрані файли. Лише для довіреної мережі.'))
        names = QListWidget()
        names.addItems(paths)
        layout.addWidget(names)
        self.address = QComboBox()
        for interface in QNetworkInterface.allInterfaces():
            for entry in interface.addressEntries():
                ip = entry.ip().toString()
                if any(ipaddress.ip_address(ip) in net for net in PRIVATE):
                    self.address.addItem(f'{interface.humanReadableName()} — {ip}', ip)
        layout.addWidget(self.address)
        self.start_button = QPushButton('Відкрити доступ' if self.address.count() else 'Немає приватної IPv4-адреси')
        self.start_button.setEnabled(bool(self.address.count()))
        self.start_button.clicked.connect(self.start)
        layout.addWidget(self.start_button)
        self.qr = QLabel()
        self.qr.setAlignment(Qt.AlignCenter)
        layout.addWidget(self.qr)
        self.link = QLineEdit()
        self.link.setReadOnly(True)
        layout.addWidget(self.link)
        self.close_button = QPushButton('Скасувати')
        self.close_button.clicked.connect(self.reject)
        layout.addWidget(self.close_button)

    def start(self):
        ip = self.address.currentData()
        self.route = '/' + secrets.token_urlsafe(24) + '/'
        try:
            for i, path in enumerate(self.paths):
                self.files[self.route + str(i)] = (regular(path), os.path.basename(path))
            if not self.server.listen(QHostAddress(ip), 0):
                raise OSError(self.server.errorString())
            self.host = f'{ip}:{self.server.serverPort()}'
            url = 'http://' + self.host + self.route
            image = subprocess.check_output(['qrencode', '-s', '5', '-o', '-', url], timeout=3)
            pix = QPixmap()
            if not pix.loadFromData(image):
                raise OSError('Не вдалося створити QR-код')
        except (OSError, subprocess.SubprocessError) as exc:
            self.stop()
            QMessageBox.warning(self, 'Помилка доступу', str(exc))
            return
        self.qr.setPixmap(pix)
        self.link.setText(url)
        self.address.setEnabled(False)
        self.start_button.setEnabled(False)
        self.close_button.setText('Припинити доступ')
        self.deadline = time.monotonic() + 600
        self.tick()
        self.timer.start(500)

    def tick(self):
        left = int(self.deadline - time.monotonic() + 0.999)
        if left <= 0:
            self.reject()
        else:
            self.start_button.setText(f'Залишилося {left // 60}:{left % 60:02d}')

    def stop(self):
        self.timer.stop()
        self.server.close()
        for sock in tuple(self.clients):
            sock.abort()
        for f, _ in self.files.values():
            f.close()
        self.files.clear()

    def accept_client(self):
        sock = self.server.nextPendingConnection()
        peer = ipaddress.ip_address(sock.peerAddress().toString())
        if len(self.clients) >= 12 or not any(peer in net for net in PRIVATE):
            sock.abort()
            sock.deleteLater()
            return
        self.clients.add(sock)
        sock.disconnected.connect(lambda: self.clients.discard(sock))
        sock.disconnected.connect(sock.deleteLater)
        sock.setReadBufferSize(8192)
        timeout = QTimer(sock)
        timeout.setSingleShot(True)
        timeout.timeout.connect(sock.abort)
        timeout.start(5000)

        def request():
            header, end, _ = bytes(sock.peek(8192)).partition(b'\r\n\r\n')
            if not end:
                if sock.bytesAvailable() >= 8192:
                    sock.abort()
                return
            timeout.stop()
            sock.readyRead.disconnect(request)
            lines = header.decode('latin1').split('\r\n')
            parts = lines[0].split(' ')
            if (len(parts) != 3 or parts[0] != 'GET' or
                    f'host: {self.host}' not in [line.lower() for line in lines[1:]]):
                sock.abort()
                return
            route = parts[1]
            common = ('HTTP/1.1 200 OK\r\nConnection: close\r\nCache-Control: no-store\r\n'
                      'Referrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n'
                      "Content-Security-Policy: default-src 'none'; frame-ancestors 'none'\r\n")
            if route == self.route:
                links = ''.join(f'<li><a href="{key}">{html.escape(name)}</a></li>'
                                for key, (_, name) in self.files.items())
                sock.write((common + 'Content-Type: text/html; charset=utf-8\r\n\r\n'
                            '<meta name="viewport" content="width=device-width"><h1>Файли</h1><ul>' + links + '</ul>').encode())
                sock.disconnectFromHost()
                return
            if route not in self.files:
                sock.write(b'HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n')
                sock.disconnectFromHost()
                return
            f, filename = self.files[route]
            name = quote(filename)
            size = os.fstat(f.fileno()).st_size
            offset = 0

            def pump():
                nonlocal offset
                if sock.bytesToWrite():
                    return
                if offset >= size:
                    sock.disconnectFromHost()
                    return
                try:
                    chunk = os.pread(f.fileno(), min(262144, size - offset), offset)
                except OSError:
                    sock.abort()
                    return
                if not chunk or sock.write(chunk) != len(chunk):
                    sock.abort()
                    return
                offset += len(chunk)

            sock.bytesWritten.connect(pump)
            sock.write((common + f'Content-Length: {size}\r\nContent-Type: application/octet-stream\r\n'
                        f"Content-Disposition: attachment; filename*=UTF-8''{name}\r\n\r\n").encode())

        sock.readyRead.connect(request)


PRIVATE = tuple(map(ipaddress.ip_network, ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16')))
ACTIONS = {'telegram': 'Telegram…', 'sha256': 'Скопіювати SHA-256',
           'share': 'Доступ через QR…', 'duplicates': 'Знайти дублікати'}


class Window(QWidget):
    def __init__(self, paths):
        super().__init__()
        self.setWindowTitle('PowerToys — Файли')
        self.resize(700, 450)
        self.job = None
        layout = QVBoxLayout(self)
        self.list = QListWidget()
        self.list.addItems(paths)
        layout.addWidget(self.list)
        buttons = QHBoxLayout()
        layout.addLayout(buttons)
        for title, action in [('Додати файли', self.add_files), ('Додати теку для пошуку', self.add_folder), ('Очистити', self.list.clear)]:
            button = QPushButton(title)
            button.clicked.connect(action)
            buttons.addWidget(button)
        actions = QHBoxLayout()
        layout.addLayout(actions)
        for key, title in ACTIONS.items():
            button = QPushButton(title)
            button.clicked.connect(lambda checked=False, key=key: self.run(key))
            actions.addWidget(button)
        self.output = QPlainTextEdit()
        self.output.setReadOnly(True)
        layout.addWidget(self.output)
        self.cancel = QPushButton('Зупинити обчислення')
        self.cancel.clicked.connect(self.interrupt)
        self.cancel.hide()
        layout.addWidget(self.cancel)

    def add_files(self):
        self.list.addItems(QFileDialog.getOpenFileNames(self, 'Виберіть файли')[0])

    def add_folder(self):
        path = QFileDialog.getExistingDirectory(self, 'Виберіть теку')
        if path:
            self.list.addItem(path)

    def run(self, action):
        if self.job and self.job.isRunning():
            return
        paths = list(dict.fromkeys(self.list.item(i).text() for i in range(self.list.count())))
        if not paths:
            self.output.setPlainText('Спершу додайте файли або теку.')
            return
        if action != 'duplicates' and any(not os.path.isfile(p) or os.path.islink(p) for p in paths):
            self.output.setPlainText('Виберіть лише звичайні файли без символічних посилань.')
            return
        if action == 'telegram':
            box = QMessageBox(self)
            box.setTextFormat(Qt.PlainText)
            box.setText(f'Передати файли ({len(paths)}) до Telegram Desktop?\nВиберіть одержувача й підтвердьте надсилання в Telegram.')
            box.setDetailedText('\n'.join(paths))
            box.setStandardButtons(QMessageBox.Yes | QMessageBox.Cancel)
            box.setDefaultButton(QMessageBox.Cancel)
            if box.exec() == QMessageBox.Yes:
                try:
                    subprocess.Popen(['telegram-desktop', '-sendpath', *paths], start_new_session=True)
                except OSError as exc:
                    self.output.setPlainText(str(exc))
            return
        if action == 'share':
            dialog = Share(self, paths)
            dialog.exec()
            dialog.deleteLater()
            return
        self.output.setPlainText('Обчислення SHA-256…')
        self.cancel.show()
        self.job = Scan(paths, action == 'duplicates')
        self.job.result.connect(self.done)
        self.job.finished.connect(self.cancel.hide)
        self.job.start()

    def done(self, text, clipboard):
        if clipboard:
            QApplication.clipboard().setText(clipboard)
            text = 'Скопійовано до буфера обміну.\n' + text
        self.output.setPlainText(text)

    def interrupt(self):
        if self.job and self.job.isRunning():
            self.job.requestInterruption()
            self.output.setPlainText('Зупинено.')

    def closeEvent(self, event):
        self.interrupt()
        if self.job:
            self.job.wait()
        event.accept()


if __name__ == '__main__':
    app = QApplication([sys.argv[0]])
    args = sys.argv[1:]
    action = args.pop(0)[2:] if args and args[0][2:] in ACTIONS and args[0].startswith('--') else None
    window = Window([os.path.abspath(path) for path in args])
    window.show()
    if action:
        QTimer.singleShot(0, lambda: window.run(action))
    sys.exit(app.exec())
