#!/usr/bin/env python3
import argparse
import json
import math
import os
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

from PySide6.QtCore import QThread, Signal
from PySide6.QtWidgets import (QApplication, QComboBox, QDoubleSpinBox, QFileDialog,
                               QFormLayout, QPlainTextEdit, QPushButton, QWidget)

ACTIONS = {
    'nvenc': 'Перекодувати через NVIDIA NVENC → MKV',
    'audio': 'Витягти всі аудіодоріжки без перекодування',
    'subs': 'Витягти всі доріжки субтитрів',
    'gif': 'Створити GIF · 12 кадрів/с',
    'small': 'Стиснути до 50 МБ · MP4, перша аудіодоріжка',
    'sheet': 'Створити аркуш кадрів · 4 × 4, JPEG',
}
LIMIT = 50_000_000


class Cancelled(Exception):
    pass


class VideoJob(QThread):
    message = Signal(str)

    def __init__(self, files, action, codec, start, length):
        super().__init__()
        self.files = files
        self.action = action
        self.codec = codec
        self.offset = start
        self.length = length

    def command(self, *args):
        with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              stdin=subprocess.DEVNULL, text=True, errors='replace') as proc:
            while True:
                if self.isInterruptionRequested():
                    proc.kill()
                    proc.communicate()
                    raise Cancelled
                try:
                    out, err = proc.communicate(timeout=0.25)
                    break
                except subprocess.TimeoutExpired:
                    continue
            if proc.returncode:
                raise RuntimeError(err.strip()[-1500:] or f'{args[0]}: код {proc.returncode}')
            return out

    def run(self):
        for source in self.files:
            self.message.emit(f'Обробка: {source}')
            try:
                with TemporaryDirectory(dir=source.parent, prefix='.pt-video-') as tmp:
                    self.convert(source, Path(tmp))
            except Cancelled:
                self.message.emit('Скасовано.')
                return
            except (OSError, RuntimeError, ValueError) as e:
                self.message.emit(f'Помилка: {e}')

    def convert(self, source, tmp):
        info = json.loads(self.command('ffprobe', '-v', 'error', '-protocol_whitelist', 'file',
            '-show_entries', 'format=duration:stream=index,codec_type,codec_name:stream_disposition=attached_pic',
            '-of', 'json', source))
        streams = info.get('streams', [])
        audio = [s for s in streams if s['codec_type'] == 'audio']
        subs = [s for s in streams if s['codec_type'] == 'subtitle']

        def encode(*options):
            self.command('ffmpeg', '-nostdin', '-v', 'error', '-y', '-protocol_whitelist',
                         'file', '-i', source, *options)

        def publish(path):
            if not path.stat().st_size:
                raise RuntimeError('Порожній результат. Перевірте діапазон часу.')
            # Atomic no-clobber even with concurrent Dolphin actions.
            for n in range(10000):
                suffix = f' ({n})' if n else ''
                target = source.with_name(f'{source.stem}-{path.stem}{suffix}{path.suffix}')
                try:
                    os.link(path, target)
                except FileExistsError:
                    continue
                self.message.emit(f'Збережено: {target}')
                return
            raise RuntimeError('Немає вільної назви файла.')

        if self.action in ('audio', 'subs'):
            tracks = audio if self.action == 'audio' else subs
            if not tracks:
                raise RuntimeError('Немає аудіодоріжок.' if self.action == 'audio' else 'Немає субтитрів.')
            for s in tracks:
                codec = s.get('codec_name')
                ext = 'mka' if self.action == 'audio' else {
                    'subrip': 'srt', 'ass': 'ass', 'webvtt': 'vtt', 'mov_text': 'srt',
                    'hdmv_pgs_subtitle': 'sup'}.get(codec, 'mks')
                path = tmp / f"{self.action}-{s['index']}.{ext}"
                encode('-map', f"0:{s['index']}", '-c', 'srt' if codec == 'mov_text' else 'copy', path)
                publish(path)
            return

        if not any(s['codec_type'] == 'video' and not s.get('disposition', {}).get('attached_pic') for s in streams):
            raise RuntimeError('Немає відеодоріжки.')
        video = ['-map', '0:V:0']
        even = 'pad=ceil(iw/2)*2:ceil(ih/2)*2,format=yuv420p'
        if self.action == 'nvenc':
            path = tmp / f'{self.codec}.mkv'
            encode(*video, '-map', '0:a?', '-vf', even, '-c:v', self.codec,
                   '-preset', 'p5', '-cq', '23', '-b:v', '0', '-c:a', 'copy', path)
        elif self.action == 'gif':
            path = tmp / 'clip.gif'
            encode(*video, '-vf', f'trim=start={self.offset}:duration={self.length},setpts=PTS-STARTPTS,'
                   "fps=12,scale='min(iw,640)':-1:flags=lanczos,split[a][b];"
                   '[a]palettegen[p];[b][p]paletteuse', '-loop', '0', path)
        else:
            duration = float(info.get('format', {}).get('duration', 0))
            if not math.isfinite(duration) or duration <= 0:
                raise RuntimeError('Не вдалося визначити тривалість.')
            if self.action == 'sheet':
                path = tmp / 'sheet.jpg'
                encode(*video, '-vf', f'fps=16/{duration}:start_time=0:round=up,scale=320:-2,'
                       'tile=4x4:padding=4:margin=4', '-frames:v', '1', '-q:v', '2', path)
            else:
                path = tmp / '50MB.mp4'
                rate = min(8000000, int(LIMIT * 8 * 0.95 / duration) - (96000 if audio else 0))
                sound = ['-map', '0:a:0', '-c:a', 'aac', '-ac', '2', '-b:a', '96k'] if audio else []
                for _ in range(3):
                    if rate < 32000:
                        raise RuntimeError('Відео задовге для ліміту 50 МБ із цими параметрами.')
                    args = [*video, '-vf', even, '-c:v', 'libx264', '-preset', 'fast',
                            '-b:v', str(rate), '-passlogfile', tmp / 'stats']
                    encode(*args, '-pass', '1', '-an', '-f', 'null', os.devnull)
                    encode(*args, '-pass', '2', *sound, '-movflags', '+faststart', path)
                    size = path.stat().st_size
                    if size <= LIMIT:
                        break
                    rate -= int((size - LIMIT * 0.97) * 8 / duration)
                else:
                    raise RuntimeError('Не вдалося вкластися в 50 МБ.')
        publish(path)


class Window(QWidget):
    def __init__(self, args):
        super().__init__()
        self.setWindowTitle('Відео · KDE PowerToys')
        self.resize(580, 360)
        self.job = None
        self.files = [Path(f).absolute() for f in args.files]
        form = QFormLayout(self)
        self.pick = QPushButton('Вибрати відео…')
        self.pick.clicked.connect(self.choose)
        form.addRow(self.pick)
        self.action = QComboBox()
        for key, title in ACTIONS.items():
            self.action.addItem(title, key)
        form.addRow('Дія', self.action)
        self.codec = QComboBox()
        self.codec.addItems(['h264_nvenc', 'hevc_nvenc', 'av1_nvenc'])
        form.addRow('Кодек', self.codec)
        self.start = QDoubleSpinBox()
        self.start.setRange(0, 86400)
        self.length = QDoubleSpinBox()
        self.length.setRange(0.1, 60)
        self.length.setValue(5)
        form.addRow('Початок, с', self.start)
        form.addRow('Тривалість, с', self.length)
        self.action.currentIndexChanged.connect(self.options)
        self.action.setCurrentIndex(self.action.findData(args.action))
        self.options()
        self.log = QPlainTextEdit()
        self.log.setReadOnly(True)
        form.addRow(self.log)
        self.go = QPushButton('Зберегти поруч з оригіналами')
        self.go.clicked.connect(self.execute)
        form.addRow(self.go)
        self.selection()

    def options(self):
        key = self.action.currentData()
        self.layout().setRowVisible(self.codec, key == 'nvenc')
        for field in (self.start, self.length):
            self.layout().setRowVisible(field, key == 'gif')

    def choose(self):
        files, _ = QFileDialog.getOpenFileNames(self, 'Виберіть відео')
        if files:
            self.files = list(map(Path, files))
            self.selection()

    def selection(self):
        self.log.setPlainText('\n'.join(map(str, self.files)))
        self.go.setEnabled(bool(self.files))

    def execute(self):
        if self.job:
            self.job.requestInterruption()
            self.go.setEnabled(False)
            return
        self.job = VideoJob(self.files, self.action.currentData(), self.codec.currentText(),
                            self.start.value(), self.length.value())
        self.job.message.connect(self.log.appendPlainText)
        self.job.finished.connect(self.finished)
        self.busy(True)
        self.job.start()

    def busy(self, running):
        for control in (self.pick, self.action, self.codec, self.start, self.length):
            control.setEnabled(not running)
        self.go.setText('Скасувати' if running else 'Зберегти поруч з оригіналами')
        self.go.setEnabled(True)

    def finished(self):
        self.job = None
        self.busy(False)

    def closeEvent(self, event):
        if self.job:
            self.job.requestInterruption()
            self.job.wait()
        event.accept()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--action', choices=ACTIONS, default='nvenc')
    parser.add_argument('files', nargs='*')
    app = QApplication(sys.argv)
    window = Window(parser.parse_args())
    window.show()
    sys.exit(app.exec())
