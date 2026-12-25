#!/usr/bin/python3
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import zipfile
import zlib

STORE = Path(os.environ.get('XDG_DATA_HOME') or Path.home() / '.local/share') / 'kde-powertoys/search'
DB = STORE / 'index.sqlite'
HTML = {'.htm', '.html', '.xhtml', '.xht'}
FORMATS = HTML | {'.epub', '.txt', '.md', '.rst', '.csv', '.log', '.json', '.xml', '.fb2', '.tex'}
LIMIT = 32 * 1024 * 1024


def extract(path):
    from lxml import html, etree

    def markup(data):
        if not data.strip():
            return ''
        root = html.fromstring(data.decode('utf-8-sig', errors='replace'), parser=html.HTMLParser(no_network=True))
        etree.strip_elements(root, 'script', 'style', with_tail=False)
        return ' '.join(root.itertext())

    if path.suffix.lower() == '.epub':
        remaining = LIMIT
        chapters = []
        with zipfile.ZipFile(path) as book:
            for part in book.infolist():
                if Path(part.filename).suffix.lower() not in HTML:
                    continue
                remaining -= part.file_size
                if remaining < 0:
                    raise ValueError('EPUB завеликий')
                chapters.append(markup(book.read(part)))
        return '\n'.join(chapters)
    data = path.read_bytes()
    if path.suffix.lower() in HTML | {'.xml', '.fb2'}:
        return markup(data)
    return data.decode('utf-8-sig', errors='replace')


def initialize():
    STORE.mkdir(mode=0o700, parents=True, exist_ok=True)
    with sqlite3.connect(DB) as db:
        db.executescript('''
            CREATE TABLE IF NOT EXISTS roots(path TEXT PRIMARY KEY);
            CREATE TABLE IF NOT EXISTS files(path TEXT PRIMARY KEY, stamp INTEGER, size INTEGER);
            CREATE VIRTUAL TABLE IF NOT EXISTS docs USING fts5(name, body);
        ''')
        return [r[0] for r in db.execute('SELECT path FROM roots ORDER BY path')]


def rebuild(roots, progress, cancelled):
    from lxml.etree import LxmlError
    failed = 0

    def inaccessible(error):
        nonlocal failed
        failed += 1

    with sqlite3.connect(DB) as db:
        db.execute('DELETE FROM roots')
        db.executemany('INSERT INTO roots VALUES (?)', [(r,) for r in roots])
        stale = {p: (i, stamp, size) for i, p, stamp, size in db.execute('SELECT rowid,* FROM files')}
        seen = set()
        for root in roots:
            if Path(root).resolve() != Path(root) or os.path.ismount(root):
                raise ValueError(f'Виберіть підтеку замість {root}')
            for base, dirs, names in os.walk(root, onerror=inaccessible):
                dirs[:] = [d for d in dirs if not d.startswith('.') and not os.path.ismount(os.path.join(base, d))]
                if cancelled():
                    db.rollback()
                    return
                for name in names:
                    if cancelled():
                        db.rollback()
                        return
                    path = Path(base, name)
                    if name.startswith('.') or path.suffix.lower() not in FORMATS or path in seen:
                        continue
                    if path.is_symlink() or not path.is_file() or not str(path).isprintable():
                        continue
                    seen.add(path)
                    if len(seen) % 25 == 1:
                        progress(f'Перевірено: {len(seen)} · {name}')
                    key = str(path)
                    old = stale.get(key)
                    try:
                        info = path.stat()
                        meta = (info.st_mtime_ns, info.st_size)
                        if old and old[1:] == meta:
                            del stale[key]
                            continue
                        if info.st_size > LIMIT:
                            raise ValueError('Файл завеликий')
                        body = extract(path)
                    except (OSError, ValueError, RuntimeError, EOFError, zipfile.BadZipFile, zlib.error, LxmlError):
                        failed += 1
                        continue
                    if old:
                        db.execute('DELETE FROM docs WHERE rowid=?', (old[0],))
                        del stale[key]
                    row = db.execute('INSERT OR REPLACE INTO files VALUES (?,?,?)', (key, *meta)).lastrowid
                    db.execute('INSERT INTO docs(rowid,name,body) VALUES (?,?,?)', (row, name, body))
        for row, _, _ in stale.values():
            db.execute('DELETE FROM docs WHERE rowid=?', (row,))
            db.execute('DELETE FROM files WHERE rowid=?', (row,))
        count = db.execute('SELECT count(*) FROM files').fetchone()[0]
    progress(f'У покажчику: {count} · Пропущено через розмір чи помилку: {failed}')


def search(text, limit):
    words = re.findall(r'[^\W_]+', text[:256])
    if not words or not DB.exists():
        return []
    query = ' '.join(f'"{w}"*' for w in words)
    with sqlite3.connect(DB.as_uri() + '?mode=ro', uri=True, timeout=0.2) as db:
        rows = db.execute('''SELECT path, snippet(docs,1,'‹','›','…',16)
            FROM docs JOIN files ON files.rowid=docs.rowid
            WHERE docs MATCH ? ORDER BY rank LIMIT ?''', (query, limit))
        return [(Path(p), ' '.join(s[:400].split())) for p, s in rows if Path(p).is_file()]


def runner():
    import dbus.service
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib
    from PyQt6.QtCore import QSettings
    settings = QSettings('KDEPowerToys', 'kde-powertoys')
    interface = 'org.kde.krunner1'

    class Runner(dbus.service.Object):
        token = ''

        @dbus.service.method(interface, in_signature='s', out_signature='a(sssida{sv})')
        def Match(self, query):
            settings.sync()
            if not settings.value('search/enabled', True, type=bool):
                return []
            try:
                hits = search(query, 8)
            except sqlite3.Error:
                return []
            return [(str(path), path.name, 'text-x-generic', 30, 0.85 - n * .03,
                     {'subtext': snippet or str(path.parent), 'urls': dbus.Array([path.as_uri()], signature='s')})
                    for n, (path, snippet) in enumerate(hits)]

        @dbus.service.method(interface, out_signature='a(sss)')
        def Actions(self):
            return [('folder', 'Відкрити теку', 'folder-open')]

        @dbus.service.method(interface, in_signature='s')
        def SetActivationToken(self, token):
            self.token = str(token)

        @dbus.service.method(interface, in_signature='ss')
        def Run(self, match, action):
            env = os.environ.copy()
            if self.token:
                env['XDG_ACTIVATION_TOKEN'] = self.token
                self.token = ''
            path = Path(match)
            with sqlite3.connect(DB.as_uri() + '?mode=ro', uri=True) as db:
                if db.execute('SELECT 1 FROM files WHERE path=?', (match,)).fetchone() and path.is_file():
                    subprocess.Popen(['xdg-open', str(path.parent if action == 'folder' else path)], env=env)

    DBusGMainLoop(set_as_default=True)
    name = dbus.service.BusName('org.kde.runners.ptsearch', bus=dbus.SessionBus(), do_not_queue=True)
    service = Runner(name, '/runner')
    GLib.MainLoop().run()


def gui():
    from PyQt6.QtCore import QThread, QUrl, Qt, pyqtSignal
    from PyQt6.QtGui import QDesktopServices
    from PyQt6.QtWidgets import (QApplication, QFileDialog, QHBoxLayout, QLabel, QLineEdit,
                                 QListWidget, QPushButton, QTreeWidget, QTreeWidgetItem, QVBoxLayout, QWidget)

    class Indexer(QThread):
        status = pyqtSignal(str)

        def run(self):
            try:
                rebuild(self.roots, self.status.emit, self.isInterruptionRequested)
            except (OSError, sqlite3.Error, ValueError) as error:
                self.status.emit(f'Не вдалося оновити покажчик: {error}')

    app = QApplication(sys.argv)
    win = QWidget()
    win.setWindowTitle('Пошук у файлах · PowerToys')
    win.resize(850, 550)
    layout = QVBoxLayout(win)
    layout.addWidget(QLabel('Виберіть теки й оновіть локальний покажчик для пошуку тут і в KRunner (від 3 символів).'))
    layout.addWidget(QLabel('EPUB, HTML, FB2, текстові файли до 32 МіБ · Без прихованих файлів і символічних посилань'))
    folders = QListWidget()
    folders.setMaximumHeight(100)
    folders.addItems(initialize())
    layout.addWidget(folders)
    actions = QHBoxLayout()
    layout.addLayout(actions)
    status = QLabel('Зміни тек і файлів набудуть чинності після оновлення покажчика.')
    status.setTextFormat(Qt.TextFormat.PlainText)
    status.setWordWrap(True)
    layout.addWidget(status)
    field = QLineEdit()
    field.setPlaceholderText('Слова з назви чи вмісту · Enter для пошуку')
    bar = QHBoxLayout()
    bar.addWidget(field)
    layout.addLayout(bar)
    results = QTreeWidget()
    results.setRootIsDecorated(False)
    results.setHeaderLabels(['Файл', 'Уривок', 'Тека'])
    results.setColumnWidth(0, 190)
    results.setColumnWidth(1, 420)
    layout.addWidget(results)
    worker = Indexer()
    worker.status.connect(status.setText)

    def roots():
        return [folders.item(i).text() for i in range(folders.count())]

    def add(path):
        if path:
            p = Path(path).resolve()
            if os.path.ismount(p):
                status.setText('Виберіть підтеку, а не весь диск.')
            elif p.is_dir() and str(p) not in roots():
                folders.addItem(str(p))

    def lookup():
        results.clear()
        try:
            hits = search(field.text(), 100)
        except sqlite3.Error as error:
            status.setText(f'Помилка пошуку: {error}')
            return
        for path, snippet in hits:
            item = QTreeWidgetItem(results, [path.name, snippet, str(path.parent)])
            item.setToolTip(1, snippet)
            item.setToolTip(2, str(path))
        status.setText(f'Показано результатів: {len(hits)} (до 100)')

    def start():
        results.clear()
        for button in controls:
            button.setEnabled(False)
        status.setText('Оновлення покажчика…')
        worker.roots = roots()
        worker.start()

    def button(row, title, callback):
        b = QPushButton(title)
        row.addWidget(b)
        b.clicked.connect(callback)
        return b

    controls = [button(actions, 'Додати теку', lambda: add(QFileDialog.getExistingDirectory(win, 'Виберіть теку'))),
                button(actions, 'Вилучити зі списку', lambda: folders.takeItem(folders.currentRow())),
                button(actions, 'Оновити покажчик', start), button(bar, 'Знайти', lookup), field]
    worker.finished.connect(lambda: [b.setEnabled(True) for b in controls])
    field.returnPressed.connect(lookup)
    results.itemActivated.connect(lambda item, col: QDesktopServices.openUrl(QUrl.fromLocalFile(str(Path(item.text(2), item.text(0))))))
    for arg in sys.argv[1:]:
        p = Path(arg)
        if p.is_file():
            field.setText(p.stem)
        else:
            add(arg)
    field.setFocus()
    win.show()
    app.exec()
    worker.requestInterruption()
    worker.wait()


if __name__ == '__main__':
    if sys.argv[1:] == ['--runner']:
        runner()
    else:
        gui()
