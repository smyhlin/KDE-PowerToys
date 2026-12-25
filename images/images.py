#!/usr/bin/python3
import errno
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageOps

ACTIONS = {
    'png': 'Перетворити на PNG', 'webp': 'Перетворити на WebP',
    'avif': 'Перетворити на AVIF', 'cut': 'Видалити тло (GrabCut)',
    'upscale': 'Збільшити за допомогою ШІ', 'ocr': 'Розпізнати текст',
    'clean': 'Видалити метадані (PNG)', 'compress': 'Стиснути до заданого розміру (WebP)',
}
AI = Path(os.environ.get('PT_AI_DIR') or (Path.home() / '.local/share/kde-powertoys/models'))
RUNTIME = AI / 'venv/bin/python'
MODEL = AI / 'RealESRGAN_x4plus_anime_6B.pth'


def cut(image):
    import cv2
    import numpy as np
    preview = image.convert('RGB')
    preview.thumbnail((1280, 1280))
    w, h = preview.size
    if min(w, h) < 5:
        raise ValueError('Замале зображення для GrabCut')
    border = max(1, min(w, h) // 50)
    rect = (border, border, w - 2 * border, h - 2 * border)
    mask, _, _ = cv2.grabCut(np.asarray(preview), None, rect, None, None, 5, cv2.GC_INIT_WITH_RECT)
    alpha = (mask & 1) * 255
    if not alpha.any():
        raise ValueError('Не вдалося відокремити об’єкт від тла')
    from PIL import ImageChops
    image.putalpha(ImageChops.multiply(image.getchannel('A'), Image.fromarray(alpha).resize(image.size)))
    return image


def upscale(image, model):
    import numpy as np
    import torch
    from spandrel import ModelLoader
    device = 'cuda' if torch.cuda.is_available() else 'cpu'
    net = ModelLoader().load_from_file(model).eval().to(device)
    scale = net.scale
    w, h = image.size
    if scale <= 1 or net.input_channels != 3 or net.output_channels != 3:
        raise ValueError('Потрібна RGB-модель збільшення Spandrel')
    if w * h * scale**2 > 150_000_000:
        raise ValueError('Результат перевищує 150 Мп')
    result = Image.new('RGB', (w * scale, h * scale))
    # Discard overlapping context rather than stitching raw tile edges.
    with torch.inference_mode():
        for y in range(0, h, 256):
            for x in range(0, w, 256):
                left, top = max(0, x - 32), max(0, y - 32)
                tile = image.crop((left, top, min(x + 288, w), min(y + 288, h))).convert('RGB')
                tensor = torch.from_numpy(np.array(tile)).permute(2, 0, 1).to(device, torch.float32) / 255
                pixels = net(tensor[None])[0].clamp_(0, 1).mul_(255).round_().byte().permute(1, 2, 0)
                a, b = (x - left) * scale, (y - top) * scale
                data = pixels[b:b + 256 * scale, a:a + 256 * scale].cpu().numpy()
                result.paste(Image.fromarray(data), (x * scale, y * scale))
    alpha = image.getchannel('A')
    if alpha.getextrema()[0] < 255:
        result.putalpha(alpha.resize(result.size, Image.Resampling.LANCZOS))
    return result


def compress(image, path, limit):
    from io import BytesIO
    while True:
        lo, hi, best = 1, 100, None
        while lo <= hi:
            quality = (lo + hi) // 2
            buf = BytesIO()
            image.save(buf, 'WEBP', quality=quality)
            if buf.tell() <= limit:
                best = buf
                lo = quality + 1
            else:
                hi = quality - 1
        if best:
            path.write_bytes(best.getbuffer())
            return
        if image.size == (1, 1):
            raise ValueError('Заданий розмір недосяжний')
        image = image.resize(tuple(max(1, n * 3 // 4) for n in image.size), Image.Resampling.LANCZOS)


def process(source, action, size, language, runtime, model):
    ext = {'ocr': 'txt', 'compress': 'webp', 'webp': 'webp', 'avif': 'avif'}.get(action, 'png')
    with tempfile.TemporaryDirectory(dir=source.parent) as directory:
        out = Path(directory) / f'output.{ext}'
        with Image.open(source) as original:
            if getattr(original, 'n_frames', 1) != 1:
                raise ValueError('Виберіть однокадрове зображення')
            image = ImageOps.exif_transpose(original).convert('RGBA')
        image.info.clear()
        if action in ('cut', 'upscale', 'ocr'):
            tmp = Path(directory) / 'input.png'
            image.save(tmp)
            if action == 'ocr':
                cmd = ['tesseract', str(tmp), str(out.with_suffix('')), '-l', language]
            else:
                cmd = [runtime, os.path.abspath(__file__), '--infer', action, str(tmp), str(out), model]
            run = subprocess.run(cmd, stderr=subprocess.PIPE, text=True)
            if run.returncode:
                raise RuntimeError(run.stderr.strip()[-600:] or f'Код виходу: {run.returncode}')
            if action == 'ocr' and not out.read_text().strip():
                raise ValueError('Текст не знайдено')
        elif action == 'compress':
            compress(image, out, size * 1024)
        else:
            image.save(out, quality=90)
        # Publish only complete files, never replacing existing results or symlinks.
        number = 1
        while True:
            suffix = '' if number == 1 else f'-{number}'
            dest = source.with_name(f'{source.stem}-{action}{suffix}.{ext}')
            try:
                os.link(out, dest)
                return dest
            except FileExistsError:
                number += 1
            except OSError as error:
                if error.errno not in (errno.EPERM, errno.EOPNOTSUPP, errno.ENOSYS):
                    raise
                # FAT and some removable drives cannot create hard links.
                try:
                    target = dest.open('xb')
                except FileExistsError:
                    number += 1
                    continue
                try:
                    with target, out.open('rb') as data:
                        shutil.copyfileobj(data, target)
                except OSError:
                    dest.unlink()
                    raise
                return dest


if __name__ == '__main__' and sys.argv[1:2] == ['--infer']:
    _, _, operation, src, dst, weights = sys.argv
    with Image.open(src) as img:
        (cut(img) if operation == 'cut' else upscale(img, weights)).save(dst)
    sys.exit()

from PySide6.QtCore import QThread, Signal, QSettings
from PySide6.QtWidgets import (QApplication, QWidget, QFileDialog, QPushButton, QVBoxLayout,
                               QComboBox, QSpinBox, QLineEdit, QPlainTextEdit, QLabel, QFormLayout)


class Batch(QThread):
    message = Signal(str)

    def __init__(self, files, options):
        super().__init__()
        self.files = files
        self.options = options

    def run(self):
        for name in self.files:
            if self.isInterruptionRequested():
                break
            try:
                path = process(Path(name).absolute(), *self.options)
                self.message.emit(f'Збережено: {path}')
            except (OSError, ValueError, RuntimeError, Image.DecompressionBombError, SyntaxError) as error:
                self.message.emit(f'{name}: {error}')


class Window(QWidget):
    def __init__(self, args):
        super().__init__()
        self.setWindowTitle('PowerToys — Зображення')
        self.resize(610, 420)
        self.settings = QSettings('KDE-PowerToys', 'Images')
        self.batch = None
        layout = QVBoxLayout(self)
        self.pick = QPushButton('Вибрати зображення…')
        self.pick.clicked.connect(self.choose)
        layout.addWidget(self.pick)
        self.form = QFormLayout()
        layout.addLayout(self.form)
        self.action = QComboBox()
        for key, label in ACTIONS.items():
            self.action.addItem(label, key)
        if args and args[0].startswith('--') and args[0][2:] in ACTIONS:
            self.action.setCurrentIndex(self.action.findData(args.pop(0)[2:]))
        self.form.addRow('Дія', self.action)
        self.size = QSpinBox()
        self.size.setRange(1, 1000000)
        self.size.setValue(500)
        self.form.addRow('Ліміт, КіБ', self.size)
        self.language = QComboBox()
        self.language.setEditable(True)
        self.language.addItems(['ukr+eng', 'ukr', 'eng', 'rus'])
        self.form.addRow('Мови Tesseract', self.language)
        runtime = str(RUNTIME) if RUNTIME.exists() else sys.executable
        self.runtime = QLineEdit(self.settings.value('runtime', runtime))
        self.model = QLineEdit(self.settings.value('model', str(MODEL) if MODEL.exists() else ''))
        self.form.addRow('Python (OpenCV / Spandrel)', self.runtime)
        self.form.addRow('Довірена модель (.pth / .safetensors)', self.model)
        self.note = QLabel()
        self.note.setWordWrap(True)
        layout.addWidget(self.note)
        self.log = QPlainTextEdit()
        self.log.setReadOnly(True)
        layout.addWidget(self.log)
        self.start = QPushButton('Виконати')
        self.start.clicked.connect(self.execute)
        layout.addWidget(self.start)
        self.action.currentIndexChanged.connect(self.update_options)
        self.update_options()
        self.set_files(args)

    def update_options(self):
        key = self.action.currentData()
        self.form.setRowVisible(self.size, key == 'compress')
        self.form.setRowVisible(self.language, key == 'ocr')
        self.form.setRowVisible(self.runtime, key in ('upscale', 'cut'))
        self.form.setRowVisible(self.model, key == 'upscale')
        extra = {'compress': 'За потреби зменшиться роздільність.',
                 'cut': 'Найкраще працює, коли об’єкт не торкається країв.'}.get(key, '')
        self.note.setText('Копії без метаданих буде збережено поруч з оригіналами. ' + extra)

    def choose(self):
        files, _ = QFileDialog.getOpenFileNames(self, 'Зображення', '', 'Зображення (*.png *.jpg *.jpeg *.avif *.webp *.bmp *.tif *.tiff);;Усі файли (*)')
        if files:
            self.set_files(files)

    def set_files(self, files):
        self.files = files
        self.log.setPlainText('\n'.join(files))
        self.start.setEnabled(bool(files))

    def execute(self):
        if self.batch and self.batch.isRunning():
            self.batch.requestInterruption()
            self.start.setEnabled(False)
            return
        for key, field in [('runtime', self.runtime), ('model', self.model)]:
            self.settings.setValue(key, field.text())
        options = (self.action.currentData(), self.size.value(), self.language.currentText(),
                   self.runtime.text(), self.model.text())
        self.batch = Batch(self.files, options)
        self.batch.message.connect(self.log.appendPlainText)
        self.batch.finished.connect(self.finished)
        self.pick.setEnabled(False)
        self.action.setEnabled(False)
        self.start.setText('Зупинити після поточного файлу')
        self.batch.start()

    def finished(self):
        self.pick.setEnabled(True)
        self.action.setEnabled(True)
        self.start.setEnabled(True)
        self.start.setText('Виконати')

    def closeEvent(self, event):
        if self.batch and self.batch.isRunning():
            self.batch.requestInterruption()
            self.start.setText('Завершення поточного файлу…')
            event.ignore()
            self.batch.finished.connect(self.close)
        else:
            super().closeEvent(event)


if __name__ == '__main__':
    app = QApplication(sys.argv[:1])
    window = Window(sys.argv[1:])
    window.show()
    sys.exit(app.exec())
