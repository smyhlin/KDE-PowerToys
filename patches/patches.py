#!/usr/bin/env python3
import argparse
import json
import os
import stat
import subprocess
import sys
from pathlib import Path

from PyQt6.QtCore import QLocale, QSettings, Qt
from PyQt6.QtGui import QColor, QIcon, QPalette
from PyQt6.QtWidgets import (
    QApplication, QCheckBox, QFrame, QHBoxLayout, QLabel, QMessageBox,
    QPushButton, QScrollArea, QVBoxLayout, QWidget,
)

PREFIX = Path.home() / '.local'
INSTALL_ROOT = Path(__file__).resolve().parent.parent
ARK_LIB = (INSTALL_ROOT / 'lib/pt-patches/libpt-ark-dnd.so'
           if (INSTALL_ROOT / 'lib/pt-patches/libpt-ark-dnd.so').is_file()
           else PREFIX / 'lib/pt-patches/libpt-ark-dnd.so')
ARK_BIN = PREFIX / 'bin/ark'
ARK_DESKTOP = PREFIX / 'share/applications/org.kde.ark.desktop'
SYS_ARK_DESKTOP = Path('/usr/share/applications/org.kde.ark.desktop')
MARKER = '# Managed by KDE PowerToys (ark_dnd)'

PATCHES = [
    {
        'id': 'ark_dnd',
        'icon': 'ark',
        'recommended': True,
        'badge': {'uk': 'Патч Ark', 'en': 'Ark Patch'},
        'name': {
            'uk': 'Ark: універсальний Drag & Drop (KDE #408233)',
            'en': 'Ark: Universal Drag & Drop (KDE #408233)',
        },
        'summary': {
            'uk': 'Дозволяє перетягувати файли з архівів Ark напряму в браузери, Telegram, Kate та будь-які інші програми.',
            'en': 'Drag files directly from Ark archives into browsers, Telegram, Kate, and any app accepting standard file drops.',
        },
        'detail': {
            'uk': 'Версійно-незалежний Qt6-хук (libpt-ark-dnd.so): використовує публічний D-Bus API Ark і не ламається після оновлень пакета ark.',
            'en': 'Version-independent Qt6 hook (libpt-ark-dnd.so): invokes Ark’s public D-Bus API and survives future ark updates.',
        },
    },
    {
        'id': 'klipper_images',
        'icon': 'klipper',
        'recommended': True,
        'badge': {'uk': 'Klipper', 'en': 'Klipper'},
        'name': {
            'uk': 'Klipper: збереження зображень і 100 записів історії',
            'en': 'Klipper: Save Images & 100-Item History',
        },
        'summary': {
            'uk': 'Вмикає збереження скопійованих зображень в історії буфера Plasma та розширює ліміт із 20 до 100 записів.',
            'en': 'Enables storing copied images in Plasma’s clipboard history and raises the history cap from 20 to 100 items.',
        },
        'detail': {
            'uk': 'Також забороняє очищення буфера після закриття програми-джерела (klipperrc: SaveImages=true, MaxClipItems=100, NoEmptyClipboard=true).',
            'en': 'Also prevents clearing the clipboard when source apps exit (klipperrc: SaveImages=true, MaxClipItems=100, NoEmptyClipboard=true).',
        },
    },
    {
        'id': 'spectacle_instant',
        'icon': 'spectacle',
        'recommended': True,
        'badge': {'uk': 'Spectacle', 'en': 'Spectacle'},
        'name': {
            'uk': 'Spectacle: миттєве копіювання і тихе автозбереження',
            'en': 'Spectacle: Instant Copy & Silent Auto-Save',
        },
        'summary': {
            'uk': 'Після створення скриншота зображення автоматично копіюється в буфер обміну та зберігається без зайвих діалогів.',
            'en': 'Automatically copies screenshots to clipboard and saves them silently without extra dialogs.',
        },
        'detail': {
            'uk': 'Налаштовує spectaclerc: clipboardGroup=PostScreenshotCopyImage, autoSaveImage=true, quitAfterSaveCopyExport=true.',
            'en': 'Configures spectaclerc: clipboardGroup=PostScreenshotCopyImage, autoSaveImage=true, quitAfterSaveCopyExport=true.',
        },
    },
    {
        'id': 'dolphin_power',
        'icon': 'system-file-manager',
        'recommended': True,
        'badge': {'uk': 'Dolphin', 'en': 'Dolphin'},
        'name': {
            'uk': 'Dolphin: вкладки для зовнішніх тек і повний шлях',
            'en': 'Dolphin: Open External Folders in Tabs & Full Path',
        },
        'summary': {
            'uk': 'Зовнішні запити на відкриття теки відкриваються в новій вкладці, вкладки запам’ятовуються, а в заголовку й рядку видно повний шлях.',
            'en': 'Opens externally requested folders in a new tab, remembers open tabs, and shows the full path in the bar and titlebar.',
        },
        'detail': {
            'uk': 'Налаштовує dolphinrc: OpenExternallyCalledFolderInNewTab=true, RememberOpenedTabs=true, ShowFullPath=true, ShowFullPathInTitlebar=true.',
            'en': 'Configures dolphinrc: OpenExternallyCalledFolderInNewTab=true, RememberOpenedTabs=true, ShowFullPath=true, ShowFullPathInTitlebar=true.',
        },
    },
    {
        'id': 'kwin_focus',
        'icon': 'preferences-system-windows',
        'recommended': True,
        'badge': {'uk': 'KWin', 'en': 'KWin'},
        'name': {
            'uk': 'KWin: захист від «крадіжки фокусу»',
            'en': 'KWin: Focus Stealing Prevention',
        },
        'summary': {
            'uk': 'Підвищує захист від перехоплення фокусу, щоб фонові вікна не заважали, коли ви друкуєте.',
            'en': 'Strengthens focus-stealing prevention so background apps and popups stop interrupting while you type.',
        },
        'detail': {
            'uk': 'Записує FocusStealingPreventionLevel=2 у kwinrc і миттєво перезавантажує конфігурацію KWin.',
            'en': 'Sets FocusStealingPreventionLevel=2 in kwinrc and reloads KWin immediately.',
        },
    },
    {
        'id': 'kwin_center',
        'icon': 'window-new',
        'recommended': True,
        'badge': {'uk': 'KWin', 'en': 'KWin'},
        'name': {
            'uk': 'KWin: нові вікна по центру екрана',
            'en': 'KWin: Center New Windows',
        },
        'summary': {
            'uk': 'Відкриває нові вікна акуратно по центру активного монітора замість випадкового кута.',
            'en': 'Places newly opened windows neatly centered on the active monitor instead of a random corner.',
        },
        'detail': {
            'uk': 'Записує Placement=Centered у kwinrc [Windows] і миттєво застосовує через KWin.reconfigure.',
            'en': 'Sets Placement=Centered in kwinrc [Windows] and applies live via KWin.reconfigure.',
        },
    },
    {
        'id': 'kwin_snappy',
        'icon': 'preferences-desktop-effects',
        'recommended': False,
        'badge': {'uk': 'Plasma', 'en': 'Plasma'},
        'name': {
            'uk': 'Plasma: швидші анімації інтерфейсу (×2)',
            'en': 'Plasma: Snappier Animations (2×)',
        },
        'summary': {
            'uk': 'Прискорює анімації вікон, меню та Plasma вдвічі — інтерфейс відчувається чуйнішим без втрати плавності.',
            'en': 'Makes window, menu, and Plasma animations twice as fast for a snappier feel while staying smooth.',
        },
        'detail': {
            'uk': 'Записує AnimationDurationFactor=0.5 у kdeglobals [KDE] з --notify, надсилає KGlobalSettings.notifyChange і оновлює KWin.',
            'en': 'Sets AnimationDurationFactor=0.5 in kdeglobals [KDE] with --notify, broadcasts KGlobalSettings.notifyChange, and reconfigures KWin.',
        },
    },
    {
        'id': 'wayland_no_midpaste',
        'icon': 'input-mouse',
        'recommended': False,
        'badge': {'uk': 'Wayland', 'en': 'Wayland'},
        'name': {
            'uk': 'Wayland: вимкнути вставку середньою кнопкою миші',
            'en': 'Wayland: Disable Middle-Click Paste',
        },
        'summary': {
            'uk': 'Прибирає випадкову вставку виділеного тексту при натисканні на коліщатко миші під час прокрутки.',
            'en': 'Prevents accidental primary-selection pasting when clicking the scroll wheel.',
        },
        'detail': {
            'uk': 'Записує EnablePrimarySelection=false у kwinrc [Wayland] і оновлює KWin.',
            'en': 'Sets EnablePrimarySelection=false in kwinrc [Wayland] and reloads KWin.',
        },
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


def resolve_lang(override=None):
    if override in ('uk', 'en'):
        return override
    settings = QSettings('KDEPowerToys', 'kde-powertoys')
    pref = str(settings.value('ui/lang', 'auto')).lower()
    if pref in ('uk', 'en'):
        return pref
    return 'uk' if QLocale.system().language() == QLocale.Language.Ukrainian else 'en'


def tr(lang, uk, en):
    return uk if lang == 'uk' else en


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
            raise RuntimeError(f'Missing library: {ARK_LIB}')
        ARK_BIN.parent.mkdir(parents=True, exist_ok=True)
        script = (
            '#!/bin/sh\n'
            f'{MARKER}\n'
            f'LIB="{ARK_LIB}"\n'
            'if [ ! -r "$LIB" ]; then LIB="$HOME/.local/lib/pt-patches/libpt-ark-dnd.so"; fi\n'
            'if [ ! -r "$LIB" ]; then LIB="/usr/lib/pt-patches/libpt-ark-dnd.so"; fi\n'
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


def all_statuses(lang):
    result = []
    for p in PATCHES:
        result.append({
            'id': p['id'],
            'icon': p['icon'],
            'recommended': p['recommended'],
            'badge': p['badge'][lang],
            'name': p['name'][lang],
            'summary': p['summary'][lang],
            'detail': p['detail'][lang],
            'applied': is_applied(p['id']),
        })
    return result


def apply_saved_theme(app):
    mode = str(QSettings('KDEPowerToys', 'kde-powertoys').value('ui/theme', 'auto')).lower()
    if mode not in ('dark', 'light'):
        return
    p = QPalette()
    accent = app.palette().color(QPalette.ColorRole.Highlight)
    if not accent.isValid():
        accent = QColor('#3daee9')
    accent_text = QColor('#232629') if accent.lightness() > 165 else QColor('#fcfcfc')
    if mode == 'dark':
        colors = {
            QPalette.ColorRole.Window: '#232629', QPalette.ColorRole.WindowText: '#eff0f1',
            QPalette.ColorRole.Base: '#1b1e20', QPalette.ColorRole.AlternateBase: '#2a2e32',
            QPalette.ColorRole.Text: '#eff0f1', QPalette.ColorRole.Button: '#31363b',
            QPalette.ColorRole.ButtonText: '#eff0f1', QPalette.ColorRole.Mid: '#4d545b',
        }
    else:
        colors = {
            QPalette.ColorRole.Window: '#eff0f1', QPalette.ColorRole.WindowText: '#232629',
            QPalette.ColorRole.Base: '#fcfcfc', QPalette.ColorRole.AlternateBase: '#f5f6f7',
            QPalette.ColorRole.Text: '#232629', QPalette.ColorRole.Button: '#eff0f1',
            QPalette.ColorRole.ButtonText: '#232629', QPalette.ColorRole.Mid: '#bdc3c7',
        }
    for role, hx in colors.items():
        p.setColor(role, QColor(hx))
    p.setColor(QPalette.ColorRole.Highlight, accent)
    p.setColor(QPalette.ColorRole.HighlightedText, accent_text)
    app.setPalette(p)


class PatchesWindow(QWidget):
    def __init__(self, lang):
        super().__init__()
        self.lang = lang
        self.setWindowTitle(tr(lang, 'Системні патчі та твіки Plasma 6 · KDE PowerToys',
                               'Plasma 6 System Patches & Tweaks · KDE PowerToys'))
        self.resize(740, 620)
        self.boxes = {}

        root = QVBoxLayout(self)
        root.setContentsMargins(18, 16, 18, 14)
        root.setSpacing(12)

        title = QLabel(tr(lang, 'Системні патчі та твіки Plasma 6', 'Plasma 6 System Patches & Tweaks'))
        tf = title.font()
        tf.setPointSize(15)
        tf.setBold(True)
        title.setFont(tf)
        root.addWidget(title)

        sub = QLabel(tr(
            lang,
            'Усі зміни зберігаються лише у вашому профілі (~/.local та ~/.config), не змінюють системні файли і можуть бути безпечно вимкнені в будь-який момент.',
            'All changes are user-scoped (~/.local and ~/.config), never modify system files, and can be safely reverted anytime.',
        ))
        sub.setWordWrap(True)
        root.addWidget(sub)

        bar = QHBoxLayout()
        btn_rec = QPushButton(QIcon.fromTheme('favorites'), tr(lang, 'Застосувати рекомендовані', 'Apply Recommended'))
        btn_rec.clicked.connect(self.apply_recommended)
        btn_reset = QPushButton(QIcon.fromTheme('edit-undo'), tr(lang, 'Скинути всі до стандартних', 'Reset All to Defaults'))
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

        rec_tag = tr(lang, '  ★ Рекомендовано', '  ★ Recommended')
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
            box = QCheckBox(p['name'][lang] + (rec_tag if p['recommended'] else ''))
            bf = box.font()
            bf.setBold(True)
            box.setFont(bf)
            box.setChecked(is_applied(p['id']))
            box.toggled.connect(lambda checked, pid=p['id']: self.toggle_patch(pid, checked))
            self.boxes[p['id']] = box
            col.addWidget(box)

            s = QLabel(p['summary'][lang])
            s.setWordWrap(True)
            col.addWidget(s)
            d = QLabel(p['detail'][lang])
            d.setWordWrap(True)
            d.setEnabled(False)
            col.addWidget(d)
            hl.addLayout(col, 1)
            cl.addWidget(card)

        cl.addStretch()
        scroll.setWidget(container)
        root.addWidget(scroll, 1)

        self.status = QLabel(tr(lang, 'Готово', 'Ready'))
        self.status.setWordWrap(True)
        root.addWidget(self.status)

    def toggle_patch(self, pid, enabled):
        try:
            set_patch(pid, enabled)
            state = tr(self.lang, 'увімкнено' if enabled else 'вимкнено', 'enabled' if enabled else 'disabled')
            self.status.setText(f'{pid} → {state}')
        except Exception as err:
            QMessageBox.warning(self, 'PowerToys', str(err))
            self.refresh()

    def apply_recommended(self):
        try:
            for p in PATCHES:
                if p['recommended']:
                    set_patch(p['id'], True)
            self.refresh()
            self.status.setText(tr(self.lang, 'Рекомендовані системні патчі та твіки застосовано.',
                                   'Recommended Plasma 6 patches and tweaks applied.'))
        except Exception as err:
            QMessageBox.warning(self, 'PowerToys', str(err))

    def reset_all(self):
        if QMessageBox.question(
            self,
            tr(self.lang, 'Скинути твіки', 'Reset Tweaks'),
            tr(self.lang, 'Повернути всі патчі й твіки до стандартних значень KDE?',
               'Revert all patches and tweaks back to KDE defaults?'),
        ) != QMessageBox.StandardButton.Yes:
            return
        try:
            for p in PATCHES:
                set_patch(p['id'], False)
            self.refresh()
            self.status.setText(tr(self.lang, 'Усі твіки повернуто до стандартних значень.',
                                   'All tweaks reverted to KDE defaults.'))
        except Exception as err:
            QMessageBox.warning(self, 'PowerToys', str(err))

    def refresh(self):
        for pid, box in self.boxes.items():
            box.blockSignals(True)
            box.setChecked(is_applied(pid))
            box.blockSignals(False)


def main():
    parser = argparse.ArgumentParser(description='KDE PowerToys Plasma 6 System Patches & Tweaks')
    parser.add_argument('--lang', choices=('uk', 'en', 'auto'), default=None)
    parser.add_argument('--status', action='store_true')
    parser.add_argument('--apply', metavar='ID')
    parser.add_argument('--revert', metavar='ID')
    parser.add_argument('--apply-recommended', action='store_true')
    parser.add_argument('--reset-all', action='store_true')
    args = parser.parse_args()

    lang = resolve_lang(None if args.lang == 'auto' else args.lang)
    valid_ids = {p['id'] for p in PATCHES}
    if args.status:
        print(json.dumps(all_statuses(lang), ensure_ascii=False))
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
    apply_saved_theme(app)
    w = PatchesWindow(lang)
    w.show()
    return app.exec()


if __name__ == '__main__':
    sys.exit(main())
