# Contributing to KDE PowerToys

Contributions, bug reports, new modules, and Plasma 6 patches are welcome!

## Module Contract

Every module lives in its own subdirectory `<id>/` with a `CMakeLists.txt` loaded via `add_subdirectory(<id>)` from the root `CMakeLists.txt`:

1. **Executable:** install an executable named `pt-<id>` to `DESTINATION bin` (either a C++20 Qt6 target or an executable Python script with shebang via `install(PROGRAMS ... DESTINATION bin RENAME pt-<id>)`).
2. **User-scoped only:** install helpers relative to `CMAKE_INSTALL_PREFIX` (`~/.local`). Never modify system files or require `sudo`.
3. **Theme & Localization:**
   - C++ tools should `#include "../theme_i18n.h"`, call `pt::applyTheme(app)`, and provide both Ukrainian and English strings via `pt::tr(uk, en)`.
   - Python tools should read `ui/theme` and `ui/lang` from `QSettings('KDEPowerToys', 'kde-powertoys')`.
4. **Dolphin ServiceMenus:** install to `share/kio/servicemenus/pt-<id>.desktop` with executable permissions.
5. **Privacy & Safety:** never send user files or telemetry over the network without explicit user action, guard archive/file operations against symlink & path traversal attacks, and never overwrite user originals.

## Testing Locally

```bash
cmake --preset desktop
cmake --build --preset desktop
```

Before opening a PR, verify:
- All C++ targets build cleanly with zero errors.
- All Python scripts pass `python3 -m py_compile`.
- `.desktop` files pass `desktop-file-validate`.
- Shell scripts pass `bash -n`.
- Both Light and Dark themes and both English (`en`) and Ukrainian (`uk`) languages render without clipping.
