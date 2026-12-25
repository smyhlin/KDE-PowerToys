// KWin scripting exposes cursor motion, not the Wayland drag source.
// Track a sliding inter-turn window (3 reversals, >=48px each, bounded vertical
// drift per gesture) so natural shakes while dragging files or text always fire,
// while the invisible DragProbe immediately rejects empty cursors on wl_pointer.enter.
let lastMove = 0, cooldown = 0, originX = 0, originY = 0, direction = 0, turns = 0;
workspace.cursorPosChanged.connect(function () {
    const now = Date.now();
    if (now < cooldown) return;
    const p = workspace.cursorPos;
    if (now - lastMove > 360 || (turns > 0 && Math.abs(p.y - originY) > 130)) {
        originX = p.x;
        originY = p.y;
        direction = turns = 0;
        lastMove = now;
        return;
    }
    const dx = p.x - originX;
    if (direction * dx > 0) {
        originX = p.x;
        lastMove = now;
        return;
    }
    if (Math.abs(dx) < 48) return;
    if (direction) {
        ++turns;
    } else {
        originY = p.y;
    }
    direction = Math.sign(dx);
    originX = p.x;
    lastMove = now;
    if (turns >= 3) {
        cooldown = now + 1600;
        direction = turns = 0;
        callDBus('local.kdePowerToys.Shelf', '/Shelf', 'local.kdePowerToys.Shelf',
                 'shake', String(Math.round(p.x)), String(Math.round(p.y)));
    }
});
