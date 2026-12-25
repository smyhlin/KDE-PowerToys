#!/usr/bin/python3
import copy
import fcntl
import hashlib
import lzma
import os
from pathlib import Path, PureWindowsPath
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import zipfile
import zlib
from contextlib import contextmanager

from PyQt6.QtWidgets import QApplication, QFileDialog, QInputDialog, QMessageBox

TITLE = 'Вкладені архіви'
LIMIT = 1024 ** 3
SUFFIXES = ('.zip', '.epub', '.tar', '.tgz', '.tar.gz', '.tbz2', '.tar.bz2',
            '.txz', '.tar.xz', '.tar.zst')


def require(ok, message):
    if not ok:
        raise ValueError(message)


@contextmanager
def regular(path):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), 'rb') as stream:
        info = os.fstat(stream.fileno())
        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1,
                'Потрібен звичайний файл без посилань.')
        require(info.st_size <= LIMIT, 'Файл перевищує 1 ГіБ.')
        yield stream


def digest(stream):
    stream.seek(0)
    return hashlib.file_digest(stream, 'sha256').digest()


def archive(stream):
    stream.seek(0)
    magic = stream.read(6)
    stream.seek(0)
    if magic.startswith(b'PK'):
        return zipfile.ZipFile(stream), 'zip'
    for prefix, codec in [(b'\x1f\x8b', 'gz'), (b'BZh', 'bz2'),
                          (b'\xfd7zXZ', 'xz'), (b'\x28\xb5\x2f\xfd', 'zst'), (b'', '')]:
        if magic.startswith(prefix):
            return tarfile.open(fileobj=stream, mode='r:' + codec), codec


def members(src, codec):
    files = {}
    names = set()
    total = 0
    for entry in src.infolist() if codec == 'zip' else src:
        if codec == 'zip':
            name, size, directory = entry.orig_filename, entry.file_size, entry.is_dir()
            kind = stat.S_IFMT(entry.external_attr >> 16)
            require(not entry.flag_bits & 1, 'Зашифровані архіви не підтримуються.')
            safe = kind in (0, stat.S_IFDIR if directory else stat.S_IFREG)
        else:
            name, size, directory = entry.name, entry.size, entry.isdir()
            safe = directory or (entry.isfile() and not entry.issparse())
        require(safe and not (directory and size), 'Посилання та спеціальні файли заборонено.')
        require(name and '\\' not in name and not PureWindowsPath(name).anchor
                and '..' not in name.split('/') and name.isprintable(), 'Небезпечний шлях в архіві.')
        key = os.path.normpath(name)
        require(key not in names and (directory or key != '.'), 'Неоднозначні шляхи в архіві.')
        names.add(key)
        total += size
        require(0 <= size and total <= LIMIT and len(names) <= 50000,
                'Ліміт одного рівня: 1 ГіБ після розпакування та 50 000 записів.')
        if not directory:
            files[name] = entry
    return files


def reader(src, entry, codec):
    return src.open(entry) if codec == 'zip' else src.extractfile(entry)


def repack(src, codec, selected, changed, output):
    with regular(changed) as replacement:
        size = os.fstat(replacement.fileno()).st_size
        if codec == 'zip':
            with zipfile.ZipFile(output, 'x') as dest:
                dest.comment = src.comment
                for entry in src.infolist():
                    meta = copy.copy(entry)
                    if entry is selected:
                        meta.file_size = size
                    with dest.open(meta, 'w') as target:
                        if entry is selected:
                            shutil.copyfileobj(replacement, target)
                        else:
                            with src.open(entry) as original:
                                shutil.copyfileobj(original, target)
        else:
            with tarfile.open(output, 'x:' + codec) as dest:
                for entry in src:
                    if entry is selected:
                        meta = copy.copy(entry)
                        meta.size = size
                        meta.pax_headers = entry.pax_headers.copy()
                        meta.pax_headers.pop('size', None)
                        dest.addfile(meta, replacement)
                    elif entry.isdir():
                        dest.addfile(entry)
                    else:
                        with src.extractfile(entry) as original:
                            dest.addfile(entry, original)
    validate(output, codec)


def validate(path, expected):
    with regular(path) as stream:
        src, codec = archive(stream)
        with src:
            require(codec == expected, 'Змінено формат архіву.')
            members(src, codec)
            if codec == 'zip':
                require(src.testzip() is None, 'Помилка перевірки ZIP.')


def edit(stream, label, work, depth=0):
    require(depth < 8, 'Максимальна глибина: 8 архівів.')
    src, codec = archive(stream)
    with src:
        entries = members(src, codec)
        require(entries, 'В архіві немає файлів.')
        name, ok = QInputDialog.getItem(None, TITLE, f'{label}\nВиберіть файл або вкладений архів:',
                                         list(entries), 0, False)
        if not ok:
            return None
        # Never interpret an archive path as a filesystem destination.
        suffix = next((s for s in SUFFIXES if name.lower().endswith(s)), None)
        item = work / f'item-{depth}{suffix or Path(name).suffix}'
        with reader(src, entries[name], codec) as data, item.open('xb') as dest:
            shutil.copyfileobj(data, dest)
        nested = suffix is not None
        if nested:
            action, ok = QInputDialog.getItem(None, TITLE, name,
                                              ['Вибрати файл усередині', 'Редагувати в Ark'], 0, False)
            if not ok:
                return None
        if nested and action != 'Редагувати в Ark':
            with regular(item) as child:
                changed = edit(child, name, work, depth + 1)
            if not changed:
                return None
        else:
            with regular(item) as data:
                before = digest(data)
                if nested:
                    inner, expected = archive(data)
                    with inner:
                        members(inner, expected)
            command = ['/usr/bin/ark'] if nested else ['/usr/bin/kate', '-n', '-b']
            subprocess.run([*command, str(item)], check=True)
            with regular(item) as data:
                if digest(data) == before:
                    return None
            if nested:
                validate(item, expected)
            changed = item
        output = work / f'repacked-{depth}'
        repack(src, codec, entries[name], changed, output)
        return output


def save(path, source, before, result):
    info = os.fstat(source.fileno())
    require(info.st_uid == os.getuid(), 'Архів належить іншому користувачу.')
    with regular(result) as data:
        os.fchmod(data.fileno(), stat.S_IMODE(info.st_mode) & 0o777)
        os.fsync(data.fileno())
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix=path.name + '.', suffix='.bak',
                                     delete=False) as backup:
        source.seek(0)
        shutil.copyfileobj(source, backup)
        backup.flush()
        os.fsync(backup.fileno())
        require(digest(backup) == before, 'Оригінал змінився. Збереження скасовано.')
    with regular(path) as current:
        require(os.path.samestat(info, os.fstat(current.fileno())) and digest(current) == before,
                'Оригінал змінився. Збереження скасовано.')
    os.replace(result, path)
    return backup.name


def main():
    app = QApplication([sys.argv[0]])
    paths = sys.argv[1:]
    if not paths:
        paths, _ = QFileDialog.getOpenFileNames(None, TITLE, '',
                                                'Архіви (' + ' '.join('*' + s for s in SUFFIXES) + ')')
    for filename in paths:
        try:
            path = Path(filename).absolute()
            with regular(path) as source, tempfile.TemporaryDirectory(dir=path.parent) as tmp:
                fcntl.flock(source, fcntl.LOCK_EX | fcntl.LOCK_NB)
                before = digest(source)
                result = edit(source, path.name, Path(tmp))
                if result:
                    backup = save(path, source, before, result)
                    QMessageBox.information(None, TITLE, f'Архів оновлено. Резервна копія:\n{backup}')
        except (OSError, ValueError, EOFError, RuntimeError, zipfile.BadZipFile, zlib.error, lzma.LZMAError,
                tarfile.TarError, subprocess.CalledProcessError) as error:
            QMessageBox.critical(None, TITLE, f'Архів не замінено.\n{error}')


if __name__ == '__main__':
    main()
