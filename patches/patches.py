#!/usr/bin/env python3
import argparse
import json
import os
import shutil
import stat
import subprocess
import sys
from pathlib import Path

from PyQt6.QtCore import QSettings, Qt
from PyQt6.QtGui import QIcon
from PyQt6.QtWidgets import (
    QApplication, QCheckBox, QFrame, QHBoxLayout, QLabel, QMessageBox,
    QPushButton, QScrollArea, QVBoxLayout, QWidget,
)

PREFIX = Path.home() / '.local'
ARK_LIB = PREFIX / 'lib/pt-patches/libpt-ark-dnd.so'
ARK_BIN = PREFIX / 'bin/ark'
ARK_DESKTOP = PREFIX / 'share/applications/org.kde.ark.desktop'
SYS_ARK_DESKTOP = Path('/usr/share/applications/org.kde.ark.desktop')
MARKER = '# Managed by KDE PowerToys (ark_dnd)'

PATCHES = [
    {
        'id': 'ark_dnd',
        'name': 'Ark: універсальний Drag & Drop (KDE #408233)',
        'badge': 'Патч Ark',
        'icon': 'ark',
        'recommended': True,
        'summary': 'Дозволяє перетягувати файли з архівів Ark напряму в браузери, Telegram, Kate та будь-які інші програми.',
        'detail': 'Версійно-незалежний Qt6-хук (libpt-ark-dnd.so): використовує власний D-Bus API Ark і не ламається після оновлень пакета ark.',
    },
    {
        'id': 'klipper_images',
        'name': 'Klipper: збереження зображень і 100 записів історії',
        'badge': 'Klipper',
        'icon': 'klipper',
        'recommended': True,
        'summary': 'Вмикає збереження скопійованих зображень в історії буфера Plasma та розширює ліміт із 20 до 100 записів.',
        'detail': 'Також забороняє очищення буфера після закриття програми-джерела (klipperrc: SaveImages=true, MaxClipItems=100, NoEmptyClipboard=true).',
    },
    {
        'id': 'spectacle_instant',
        'name': 'Spectacle: миттєве копіювання і тихе автозбереження',
        'badge': 'Spectacle',
        'icon': 'spectacle',
        'recommended': True,
        'summary': 'Після створення скриншота зображення автоматично копіюється в буфер обміну та зберігається без зайвих діалогів.',
        'detail': 'Налаштовує spectaclerc: clipboardGroup=PostScreenshotCopyImage, autoSaveImage=true, quitAfterSaveCopyExport=true.',
    },
    {
        'id': 'dolphin_power',
        'name': 'Dolphin: вкладки для зовнішніх тек і повний шлях',
        'badge': 'Dolphin',
        'icon': 'system-file-manager',
        'recommended': True,
        'summary': 'Зовнішні запити на відкриття теки відкриваються в новій вкладці, вкладки запам’ятовуються, а в заголовку й рядку видно повний шлях.',
        'detail': 'Налаштовує dolphinrc: OpenExternallyCalledFolderInNewTab=true, RememberOpenedTabs=true, ShowFullPath=true, ShowFullPathInTitlebar=true.',
    },
    {
        'id': 'kwin_focus',
        'name': 'KWin: захист від «крадіжки фокусу»',
        'badge': 'KWin',
        'icon': 'preferences-system-windows',
        'recommended': True,
        'summary': 'Підвищує захист від перехоплення фокусу, щоб фонові вікна не заважали, коли ви друкуєте.',
        'detail': 'Записує FocusStealingPreventionLevel=2 у kwinrc і миттєво перезавантажує конфігурацію KWin.',
    },
    {
        'id': 'kwin_center',
        'name': 'KWin: нові вікна по центру екрана',
        'badge': 'KWin',
        'icon': 'window-new',
        'recommended': True,
        'summary': 'Відкриває нові вікна акуратно по центру активного монітора замість випадкового кута.',
        'detail': 'Записує Placement=Centered у kwinrc [Windows] і миттєво застосовує через KWin.reconfigure.',
    },
    {
        'id': 'kwin_snappy',
        'name': 'Plasma: швидші анімації інтерфейсу (×2)',
        'badge': 'Plasma',
        'icon': 'preferences-desktop-effects',
        'recommended': False,
        'summary': 'Прискорює анімації вікон, меню та Plasma вдвічі — інтерфейс відчувається чуйнішим без втрати плавності.',
        'detail': 'Записує AnimationDurationFactor=0.5 у kdeglobals [KDE] з --notify, надсилає KGlobalSettings.notifyChange і оновлює KWin.',
    },
    {
        'id': 'wayland_no_midpaste',
        'name': 'Wayland: вимкнути вставку середньою кнопкою миші',
        'badge': 'Wayland',
        'icon': 'input-mouse',
        'recommended': False,
        'summary': 'Прибирає випадкову вставку виділеного тексту при натисканні на коліщатко миші під час прокрутки.',
        'detail': 'Записує EnablePrimarySelection=false у kwinrc [Wayland] і оновлює KWin.',
    },
]

KCONFIG_SPECS = {
    'klipper_images': {
        'reload': 'klipper',
        'entries': [
            ('klipperrc', 'General', 'SaveImages', 'true', 'false'),
            ('klipperrc', 'General', 'KeepClipboardContents', 'true', 'true'),
            ('klipperrc', 'General', 'NoEmptyClipboard', 'true', 'true'),
            ('klipperrc', 'General', 'MaxClipItems', '100', '20'),
        ],
        'check': ('klipperrc', 'General', 'SaveImages', 'true'),
    },
    'spectacle_instant': {
        'reload': None,
        'entries': [
            ('spectaclerc', 'General', 'clipboardGroup', 'PostScreenshotCopyImage', 'PostScreenshotDoNothing'),
            ('spectaclerc', 'General', 'autoSaveImage', 'true', 'false'),
            ('spectaclerc', 'GuiConfig', 'quitAfterSaveCopyExport', 'true', 'false'),
        ],
        'check': ('spectaclerc', 'General', 'clipboardGroup', 'PostScreenshotCopyImage'),
    },
    'dolphin_power': {
        'reload': None,
        'entries': [
            ('dolphinrc', 'General', 'OpenExternallyCalledFolderInNewTab', 'true', 'false'),
            ('dolphinrc', 'General', 'RememberOpenedTabs', 'true', 'true'),
            ('dolphinrc', 'General', 'ShowFullPath', 'true', 'false'),
            ('dolphinrc', 'General', 'ShowFullPathInTitlebar', 'true', 'false'),
        ],
        'check': ('dolphinrc', 'General', 'OpenExternallyCalledFolderInNewTab', 'true'),
    },
    'kwin_focus': {
        'reload': 'kwin',
        'entries': [
            ('kwinrc', 'Windows', 'FocusStealingPreventionLevel', '2', '1'),
        ],
        'check': ('kwinrc', 'Windows', 'FocusStealingPreventionLevel', '2'),
    },
    'kwin_center': {
        'reload': 'kwin',
        'entries': [
            ('kwinrc', 'Windows', 'Placement', 'Centered', None),
        ],
        'check': ('kwinrc', 'Windows', 'Placement', 'Centered'),
    },
    'kwin_snappy': {
        'reload': 'plasma',
        'entries': [
            ('kdeglobals', 'KDE', 'AnimationDurationFactor', '0.5', None),
        ],
        'check': ('kdeglobals', 'KDE', 'AnimationDurationFactor', '0.5'),
    },
    'wayland_no_midpaste': {
        'reload': 'kwin',
        'entries': [
            ('kwinrc', 'Wayland', 'EnablePrimarySelection', 'false', 'true'),
        ],
        'check': ('kwinrc', 'Wayland', 'EnablePrimarySelection', 'false'),
    },
}


def kread(file_name, group, key, default=''):
    res = subprocess.run(
        ['kreadconfig6', '--file', file_name, '--group', group, '--key', key, '--default', default],
        capture_output=True, text=True, check=False,
    )
    return res.stdout.strip()


def kwrite(file_name, group, key, value):
    cmd = ['kwriteconfig6', '--notify', '--file', file_name, '--group', group, '--key', key]
    if value is None:
        cmd.append('--delete')
    else:
        if str(value).lower() in ('true', 'false'):
            cmd.extend(['--type', 'bool'])
        cmd.append(str(value))
    subprocess.run(cmd, check=True)


def reload_subsystem(kind):
    if kind in ('kwin', 'plasma'):
        subprocess.run(
            ['dbus-send', '--session', '--type=signal', '/KGlobalSettings',
             'org.kde.KGlobalSettings.notifyChange', 'int32:3', 'int32:0'],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
        )
        subprocess.run(['qdbus6', 'org.kde.KWin', '/KWin', 'org.kde.KWin.reconfigure'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    elif kind == 'klipper':
        subprocess.run(['qdbus6', 'org.kde.klipper', '/klipper', 'org.kde.klipper.klipper.reloadConfig'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)


def ark_dnd_status():
    settings = QSettings('KDEPowerToys', 'kde-powertoys')
    enabled = str(settings.value('patches/ark_dnd', True)).lower() != 'false'
    wrapper_ok = ARK_BIN.is_file() and os.access(ARK_BIN, os.X_OK) and 'libpt-ark-dnd.so' in ARK_BIN.read_text(errors='ignore')
    return bool(enabled and ARK_LIB.is_file() and wrapper_ok)


def apply_ark_dnd(enable):
    settings = QSettings('KDEPowerToys', 'kde-powertoys')
    settings.setValue('patches/ark_dnd', bool(enable))
    settings.sync()
    if enable:
        if not ARK_LIB.is_file():
            raise RuntimeError(f'Бібліотеку не знайдено: {ARK_LIB}')
        ARK_BIN.parent.mkdir(parents=True, exist_ok=True)
        script = (
            '#!/bin/sh\n'
            f'{MARKER}\n'
            'LIB="$HOME/.local/lib/pt-patches/libpt-ark-dnd.so"\n'
            'if [ -r "$LIB" ]; then\n'
            '    export LD_PRELOAD="$LIB${LD_PRELOAD:+:$LD_PRELOAD}"\n'
            'fi\n'
            'exec /usr/bin/ark "$@"\n'
        )
        ARK_BIN.write_text(script)
        ARK_BIN.chmod(ARK_BIN.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        if SYS_ARK_DESKTOP.is_file():
            ARK_DESKTOP.parent.mkdir(parents=True, exist_ok=True)
            lines = []
            for line in SYS_ARK_DESKTOP.read_text(errors='replace').splitlines():
                if line.startswith('Exec=ark'):
                    line = line.replace('Exec=ark', f'Exec={ARK_BIN}', 1)
                elif line.startswith('Exec=/usr/bin/ark'):
                    line = line.replace('Exec=/usr/bin/ark', f'Exec={ARK_BIN}', 1)
                lines.append(line)
            ARK_DESKTOP.write_text('\n'.join(lines) + '\n')
            subprocess.run(['kbuildsycoca6'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    else:
        # Leave wrapper cleanly delegating to /usr/bin/ark (or remove if managed by us)
        if ARK_BIN.is_file() and MARKER in ARK_BIN.read_text(errors='ignore'):
            ARK_BIN.unlink(missing_ok=True)
            if ARK_DESKTOP.is_file() and str(ARK_BIN) in ARK_DESKTOP.read_text(errors='ignore'):
                ARK_DESKTOP.unlink(missing_ok=True)
                subprocess.run(['kbuildsycoca6'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)


def is_applied(patch_id):
    if patch_id == 'ark_dnd':
        return ark_dnd_status()
    spec = KCONFIG_SPECS[patch_id]
    f, g, k, expected = spec['check']
    return kread(f, g, k).lower() == str(expected).lower()


def set_patch(patch_id, enable):
    if patch_id == 'ark_dnd':
        apply_ark_dnd(enable)
        return
    spec = KCONFIG_SPECS[patch_id]
    for f, g, k, on_val, off_val in spec['entries']:
        kwrite(f, g, k, on_val if enable else off_val)
    reload_subsystem(spec['reload'])


def all_statuses():
    result = []
    for p in PATCHES:
        item = dict(p)
        item['applied'] = is_applied(p['id'])
        result.append(item)
    return result


class PatchesWindow(QWidget):
    def __init__(self):
        super().__init__()
        self.setWindowTitle('Системні патчі та твіки Plasma 6 · KDE PowerToys')
        self.resize(740, 620)
        self.boxes = {}

        root = QVBoxLayout(self)
        root.setContentsMargins(18, 16, 18, 14)
        root.setSpacing(12)

        title = QLabel('Системні патчі та твіки Plasma 6')
        tf = title.font()
        tf.setPointSize(15)
        tf.setBold(true := True)
        title.setFont(tf)
        root.addWidget(title)

        sub = QLabel(
            'Усі зміни зберігаються лише у вашому профілі (~/.local та ~/.config), не змінюють системні файли '
            'і можуть бути безпечно вимкнені в будь-який момент.'
        )
        sub.setWordWrap(True)
        root.addWidget(sub)

        bar = QHBoxLayout()
        btn_rec = QPushButton(QIcon.fromTheme('favorites'), 'Застосувати рекомендовані')
        btn_rec.clicked.connect(self.apply_recommended)
        btn_reset = QPushButton(QIcon.fromTheme('edit-undo'), 'Скинути всі до стандартних')
        btn_reset.clicked.connect(self.reset_all)
        bar.addWidget(btn_rec)
        bar.addWidget(btn_reset)
        bar.addStretch()
        root.addLayout(bar)

        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        scroll.setFrameShape(QFrame.Shape.NoFrame)
        container = QWidget()
        cl = QVBoxLayout(container)
        cl.setSpacing(10)

        for p in PATCHES:
            card = QFrame()
            card.setFrameShape(QFrame.Shape.StyledPanel)
            hl = QHBoxLayout(card)
            hl.setContentsMargins(14, 12, 14, 12)
            hl.setSpacing(12)

            ic = QLabel()
            ic.setPixmap(QIcon.fromTheme(p['icon'], QIcon.fromTheme('configure')).pixmap(28, 28))
            hl.addWidget(ic, 0, Qt.AlignmentFlag.AlignTop)

            col = QVBoxLayout()
            col.setSpacing(4)
            box = QCheckBox(p['name'] + ('  ★ Рекомендовано' if p['recommended'] else ''))
            bf = box.font()
            bf.setBold(True)
            box.setFont(bf)
            box.setChecked(is_applied(p['id']))
            box.toggled.connect(lambda checked, pid=p['id']: self.toggle_patch(pid, checked))
            self.boxes[p['id']] = box
            col.addWidget(box)

            s = QLabel(p['summary'])
            s.setWordWrap(True)
            col.addWidget(s)
            d = QLabel(p['detail'])
            d.setWordWrap(True)
            d.setEnabled(False)
            col.addWidget(d)
            hl.addLayout(col, 1)
            cl.addWidget(card)

        cl.addStretch()
        scroll.setWidget(container)
        root.addWidget(scroll, 1)

        self.status = QLabel('Готово')
        self.status.setWordWrap(True)
        root.addWidget(self.status)

    def toggle_patch(self, pid, enabled):
        try:
            set_patch(pid, enabled)
            self.status.setText(f'Оновлено: {pid} → {"увімкнено" if enabled else "вимкнено"}.')
        except Exception as err:
            QMessageBox.warning(self, 'Патчі й твіки', str(err))
            self.refresh()

    def apply_recommended(self):
        try:
            for p in PATCHES:
                if p['recommended']:
                    set_patch(p['id'], True)
            self.refresh()
            self.status.setText('Рекомендовані системні патчі та твіки застосовано.')
        except Exception as err:
            QMessageBox.warning(self, 'Патчі й твіки', str(err))

    def reset_all(self):
        if QMessageBox.question(self, 'Скинути твіки', 'Повернути всі патчі й твіки до стандартних значень KDE?') != QMessageBox.StandardButton.Yes:
            return
        try:
            for p in PATCHES:
                set_patch(p['id'], False)
            self.refresh()
            self.status.setText('Усі твіки повернуто до стандартних значень.')
        except Exception as err:
            QMessageBox.warning(self, 'Патчі й твіки', str(err))

    def refresh(self):
        for pid, box in self.boxes.items():
            box.blockSignals(True)
            box.setChecked(is_applied(pid))
            box.blockSignals(False)


def main():
    parser = argparse.ArgumentParser(description='Системні патчі та твіки KDE PowerToys')
    parser.add_argument('--status', action='store_true', help='Вивести JSON-статус усіх патчів')
    parser.add_argument('--apply', metavar='ID', help='Увімкнути патч')
    parser.add_argument('--revert', metavar='ID', help='Вимкнути патч')
    parser.add_argument('--apply-recommended', action='store_true', help='Застосувати всі рекомендовані патчі')
    parser.add_argument('--reset-all', action='store_true', help='Скинути всі патчі до стандартних')
    args = parser.parse_args()

    valid_ids = {p['id'] for p in PATCHES}
    if args.status:
        print(json.dumps(all_statuses(), ensure_ascii=False))
        return 0
    if args.apply:
        if args.apply not in valid_ids:
            print(f'Unknown patch: {args.apply}', file=sys.stderr)
            return 2
        set_patch(args.apply, True)
        return 0
    if args.revert:
        if args.revert not in valid_ids:
            print(f'Unknown patch: {args.revert}', file=sys.stderr)
            return 2
        set_patch(args.revert, False)
        return 0
    if args.apply_recommended:
        for p in PATCHES:
            if p['recommended']:
                set_patch(p['id'], True)
        return 0
    if args.reset_all:
        for p in PATCHES:
            set_patch(p['id'], False)
        return 0

    app = QApplication(sys.argv[:1])
    w = PatchesWindow()
    w.show()
    return app.exec()


if __name__ == '__main__':
    sys.exit(main())
