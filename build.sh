#!/usr/bin/env bash
# =============================================================================
#  BatCode - compilación en Linux
#
#  Uso:   ./build.sh [release|debug] [--clean] [--install-deps] [--no-claude]
#
#    --install-deps   instala con sudo las dependencias que falten
#                     (apt, dnf, pacman o zypper)
#    --clean          borra build/linux antes de compilar
#    --no-claude      no instala Claude Code (la CLI que usa el panel Chat)
#
#  Variables opcionales:
#    QT_DIR   carpeta de una instalación de Qt 6 (p. ej. ~/Qt/6.8.3/gcc_64)
# =============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$ROOT/build/linux"
CONFIG=Release
CLEAN=0
INSTALL_DEPS=0
NO_CLAUDE=0

for arg in "$@"; do
    case "${arg,,}" in
        release) CONFIG=Release ;;
        debug) CONFIG=Debug ;;
        --clean) CLEAN=1 ;;
        --install-deps) INSTALL_DEPS=1 ;;
        --no-claude) NO_CLAUDE=1 ;;
        -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
        *) echo "Argumento desconocido: $arg" >&2; exit 2 ;;
    esac
done

bold() { printf '\033[1m%s\033[0m\n' "$*"; }
err()  { printf '\033[31mERROR:\033[0m %s\n' "$*" >&2; }
warn() { printf '\033[33mAVISO:\033[0m %s\n' "$*" >&2; }
have() { command -v "$1" >/dev/null 2>&1; }

bold "==== BatCode: compilación $CONFIG para Linux ===="

# -----------------------------------------------------------------------------
# 1) Dependencias
# -----------------------------------------------------------------------------
bold "[1/5] Comprobando dependencias..."

has_qt6() {
    [[ -n "${QT_DIR:-}" && -d "${QT_DIR}/lib/cmake/Qt6" ]] && return 0
    # Widgets para la interfaz y Network para el servidor MCP de BatCode
    have pkg-config && pkg-config --exists Qt6Widgets Qt6Network 2>/dev/null && return 0
    for d in /usr/lib/cmake/Qt6 /usr/lib/*/cmake/Qt6 /usr/lib64/cmake/Qt6 /usr/local/lib/cmake/Qt6; do
        [[ -f "$d/Qt6Config.cmake" ]] && [[ -d "$(dirname "$d")/Qt6Widgets" ]] && [[ -d "$(dirname "$d")/Qt6Network" ]] && return 0
    done
    return 1
}
has_libgit2() {
    have pkg-config && pkg-config --exists libgit2 2>/dev/null && return 0
    [[ -f /usr/include/git2.h || -f /usr/local/include/git2.h ]] && return 0
    return 1
}

missing=()
have cmake || missing+=(cmake)
{ have c++ || have g++ || have clang++; } || missing+=(compilador)
has_qt6 || missing+=(qt6)
has_libgit2 || missing+=(libgit2)

if ((${#missing[@]})); then
    pm=""
    if have apt-get; then
        pm=apt
        pkgs=(build-essential cmake ninja-build pkg-config qt6-base-dev libgit2-dev libgl-dev)
        cmd=(sudo apt-get install -y "${pkgs[@]}")
        pre=(sudo apt-get update)
    elif have dnf; then
        pm=dnf
        cmd=(sudo dnf install -y gcc-c++ cmake ninja-build pkgconf-pkg-config qt6-qtbase-devel libgit2-devel)
        pre=()
    elif have pacman; then
        pm=pacman
        cmd=(sudo pacman -S --needed --noconfirm base-devel cmake ninja pkgconf qt6-base libgit2)
        pre=()
    elif have zypper; then
        pm=zypper
        cmd=(sudo zypper install -y gcc-c++ cmake ninja pkg-config qt6-base-devel libgit2-devel)
        pre=()
    fi

    err "faltan dependencias: ${missing[*]}"
    if [[ -z "$pm" ]]; then
        echo "Instala con el gestor de paquetes de tu distribución: CMake, un compilador C++17,"
        echo "Qt 6 (módulos Widgets y Network, paquete de desarrollo) y libgit2 (paquete de desarrollo)."
        exit 1
    fi
    if ((INSTALL_DEPS)); then
        bold "Instalando dependencias con $pm..."
        ((${#pre[@]})) && "${pre[@]}"
        "${cmd[@]}"
        missing=()
        has_qt6 || missing+=(qt6)
        has_libgit2 || missing+=(libgit2)
        if ((${#missing[@]})); then
            err "siguen faltando: ${missing[*]}"
            exit 1
        fi
    else
        echo "Instálalas con:"
        echo "    ${cmd[*]}"
        echo "o ejecuta:  ./build.sh --install-deps"
        exit 1
    fi
fi

# Módulos opcionales de los visores (vídeo/audio, PDF, SVG y más formatos de imagen).
# Los nombres cambian entre distribuciones y versiones: se prueba cada uno y se omite si no existe.
if ((INSTALL_DEPS)); then
    optional=()
    inst=()
    if have apt-get; then
        optional=(qt6-multimedia-dev qt6-image-formats-plugins qt6-svg-dev libqt6svg6-dev qt6-pdf-dev
                  gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-libav)
        inst=(sudo apt-get install -y)
    elif have dnf; then
        optional=(qt6-qtmultimedia-devel qt6-qtimageformats qt6-qtsvg-devel qt6-qtpdf-devel)
        inst=(sudo dnf install -y)
    elif have pacman; then
        optional=(qt6-multimedia qt6-imageformats qt6-svg qt6-webengine)
        inst=(sudo pacman -S --needed --noconfirm)
    elif have zypper; then
        optional=(qt6-multimedia-devel qt6-imageformats qt6-svg-devel qt6-pdf-devel)
        inst=(sudo zypper install -y)
    fi
    if ((${#optional[@]})); then
        bold "Instalando los módulos opcionales de los visores..."
        for p in "${optional[@]}"; do
            if "${inst[@]}" "$p" >/dev/null 2>&1; then echo "      $p"; else echo "      $p: no disponible"; fi
        done
    fi
fi
echo "      CMake $(cmake --version | head -n1 | awk '{print $3}')"

# -----------------------------------------------------------------------------
# 2) Configurar
# -----------------------------------------------------------------------------
bold "[2/5] Configurando..."
if ((CLEAN)) && [[ -d "$BUILD_DIR" ]]; then
    echo "      Limpiando $BUILD_DIR"
    rm -rf "$BUILD_DIR"
fi

generator=()
if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    if have ninja; then generator=(-G Ninja); else generator=(-G "Unix Makefiles"); fi
fi
cmake_args=(-S "$ROOT" -B "$BUILD_DIR" "${generator[@]}" -DCMAKE_BUILD_TYPE="$CONFIG")
[[ -n "${QT_DIR:-}" ]] && cmake_args+=(-DCMAKE_PREFIX_PATH="$QT_DIR")
cmake "${cmake_args[@]}"

# -----------------------------------------------------------------------------
# 3) Compilar
# -----------------------------------------------------------------------------
bold "[3/5] Compilando..."
jobs="$(nproc 2>/dev/null || echo 2)"
cmake --build "$BUILD_DIR" --parallel "$jobs"

# -----------------------------------------------------------------------------
# 4) Registrar en el escritorio (solo para el usuario actual)
# -----------------------------------------------------------------------------
# GNOME y otros escritorios toman el icono del .desktop, no de la ventana
bold "[4/5] Registrando icono y lanzador..."
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
ICON_DIR="$DATA_HOME/icons/hicolor/256x256/apps"
APPS_DIR="$DATA_HOME/applications"
mkdir -p "$ICON_DIR" "$APPS_DIR"
cp "$ROOT/assets/logo.png" "$ICON_DIR/batcode.png"
# PATH con ~/.local/bin: al lanzarlo desde el menú, BatCode encuentra el "claude" del instalador oficial
DESKTOP_PATH="$HOME/.local/bin:/usr/local/bin:/usr/bin:/bin"
sed "s|^Exec=.*|Exec=env \"PATH=$DESKTOP_PATH\" \"$BUILD_DIR/BatCode\" %F|" "$ROOT/assets/batcode.desktop" > "$APPS_DIR/batcode.desktop"
have update-desktop-database && update-desktop-database "$APPS_DIR" >/dev/null 2>&1 || true
have gtk-update-icon-cache && gtk-update-icon-cache -q -t "$DATA_HOME/icons/hicolor" >/dev/null 2>&1 || true
echo "      $APPS_DIR/batcode.desktop"

# -----------------------------------------------------------------------------
# 5) Claude Code: la CLI con la que el panel Chat habla con Claude (tu suscripción)
# -----------------------------------------------------------------------------
bold "[5/5] Claude Code..."
export PATH="$HOME/.local/bin:$PATH"
claude_ready=0
if ((NO_CLAUDE)); then
    echo "      Omitido (--no-claude)"
elif have claude; then
    echo "      $(claude --version 2>/dev/null | head -n1) en $(command -v claude)"
elif have curl; then
    echo "      No está instalado: instalando con el instalador oficial (sin sudo, en ~/.local/bin)..."
    if curl -fsSL https://claude.ai/install.sh | bash; then
        hash -r
        have claude && echo "      Instalado: $(claude --version 2>/dev/null | head -n1)"
    else
        warn "no se pudo instalar Claude Code. BatCode funciona igual; el panel Chat ofrecerá instalarlo."
    fi
else
    warn "falta curl para instalar Claude Code. Instálalo a mano: curl -fsSL https://claude.ai/install.sh | bash"
fi
if ! ((NO_CLAUDE)) && have claude; then
    if claude auth status >/dev/null 2>&1; then
        claude_ready=1
    else
        echo "      La primera vez, inicia sesión desde el panel Chat de BatCode (botón «Chat» › Iniciar sesión)."
    fi
fi

bold "==== Listo: $BUILD_DIR/BatCode ===="
echo "     Ejecútalo con ./run.sh"
((claude_ready)) && echo "     Claude Code listo: abre el chat con el botón «Chat» o Ctrl+Alt+I."
exit 0
