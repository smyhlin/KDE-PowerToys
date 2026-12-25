#!/usr/bin/python
import argparse
import json
import os
import shutil
import sys
import tempfile
import time
from pathlib import Path
from uuid import uuid4

from PyQt6.QtCore import QObject, QEventLoop, QTimer, QStandardPaths, pyqtSlot
from PyQt6.QtDBus import QDBusConnection, QDBusMessage
from PyQt6.QtWidgets import (QApplication, QHBoxLayout, QInputDialog, QLabel,
                             QListWidget, QMessageBox, QPushButton, QVBoxLayout, QWidget)
from subprocess import Popen

# Only fixed argument vectors can be launched. Never replay session command lines.
COMMANDS = {
    'waterfox': ['waterfox', '--new-window', 'about:blank'],
    'chrome': ['google-chrome-stable', '--new-window', 'about:blank'],
    'firefox': ['firefox', '--new-window', 'about:blank'],
    'telegram': ['telegram-desktop'], 'antigravity': ['antigravity'],
    'tern': ['tern'], 'dolphin': ['dolphin', '--new-window'],
    'konsole': ['konsole', '--separate'],
    **{tool: ['konsole', '--separate', '-p', 'LocalTabTitleFormat=' + tool, '-e', tool]
       for tool in ('btop', 'nvtop')},
}
ALIASES = {'waterfox-default': 'waterfox', 'waterfox-g': 'waterfox',
           'google-chrome': 'chrome', 'google-chrome-stable': 'chrome',
           'org.telegram.desktop': 'telegram', 'telegram-desktop': 'telegram',
           'org.kde.dolphin': 'dolphin', 'org.kde.konsole': 'konsole',
           'so.stencil.tern': 'tern'}


def slot(app, x, y, width, height):
    return {'app': app, 'rect': [x, y, width, height]}


PRESETS = [
    ('Щодня · Waterfox і Telegram', [slot('waterfox', 0, 0, .7, 1), slot('telegram', .7, 0, .3, 1)]),
    ('Переклад · 4 вікна Waterfox', [slot('waterfox', x, y, .5, .5) for y in (0, .5) for x in (0, .5)]),
    ('Розробка · Antigravity, Tern і Dolphin', [slot('antigravity', 0, 0, .6, 1),
        slot('tern', .6, 0, .4, .55), slot('dolphin', .6, .55, .4, .45)]),
    ('Моніторинг · термінал, btop і nvtop', [slot('konsole', 0, 0, .5, 1),
        slot('btop', .5, 0, .5, .5), slot('nvtop', .5, .5, .5, .5)]),
]

# All coordinates are relative to the usable area of the window's own output.
SCRIPT = r'''
(function () {
    function reply(data) {
        callDBus(service, '/Layouts', 'local.PowerToys.Layouts', 'done', JSON.stringify(data));
    }
    try {
        const result = [];
        for (const w of workspace.windowList()) {
            if (!w.normalWindow || w.pid === ownPid) continue;
            const id = String(w.internalId);
            if (placements !== null) {
                const p = placements[id];
                if (!p) continue;
                const out = workspace.screens.find(s => s.name === p.output) || workspace.activeScreen;
                const a = workspace.clientArea(KWin.MaximizeArea, out, workspace.currentDesktop);
                const r = p.rect;
                const width = Math.min(a.width, Math.max(1, Math.round(r[2] * a.width)));
                const height = Math.min(a.height, Math.max(1, Math.round(r[3] * a.height)));
                const x = a.x + Math.max(0, Math.min(a.width - width, Math.round(r[0] * a.width)));
                const y = a.y + Math.max(0, Math.min(a.height - height, Math.round(r[1] * a.height)));
                if (w.desktops.length) w.desktops = [workspace.currentDesktop];
                w.minimized = false;
                w.fullScreen = false;
                if (w.tile) w.tile = null;
                w.setMaximize(false, false);
                w.frameGeometry = {x, y, width, height};
                if (p.max) w.setMaximize(!!(p.max & 1), !!(p.max & 2));
                if (p.full) w.fullScreen = true;
                workspace.activeWindow = w;
                result.push(id);
            } else {
                const a = workspace.clientArea(KWin.MaximizeArea, w);
                const g = w.frameGeometry;
                if (!a.width || !a.height || !g.width || !g.height) continue;
                result.push({id, pid: Number(w.pid), cls: String(w.resourceClass), desktop: String(w.desktopFileName),
                    monitor: /\bnvtop\b/i.test(w.caption) ? 'nvtop' : /\bbtop\b/i.test(w.caption) ? 'btop' : '',
                    output: w.output.name, max: Number(w.maximizeMode), full: w.fullScreen,
                    visible: !w.minimized && (!w.desktops.length || w.desktops.indexOf(workspace.currentDesktop) >= 0),
                    rect: [(g.x-a.x)/a.width, (g.y-a.y)/a.height, g.width/a.width, g.height/a.height]});
            }
        }
        reply(result);
    } catch (e) { reply(String(e)); }
})();
'''


class KWin(QObject):
    def __init__(self):
        super().__init__()
        self.bus = QDBusConnection.sessionBus()
        if not self.bus.registerObject('/Layouts', 'local.PowerToys.Layouts', self,
                                       QDBusConnection.RegisterOption.ExportAllSlots):
            raise RuntimeError('Немає зв’язку з D-Bus сеансу Plasma')

    @pyqtSlot(str)
    def done(self, data):
        if self.loop is not None:
            self.data = data
            self.loop.quit()

    def call(self, method, *args, path='/Scripting', interface='org.kde.kwin.Scripting'):
        msg = QDBusMessage.createMethodCall('org.kde.KWin', path, interface, method)
        msg.setArguments(list(args))
        reply = self.bus.call(msg, timeout=4000)
        if reply.type() == QDBusMessage.MessageType.ErrorMessage:
            raise RuntimeError(reply.errorMessage())
        return reply.arguments()

    def run(self, placements=None):
        name = 'pt-layouts-' + uuid4().hex
        with tempfile.TemporaryDirectory(prefix='pt-layouts-') as tmp:
            path = Path(tmp) / 'layout.js'
            path.write_text(f'const service={json.dumps(self.bus.baseService())}, ownPid={os.getpid()}, '
                            f'placements={json.dumps(placements, allow_nan=False)};\n' + SCRIPT)
            script, = self.call('loadScript', str(path), name)
            if script < 0:
                raise RuntimeError('KWin не завантажив сценарій')
            self.loop = QEventLoop()
            self.data = None
            try:
                self.call('start')
                if self.data is None:
                    QTimer.singleShot(4000, self.loop.quit)
                    self.loop.exec()
                if not self.data:
                    raise RuntimeError('KWin не відповів на запит про вікна')
                result = json.loads(self.data)
                if not isinstance(result, list):
                    raise RuntimeError(str(result))
                return result
            finally:
                self.loop = None
                self.call('unloadScript', name)

    def windows(self):
        windows = self.run()
        for w in windows:
            names = [w.pop(k).lower().removesuffix('.desktop') if w[k].lower().endswith('.desktop.desktop')
                     else w.pop(k).lower() for k in ('cls', 'desktop')]
            apps = [ALIASES.get(n, n) for n in names]
            app = next((a for a in apps if a in COMMANDS), apps[0] or apps[1])
            monitor = w.pop('monitor')
            w['app'] = monitor if app == 'konsole' and monitor else app
        return sorted(windows, key=lambda w: not w['visible'])

    def restore(self, layout):
        deadline = time.monotonic() + 18
        started = {}
        errors = set()
        while True:
            available = self.windows()
            placements = {}
            missing = []
            waiting = False
            for i, target in enumerate(layout):
                app = target['app']
                match = None
                if i in started:
                    match = next((w for w in available if w.get('pid') == started[i]), None)
                if not match:
                    match = next((w for w in available if w['id'] == target.get('id') and w['app'] == app), None)
                if not match:
                    match = next((w for w in available if w['app'] == app), None)
                if match:
                    available.remove(match)
                    placements[match['id']] = target
                    continue
                missing.append(app)
                if app not in COMMANDS or app in errors:
                    continue
                if i not in started:
                    try:
                        if app in ('btop', 'nvtop') and not shutil.which(app):
                            raise FileNotFoundError(app)
                        proc = Popen(COMMANDS[app], start_new_session=True)
                        started[i] = proc.pid
                    except OSError:
                        errors.add(app)
                        continue
                waiting = True
            if not waiting or time.monotonic() >= deadline:
                if placements:
                    applied = self.run(placements)
                    if started:
                        loop = QEventLoop()
                        QTimer.singleShot(350, loop.quit)
                        loop.exec()
                        applied = self.run(placements)
                    missing.extend(p['app'] for key, p in placements.items() if key not in applied)
                if missing:
                    raise RuntimeError('Не вдалося розмістити: ' + ', '.join(missing))
                return
            loop = QEventLoop()
            QTimer.singleShot(450, loop.quit)
            loop.exec()


def main():
    parser = argparse.ArgumentParser(description='Розташування вікон KWin')
    parser.add_argument('--preset', type=int, choices=range(1, 5))
    args = parser.parse_args()
    app = QApplication(sys.argv[:1])
    try:
        kwin = KWin()
        if args.preset:
            kwin.restore(PRESETS[args.preset - 1][1])
            return 0
        config = Path(QStandardPaths.writableLocation(QStandardPaths.StandardLocation.GenericConfigLocation)) / 'kde-powertoys/layouts.json'
        saved = json.loads(config.read_text()) if config.exists() else {}
    except (RuntimeError, ValueError, OSError) as error:
        if args.preset:
            print(error, file=sys.stderr)
        else:
            QMessageBox.warning(None, 'Розташування вікон', str(error))
        return 1

    window = QWidget()
    window.setWindowTitle('Розташування вікон')
    box = QVBoxLayout(window)
    label = QLabel('Зберігаються видимі вікна поточної стільниці. Під час відновлення відомі програми відкриються автоматично, інші слід запустити вручну.')
    label.setWordWrap(True)
    box.addWidget(label)
    items = QListWidget()
    box.addWidget(items)
    buttons = QHBoxLayout()
    box.addLayout(buttons)
    save, restore, delete = [QPushButton(t) for t in ('Зберегти як…', 'Відновити', 'Видалити')]
    for button in (save, restore, delete):
        buttons.addWidget(button)

    def refresh(row):
        items.clear()
        items.addItems([f'{i}. {name}' for i, (name, _) in enumerate(PRESETS, 1)])
        items.addItems(list(saved))
        items.setCurrentRow(row)

    def action(button):
        row = items.currentRow()
        window.setEnabled(False)
        try:
            if button is restore:
                kwin.restore(PRESETS[row][1] if row < len(PRESETS) else saved[items.currentItem().text()])
                return
            updated = saved.copy()
            if button is save:
                name, ok = QInputDialog.getText(None, 'Зберегти розташування', 'Назва:')
                name = name.strip()
                if not ok or not name:
                    return
                if name in saved and QMessageBox.question(None, 'Зберегти', 'Замінити наявне розташування?') != QMessageBox.StandardButton.Yes:
                    return
                updated[name] = [
                    {k: v for k, v in w.items() if k not in ('visible', 'pid')}
                    for w in kwin.windows() if w.get('visible') and w.get('app')
                ]
                if not updated[name]:
                    raise RuntimeError('Немає видимих вікон для збереження')
                row = len(PRESETS) + list(updated).index(name)
            else:
                if QMessageBox.question(None, 'Видалити', 'Видалити розташування?') != QMessageBox.StandardButton.Yes:
                    return
                del updated[items.currentItem().text()]
                row = 0
            config.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=config.parent) as tmp:
                path = Path(tmp) / 'layouts.json'
                path.write_text(json.dumps(updated, ensure_ascii=False))
                path.chmod(0o600)
                path.replace(config)
            saved.clear()
            saved.update(updated)
            refresh(row)
        except (RuntimeError, ValueError, OSError, KeyError, TypeError) as error:
            QMessageBox.warning(None, 'Розташування вікон', str(error))
        finally:
            window.setEnabled(True)

    items.currentRowChanged.connect(lambda row: delete.setEnabled(row >= len(PRESETS)))
    for button in (save, restore, delete):
        button.clicked.connect(lambda checked, b=button: action(b))
    items.itemDoubleClicked.connect(lambda _: action(restore))
    refresh(0)
    window.resize(480, 350)
    window.show()
    return app.exec()


if __name__ == '__main__':
    sys.exit(main())
