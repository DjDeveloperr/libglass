#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
source_dir="$PWD"
build_dir="${LIBGLASS_BUILD_DIR:-$PWD/build}"
action=install
interactive=0
effect=1 decoration=0 theme=0 rules=0
(( $# )) || [[ ! -t 0 ]] || interactive=1

usage() {
  cat <<'HELP'
Usage: ./install.sh [--interactive | --build-only | --apply | --revert | --uninstall]
                    [--with-effect|--no-effect] [--with-decoration|--no-decoration]
                    [--with-theme|--no-theme] [--with-rules|--no-rules]
Noninteractive default builds and installs the effect and CLI only.
--apply also saves and changes selected user settings. --uninstall reverts
the current user's preset and removes all system-wide libglass KDE files.
HELP
}

for arg in "$@"; do
  case "$arg" in
    --interactive) interactive=1 ;;
    --build-only|--apply|--revert|--uninstall)
      [[ $action == install ]] || { usage >&2; exit 2; }
      action=${arg#--} ;;
    --with-effect) effect=1 ;;         --no-effect) effect=0 ;;
    --with-decoration) decoration=1 ;; --no-decoration) decoration=0 ;;
    --with-theme) theme=1 ;;           --no-theme) theme=0 ;;
    --with-rules) rules=1 ;;           --no-rules) rules=0 ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
  esac
done

choose_component() {
  local label=$1 var=$2 prompt='y/N' reply
  if (( ${!var} )); then prompt='Y/n'; fi
  while true; do
    printf '%s [%s] ' "$label" "$prompt"
    read -r reply || exit 1
    case "${reply,,}" in
      '') return ;;
      y|yes) printf -v "$var" 1; return ;;
      n|no) printf -v "$var" 0; return ;;
    esac
  done
}

if (( interactive )); then
  printf '%s\n' 'Libglass for KDE Plasma 6' \
    '1  Install and apply (live reload)' \
    '2  Install files only (do not change KDE settings)' \
    '3  Build only' \
    '4  Revert my settings' \
    '5  Revert and uninstall system-wide' \
    'q  Quit'
  printf 'Choose an action [1] '
  read -r reply
  case "$reply" in
    1|'') action=apply ;; 2) action=install ;; 3) action=build-only ;;
    4) action=revert ;; 5) action=uninstall ;; q|Q) exit 0 ;; *) exit 2 ;;
  esac
  if [[ $action != revert && $action != uninstall ]]; then
    choose_component 'KWin effect for registered libglass clients (Spotlight, Cupertino apps)' effect
    choose_component 'macOS traffic-light window decoration (KDecoration3)' decoration
    choose_component 'Aurora dark Plasma theme for panels and dialogs' theme
    choose_component 'Borderless rule for named CSD applications' rules
  fi
fi

if [[ $action == revert ]]; then exec ./libglass-kde-apply revert; fi
dest=${DESTDIR:-}
if [[ -n $dest && ( $dest != /* || $dest == / ) ]]; then
  echo 'Use an absolute, non-root staging directory for DESTDIR.' >&2
  exit 2
fi
admin=()
if [[ ! $dest && $EUID != 0 ]]; then admin=(sudo); fi
plugins=/usr/lib/qt6/plugins
for query in qtpaths6 qtpaths-qt6 /usr/lib/qt6/bin/qtpaths; do
  if command -v "$query" >/dev/null; then plugins=$("$query" --plugin-dir); break; fi
done
[[ $plugins == /usr/* ]] || { echo "Unexpected Qt plugin directory $plugins" >&2; exit 1; }

if [[ $action == uninstall ]]; then
  if [[ ! $dest ]]; then ./libglass-kde-apply revert; fi
  base="$dest/usr/share/plasma/desktoptheme/libglass-aurora"
  "${admin[@]}" rm -f -- "$dest$plugins/kwin/effects/plugins/libglass.so" \
    "$dest$plugins/org.kde.kdecoration3/org.kde.libglass.so" \
    "$base"/{colors,metadata.json,plasmarc,widgets/panel-background.svg,dialogs/background.svg} \
    "$dest/usr/share/libglass-kde/libglass-kwinrulesrc" "$dest/usr/bin/libglass-kde-apply"
  "${admin[@]}" rmdir -- "$base/widgets" "$base/dialogs" "$base" "$dest/usr/share/libglass-kde" 2>/dev/null || true
  echo 'Removed libglass KDE files. Sign out and back in.'
  exit 0
fi

if [[ $dest && $action == apply ]]; then
  echo 'Staged installations cannot apply settings.' >&2
  exit 2
fi
parts=(cli)
options=()
if (( effect )); then parts+=(effect); else options+=(--no-effect); fi
for part in decoration theme rules; do
  if (( ${!part} )); then parts+=("$part"); options+=("--with-$part"); fi
done
(( ${#parts[@]} > 1 )) || { echo 'No components selected.' >&2; exit 2; }

cmake -S "$source_dir" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr -DKDE_INSTALL_PLUGINDIR="$plugins" \
  -DLIBGLASS_EFFECT="$effect" -DLIBGLASS_DECORATION="$decoration"
cmake --build "$build_dir" --parallel
if [[ $action == build-only ]]; then exit 0; fi

# Never truncate a plugin mapped by a running KWin. Stage without privileges,
# then replace individual files with a same-directory rename.
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
for part in "${parts[@]}"; do
  DESTDIR="$stage" cmake --install "$build_dir" --component "$part"
done
while IFS= read -r -d '' file; do
  path="$dest${file#"$stage"}"
  dir=${path%/*}
  "${admin[@]}" mkdir -p -- "$dir"
  tmp=$("${admin[@]}" mktemp "$dir/.libglass.XXXXXXXX")
  mode=644
  if [[ $path == */bin/libglass-kde-apply ]]; then mode=755; fi
  "${admin[@]}" install -m "$mode" -- "$file" "$tmp"
  "${admin[@]}" mv -fT -- "$tmp" "$path"
done < <(find "$stage/usr" -type f -print0)
if [[ $action == apply ]]; then
  ./libglass-kde-apply apply "${options[@]}"
else
  echo "Installed ${parts[*]} (settings unchanged — run ./libglass-kde-apply apply ${options[*]} to activate)."
fi
