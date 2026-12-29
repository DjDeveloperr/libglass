# libglass for KDE Plasma

The optional KWin effect draws a glass backdrop behind registered libglass client regions. KWin draws the actual windows, shadows, decorations, panels, and menus. Installing the effect leaves it disabled by default. Enabling it keeps KWin's stock blur and existing desktop appearance settings.

## Recover a desktop

Run these commands as the affected desktop user. If the desktop is unusable, sign out and use a text console. Close System Settings first.

```bash
cd kde-plugin
./install.sh --revert      # restore settings saved by this version
./install.sh --uninstall   # revert, then remove system-wide libglass KDE files
```

**Installed the original 0.1 preset?** That version did not make backups. Restore a personal backup if available. Otherwise, before uninstalling, run the following from this checkout.

```bash
./libglass-kde-apply recover-legacy
./install.sh --uninstall
```

Recovery saves the current files in `libglass-kde/before-legacy-recovery.json` under the config directory. It disables the old effect, clears matching decoration, button, blur and theme overrides, and removes the old generated rule when identifiable. It cannot reconstruct lost settings. Check your preferred blur, theme, titlebar buttons and window rules afterward. Regular revert without a saved preset leaves settings alone.

Sign out and back in after applying, reverting or replacing plugins. The scripts never force a live compositor reload. On shared machines each user should revert their own preset before system-wide removal.

## Build and select components

Use matching **KWin 6.8** and **KDecoration3 6.8** development packages. The effect uses KWin's private C++ ABI. Rebuild it after KWin upgrades. Other dependencies include Qt 6, KDE Frameworks 6, extra-cmake-modules, libepoxy, CMake, Ninja, a C++20 compiler, Bash and Python 3. Run the installer as your desktop user. It uses sudo for system files under `/usr`.

```bash
./install.sh --interactive
./install.sh --build-only --with-decoration
./install.sh --with-effect                          # install only
./install.sh --apply                                # install and enable effect only
./install.sh --apply --with-decoration --with-theme --with-rules
./install.sh --no-effect --with-theme               # install only the theme and CLI
```

With no arguments on a terminal, the installer opens the picker. Noninteractive installation defaults to the effect and CLI. Each component accepts `--with-NAME` or `--no-NAME`. Omitted components are left as they are. Revert an active preset before changing its selection.

| Name | Change on apply |
| --- | --- |
| `effect` | Enables `libglass` for registered client regions only. |
| `decoration` | Selects `org.kde.libglass` in KWin's `org.kde.kdecoration2` group and puts the close, minimize and maximize buttons on the left. Affects server-decorated windows. |
| `theme` | Selects the dark `libglass-aurora` Plasma theme. Its panels and dialogs remain readable without shaders. |
| `rules` | Appends an initial borderless rule for normal windows whose class exactly matches an entry in [the rule template](config/libglass-kwinrulesrc). Inspect that list first. Do not copy the template over your rules file. |

## Manage installed components

```bash
libglass-kde-apply status
libglass-kde-apply apply --with-decoration --corner-radius 14 --titlebar-height 36
libglass-kde-apply revert
```

The CLI defaults to status. Apply saves the affected files and their original absence in a private `libglass-kde/active.json` under `$XDG_CONFIG_HOME` (default `~/.config`). Repeating apply preserves the original backup. Revert restores unchanged files byte for byte. If KDE or the user has edited a file since apply, revert restores only keys that still have the applied values and removes the generated rule from the current order. Keep the backup until revert completes. The CLI leaves `kdeglobals` untouched and refuses ambiguous rule lists and symlinked target files.

## Rendering scope and limitations

- The effect reads v1 `libglass` and legacy `orion-glass` shared memory. Supply client-local logical coordinates including any transparent HUD padding, plus the client width and height. A v1 slot cannot uniquely identify two matching windows of the same process. Ambiguous slots are skipped.
- Only visible managed normal windows and dialogs qualify. Panels, desktop surfaces, popups, lock screens, fullscreen windows and transformed animations use regular KWin rendering. Old global panel, rounding, blur takeover and class-match settings are ignored.
- Requires OpenGL 3.3 or OpenGL ES 3.0. Unsupported output transforms and transfer functions, captures larger than 4096 pixels on either axis, and failed GPU setup skip the custom pass. The effect never redirects the client into a scratch buffer.
- The shared-memory protocol has a single host per user. An incompatible segment or one already marked live is left alone. After a crashed session a stale live flag may require a fresh login session or reboot.

## Tests

```bash
cmake -S . -B build-test -G Ninja -DBUILD_TESTING=ON -DCMAKE_CXX_FLAGS="-Wall -Wextra"
cmake --build build-test
ctest --test-dir build-test --output-on-failure
```

The tests use temporary config directories and in-memory protocol data. For compositor tests isolate the session bus, runtime directory, home, config, and **/dev/shm**. A temporary home alone still shares the real desktop's client slots. Check an off-center padded HUD near the top and another near the bottom on a patterned background. Verify the compositor's actual scale before comparing their rims and content.
