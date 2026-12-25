---
name: Bug report
about: Report a bug in KDE PowerToys
labels: bug
---

## Description
A clear description of what went wrong.

## Steps to Reproduce
1.
2.
3.

## Expected Behavior
What you expected to happen.

## Environment
- Distro:
- KDE Plasma version (`plasmashell --version`):
- Session (`echo $XDG_SESSION_TYPE`):
- Qt version (`qmake6 --version`):
- Affected module (`kde-powertoys`, `pt-shelf`, `pt-layouts`, `pt-patches`, etc.):

## Logs / Screenshots
```
journalctl --user -u powertoys-panel.service -n 30 --no-pager
```
