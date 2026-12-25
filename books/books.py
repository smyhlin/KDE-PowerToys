#!/usr/bin/python3 -I
import io
import os
from pathlib import Path
import posixpath
import re
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import unquote, urlsplit
from zipfile import BadZipFile, ZipFile, ZIP_STORED, ZIP_DEFLATED
from zlib import error as CompressionError

from lxml import etree as xml
from PIL import Image, ImageOps
from PyQt6 import QtWidgets as W
from PyQt6.QtCore import QSettings, QTimer

DC = '{http://purl.org/dc/elements/1.1/}'
FIELDS = {'title': 'Назва', 'creator': 'Автор', 'language': 'Мова', 'publisher': 'Видавець'}
FORMATS = {'image/jpeg': 'JPEG', 'image/png': 'PNG', 'image/webp': 'WEBP', 'image/gif': 'GIF'}


def parse(z, name):
    if z.getinfo(name).file_size > 32 << 20:
        raise ValueError(f'Завеликий XML: {name}')
    return xml.fromstring(z.read(name), xml.XMLParser(resolve_entities=False, no_network=True))


def member(base, href):
    url = urlsplit(href)
    if url.scheme or url.netloc:
        return None
    path = posixpath.normpath(posixpath.join(posixpath.dirname(base), unquote(url.path)))
    if path.startswith(('/', '../')) or path == '..':
        raise ValueError(f'Недопустимий шлях: {href}')
    return path


class Book:
    def __init__(self, z):
        names = z.namelist()
        if len(set(names)) != len(names) or sum(i.file_size for i in z.infolist()) > 2 << 30:
            raise ValueError('Повторені шляхи або понад 2 ГіБ розпакованих даних')
        container = parse(z, 'META-INF/container.xml')
        rootfile = container.find('.//{*}rootfile')
        if rootfile is None:
            raise ValueError('Відсутній rootfile у container.xml')
        self.path = rootfile.attrib['full-path']
        self.root = parse(z, self.path)
        self.meta = self.root.find('{*}metadata')
        if self.meta is None:
            raise ValueError('Відсутній блок metadata')
        self.items = self.root.findall('{*}manifest/{*}item')
        self.files = {i.attrib['id']: member(self.path, i.attrib['href']) for i in self.items}
        legacy = self.meta.find("{*}meta[@name='cover']")
        cid = legacy.get('content') if legacy is not None else 'cover'
        images = [i for i in self.items if i.get('media-type', '').startswith('image/')]
        cover = next((i for i in images if 'cover-image' in i.get('properties', '').split()), None)
        if cover is None:
            cover = next((i for i in images if i.get('id') == cid), None)
        self.cover = self.files[cover.get('id')] if cover is not None else None
        self.mime = cover.get('media-type') if cover is not None else None

    def validate(self, z):
        issues = []
        first = z.infolist()[0]
        if (first.filename != 'mimetype' or first.compress_type != ZIP_STORED or
                z.read(first) != b'application/epub+zip'):
            issues.append('Першим має бути нестиснений mimetype зі значенням application/epub+zip')
        bad = z.testzip()
        if bad:
            issues.append('Помилка CRC: ' + bad)
        for key in ('identifier', 'title', 'language'):
            if not self.meta.findtext(DC + key, '').strip():
                issues.append('Немає dc:' + key)
        if not self.items or len(self.items) != len(self.files):
            issues.append('Порожній маніфест або повторені ID')
        for item in self.items:
            name = self.files[item.get('id')]
            if name is None:
                continue
            if name not in z.NameToInfo:
                issues.append('Відсутній файл: ' + name)
            elif item.get('media-type', '').endswith('+xml'):
                try:
                    parse(z, name)
                except xml.XMLSyntaxError as e:
                    issues.append(f'{name}: {e}')
        refs = self.root.findall('{*}spine/{*}itemref')
        if not refs:
            issues.append('Немає порядку читання (spine)')
        for ref in refs:
            if ref.get('idref') not in self.files:
                issues.append(f"Невідомий ID у spine: {ref.get('idref')}")
        return '\n'.join(issues) or 'Базову перевірку ZIP, метаданих, маніфесту, XML і порядку читання пройдено.'

    def audit(self, z):
        alerts = []
        chapters = uk = cyr = total = 0
        language = self.meta.findtext(DC + 'language', '')
        if language.lower().split('-')[0] != 'uk':
            alerts.append('Мова книги не uk: ' + language)
        for item in self.items:
            name = self.files[item.get('id')]
            if not name or item.get('media-type') != 'application/xhtml+xml':
                continue
            body = parse(z, name).find('{*}body')
            if body is None:
                continue
            chapters += 1
            xml.strip_elements(body, '{*}script', '{*}style', with_tail=False)
            text = ' '.join(body.itertext()).lower()
            uk += len(re.findall('[іїєґ]', text))
            c = len(re.findall('[а-яіїєґё]', text))
            cyr += c
            if c > 500 and not re.search('[іїєґ]', text):
                alerts.append(f'{name}: немає літер і, ї, є, ґ')
            if len(re.findall('[a-z]', text)) > max(c, 150):
                alerts.append(f'{name}: переважає латиниця')
            for match in re.finditer(r'\b(?:\w*[ыэёъ]\w*|что|это|если|который|потому|только|очень)\b', text):
                total += 1
                if total <= 100:
                    alerts.append(f'{name}: …{text[max(0,match.start()-25):match.end()+25]}…')
        return (f'Евристична перевірка: XHTML — {chapters}, кирилиця — {cyr}, і/ї/є/ґ — {uk}.\n'
                f'Можливі росіянізми або неперекладені слова: {total} (до 100 прикладів).\n' + '\n'.join(alerts))


def save_copy(z, path, changed, data):
    if 'META-INF/signatures.xml' in z.NameToInfo:
        raise ValueError('Редагування порушить цифровий підпис книги')
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        scratch = Path(tmp.name)
    try:
        with ZipFile(scratch, 'w', compression=ZIP_DEFLATED) as out:
            out.comment = z.comment
            out.writestr('mimetype', b'application/epub+zip', ZIP_STORED)
            for entry in z.infolist():
                if entry.filename == 'mimetype':
                    continue
                if entry.filename == changed:
                    out.writestr(changed, data, ZIP_DEFLATED)
                else:
                    with z.open(entry) as src, out.open(entry.filename, 'w') as dst:
                        shutil.copyfileobj(src, dst)
        os.replace(scratch, path)
    finally:
        scratch.unlink(missing_ok=True)


class Window(W.QWidget):
    def __init__(self, source):
        super().__init__()
        self.setWindowTitle('Інструменти EPUB')
        self.resize(630, 420)
        layout = W.QVBoxLayout(self)
        self.source = W.QLineEdit(source)
        layout.addWidget(self.source)
        browse = W.QPushButton('Вибрати EPUB…')
        browse.clicked.connect(self.browse)
        layout.addWidget(browse)
        grid = W.QGridLayout()
        layout.addLayout(grid)
        actions = {'extract': 'Витягти обкладинку…', 'replace': 'Замінити обкладинку…',
                   'edit': 'Метадані…', 'validate': 'Перевірити структуру',
                   'audit': 'Аудит українського тексту', 'translate': 'Перекласти локально…'}
        for i, (key, title) in enumerate(actions.items()):
            button = W.QPushButton(title)
            button.clicked.connect(lambda _, k=key: self.run(k))
            grid.addWidget(button, i // 2, i % 2)
        self.report = W.QPlainTextEdit(readOnly=True)
        self.report.setPlaceholderText('Зміни зберігаються в окрему копію книги.')
        layout.addWidget(self.report)

    def browse(self):
        name, _ = W.QFileDialog.getOpenFileName(self, 'Книга', '', 'EPUB (*.epub)')
        if name:
            self.source.setText(name)
            self.report.clear()
        return name

    def form(self, title, values):
        dialog = W.QDialog(self)
        dialog.setWindowTitle(title)
        layout = W.QFormLayout(dialog)
        inputs = []
        for label, value in values:
            field = W.QLineEdit(value)
            field.setMinimumWidth(330)
            layout.addRow(label, field)
            inputs.append(field)
        buttons = W.QDialogButtonBox(W.QDialogButtonBox.StandardButton.Ok | W.QDialogButtonBox.StandardButton.Cancel)
        buttons.accepted.connect(dialog.accept)
        buttons.rejected.connect(dialog.reject)
        layout.addRow(buttons)
        if dialog.exec():
            return [field.text().strip() for field in inputs]

    def translate(self, source, book):
        settings = QSettings('KDE-PowerToys', 'books')
        cli = shutil.which('epub-translator') or str(Path.home()/'.local/bin/epub-translator')
        values = self.form('Переклад українською • локальний OpenAI API', [
            ('epub-translator', settings.value('cli', cli)), ('Мова оригіналу', book.meta.findtext(DC+'language', 'en')),
            ('Модель', settings.value('model', '')), ('Порт 127.0.0.1', settings.value('port', '8080'))])
        if not values:
            return
        cli, lang, model, port = values
        if not Path(cli).is_absolute() or not os.access(cli, os.X_OK) or not Path(cli).is_file():
            raise ValueError('Вкажіть повний шлях до виконуваного файла epub-translator')
        if not lang or not model or not port.isdecimal() or not 1 <= int(port) <= 65535:
            raise ValueError('Вкажіть мову, модель та порт 1–65535')
        for key, value in [('cli', cli), ('model', model), ('port', port)]:
            settings.setValue(key, value)
        if W.QMessageBox.question(self, 'Локальний переклад', f'Передати {source.name} моделі {model} на 127.0.0.1:{port}?\nРезультат — у новій теці поруч із книгою.') != W.QMessageBox.StandardButton.Yes:
            return
        folder = Path(tempfile.mkdtemp(prefix='translation-', dir=source.parent))
        env = dict(os.environ, NO_PROXY='127.0.0.1', no_proxy='127.0.0.1')
        env.setdefault('TRANSLATOR_API_KEY', 'local')
        subprocess.Popen(['konsole', '--hold', '-e', cli, 'translate', str(source), '--source-lang', lang,
                          '--target-lang', 'uk', '--model', model, '--provider', 'openai', '--base-url',
                          f'http://127.0.0.1:{int(port)}/v1', '--api-key-env', 'TRANSLATOR_API_KEY',
                          '--work-dir', str(folder/'checkpoint'), '--output', str(folder/'translated.epub')],
                         env=env, cwd=folder)
        self.report.setPlainText(f'Стежте за перекладом у Konsole. Тека результатів: {folder}')

    def run(self, action):
        try:
            if not self.source.text() and not self.browse():
                return
            source = Path(self.source.text()).expanduser().resolve(strict=True)
            self.report.clear()
            with ZipFile(source) as z:
                book = Book(z)
                if action in ('audit', 'validate'):
                    self.report.setPlainText(getattr(book, action)(z))
                    return
                if action == 'translate':
                    self.translate(source, book)
                    return
                if action == 'edit':
                    values = self.form('Метадані • перше значення кожного поля', [
                        (label, book.meta.findtext(DC + key, '')) for key, label in FIELDS.items()])
                    if not values:
                        return
                    if not values[0] or not values[2]:
                        raise ValueError('Назва та мова обов’язкові')
                    for key, value in zip(FIELDS, values):
                        node = book.meta.find(DC + key)
                        if node is None and value:
                            node = xml.SubElement(book.meta, DC + key)
                        if node is not None:
                            node.text = value
                    changed = book.path
                    data = xml.tostring(book.root.getroottree(), encoding='UTF-8', xml_declaration=True)
                else:
                    changed = book.cover
                    if not changed:
                        raise ValueError('Не знайдено оголошеної локальної обкладинки EPUB 2/3')
                    if action == 'replace':
                        if book.mime not in FORMATS:
                            raise ValueError(f'Заміна формату {book.mime} не підтримується')
                        name, _ = W.QFileDialog.getOpenFileName(self, 'Нова обкладинка', '', 'Зображення (*.jpg *.jpeg *.png *.webp *.gif)')
                        if not name:
                            return
                        buf = io.BytesIO()
                        with Image.open(name) as image:
                            image = ImageOps.exif_transpose(image)
                            if book.mime == 'image/jpeg':
                                image = image.convert('RGB')
                            image.save(buf, FORMATS[book.mime], quality=95)
                        data = buf.getvalue()
                suffix = '.edited.epub'
                if action == 'extract':
                    ext = {**FORMATS, 'image/svg+xml': 'svg', 'image/avif': 'avif'}.get(book.mime, 'bin')
                    suffix = '.cover.' + ext.lower()
                target, _ = W.QFileDialog.getSaveFileName(self, 'Зберегти як', str(source.with_suffix(suffix)))
                if not target:
                    return
                path = Path(target)
                if path.exists() and path.samefile(source):
                    raise ValueError('Виберіть інший файл, щоб не втратити оригінал')
                if action == 'extract':
                    with z.open(changed) as src, path.open('wb') as dst:
                        shutil.copyfileobj(src, dst)
                else:
                    save_copy(z, path, changed, data)
                self.report.setPlainText(f'Збережено: {path}')
        except (OSError, ValueError, KeyError, RuntimeError, xml.XMLSyntaxError,
                Image.DecompressionBombError, BadZipFile, CompressionError, EOFError) as error:
            self.report.setPlainText(f'Не вдалося виконати дію: {error}')


if __name__ == '__main__':
    app = W.QApplication(sys.argv)
    args = app.arguments()[1:]
    action = args.pop(0)[2:] if args and args[0].startswith('--') else ''
    window = Window(args[0] if args else '')
    window.show()
    if action in ('edit', 'extract', 'replace', 'validate', 'audit', 'translate'):
        QTimer.singleShot(0, lambda: window.run(action))
    sys.exit(app.exec())
