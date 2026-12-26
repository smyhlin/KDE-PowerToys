# Contributing to KDE PowerToys

Contributions, bug reports, new modules, and Plasma 6 patches are welcome!

## Module Contract

Every module lives in its own subdirectory `<id>/` with a `CMakeLists.txt` loaded via `add_subdirectory(<id>)` from the root `CMakeLists.txt`:

1. **Executable:** build `pt-<id>` with C++20, Qt 6 and KDE Frameworks 6. Install to `DESTINATION bin` relative to `CMAKE_INSTALL_PREFIX`. Support staged installs; do not assume `~/.local` or require root at runtime.
2. **Theme and language:** include `../theme_i18n.h`, call `pt::applyTheme(app)` and use `pt::tr(uk, en)` for user-visible strings, including errors and accessible names. Respect the user's font and palette.
3. **Dolphin:** install executable service menus under `share/kio/servicemenus/pt-<id>.desktop`. Keep optional launcher hooks separate from ordinary Dolphin sessions.
4. **Safety:** require explicit action before sharing data, changing desktop settings or replacing files. Preserve originals on failure and report partial results. Guard archive paths against traversal and links. Keep slow operations off the GUI thread and support cancellation.

## Testing locally

Use the non-deploying preset for development:

```bash
cmake --preset dev
cmake --build --preset dev
```

The `desktop` preset and `./install.sh` deploy to the current user's live session. Do not use them for routine build checks. Neither local installer should apply tweaks without `--apply-recommended`.

To exercise a staged source installation, set `build` to the absolute build directory printed by CMake, then run:

```bash
sandbox=$(mktemp -d) || exit 1
bash deploy.sh --stage-only "$sandbox" "${build:?set build to the configured build directory}"
bash deploy.sh --stage-only "$sandbox" "$build"  # upgrade
bash deploy.sh --stage-only "$sandbox" --uninstall
```

For an extracted release bundle, use `./install-prebuilt.sh --stage-only "$sandbox"` and append `--uninstall` for removal. For native package integration, use `kde-powertoys-user --stage-only "$sandbox" --upgrade` and then `kde-powertoys-user --stage-only "$sandbox" --cleanup`. Use a fresh temporary directory for each method, never your real home. Check that unrelated and edited files survive and that no session services or patches are activated.

Before opening a PR:

- Build the affected targets and exercise the changed behavior, including failure and cancellation paths.
- Check changed desktop entries with `desktop-file-validate` and shell scripts with `bash -n`.
- Check keyboard navigation, visible focus, large fonts, light and dark themes, and Ukrainian and English text at narrow window widths.
- For integration changes, check user and system prefixes, disabled menus and service executable paths. Use an isolated Plasma account for live tests.
