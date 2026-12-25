// KWin scripting exposes cursor motion, not the Wayland drag source.
// We require a deliberate horizontal shake (4 reversals, >=55px each, bounded
// vertical drift) and the shelf's invisible DragProbe immediately rejects empty
// cursors via Wayland wl_pointer.enter before ever touching the real window.
let start = 0, cooldown = 0, originX = 0, originY = 0, direction = 0, turns = 0;
workspace.cursorPosChanged.connect(function () {
    const now = Date.now();
    if (now < cooldown) return;
    const p = workspace.cursorPos;
    if (now - start > 650 || Math.abs(p.y - originY) > 110) {
        start = now;
        originX = p.x;
        originY = p.y;
        direction = turns = 0;
        return;
    }
    const dx = p.x - originX;
    if (direction * dx > 0) {
        originX = p.x;
        return;
    }
    if (Math.abs(dx) < 55) return;
    if (direction) ++turns;
    direction = Math.sign(dx);
    originX = p.x;
    if (turns >= 4) {
        cooldown = now + 2000;
        direction = turns = 0;
        callDBus('local.kdePowerToys.Shelf', '/Shelf', 'local.kdePowerToys.Shelf',
                 'shake', String(Math.round(p.x)), String(Math.round(p.y)));
    }
});
