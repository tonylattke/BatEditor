#!/usr/bin/env bash
# =============================================================================
#  BatCode - ejecutar en Linux
#  Uso:   ./run.sh [archivos o carpeta a abrir]
#  Compila primero si el ejecutable no existe o si el código cambió.
#  Añade ~/.local/bin al PATH para que el panel Chat encuentre Claude Code.
# =============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EXE="$ROOT/build/linux/BatCode"

needs_build=0
if [[ ! -x "$EXE" ]]; then
    needs_build=1
elif [[ -n "$(find "$ROOT/src" "$ROOT/assets" "$ROOT/CMakeLists.txt" -newer "$EXE" -print -quit 2>/dev/null)" ]]; then
    needs_build=1
fi

if ((needs_build)); then
    # La primera compilación también instala Claude Code; las siguientes no lo intentan de nuevo
    if [[ -x "$EXE" ]]; then bash "$ROOT/build.sh" --no-claude; else bash "$ROOT/build.sh"; fi
fi

export PATH="$HOME/.local/bin:$PATH"
if ! command -v claude >/dev/null 2>&1; then
    echo "AVISO: no se encontró Claude Code (claude). El editor funciona igual; el panel Chat ofrecerá instalarlo." >&2
fi

exec "$EXE" "$@"
