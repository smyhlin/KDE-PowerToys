// KWin scripting exposes cursor motion, not the Wayland drag source. The shelf
// confirms a drag via dragEnterEvent before displaying any controls.
let start = 0, cooldown = 0, origin = 0, direction = 0, turns = 0;
workspace.cursorPosChanged.connect(function () {
    const now = Date.now();
    if (now < cooldown) return;
    const p = workspace.cursorPos;
    if (now - start > 760) {
        start = now;
        origin = p.x;
        direction = turns = 0;
        return;
    }
    const dx = p.x - origin;
    if (direction * dx > 0) {
        origin = p.x;
        return;
    }
    if (Math.abs(dx) < 45) return;
    if (direction) ++turns;
    direction = Math.sign(dx);
    origin = p.x;
    if (turns >= 3) {
        cooldown = now + 1800;
        callDBus('local.kdePowerToys.Shelf', '/Shelf', 'local.kdePowerToys.Shelf',
                 'shake', String(p.x), String(p.y));
    }
});
