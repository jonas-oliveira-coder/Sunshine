#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build-appimage"
APPIMAGE_OUT="${ROOT_DIR}/artifacts/sunshine-bazzite-x86_64.AppImage"
JOBS="${SUNSHINE_BUILD_JOBS:-3}"
SKIP_TESTS=1

usage() {
  cat <<EOF
Uso: $0 [opções]

Compila o Sunshine em AppImage localmente com limites seguros de CPU/RAM
para evitar travamentos (padrão: --jobs 3, nice 19, ionice, limite de memória).

Opções:
  --jobs <n>          Número máximo de jobs paralelos (padrão: ${JOBS})
  --build-dir <dir>   Diretório de build (padrão: ${BUILD_DIR})
  --out <arq>         Caminho do .AppImage gerado (padrão: ${APPIMAGE_OUT})
  --with-tests        Também compila/executa test_sunshine
  --help, -h          Mostra esta ajuda
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --jobs)
      JOBS="${2:?--jobs requer um valor}"
      shift 2
      ;;
    --build-dir)
      BUILD_DIR="${2:?--build-dir requer um caminho}"
      shift 2
      ;;
    --out)
      APPIMAGE_OUT="${2:?--out requer um caminho}"
      shift 2
      ;;
    --with-tests)
      SKIP_TESTS=0
      shift
      ;;
    --help|-h)
      usage
      exit 0
      ;;
    *)
      echo "Opção desconhecida: $1" >&2
      usage >&2
      exit 1
      ;;
  esac
done

for cmd in cmake ninja wget readelf; do
  if ! command -v "${cmd}" >/dev/null 2>&1; then
    echo "[ERR] Comando obrigatório não encontrado: ${cmd}" >&2
    exit 1
  fi
done

run_limited() {
  local -a prefix=(nice -n 19 ionice -c 3)
  if command -v systemd-run >/dev/null 2>&1 && systemd-run --user --scope -- true >/dev/null 2>&1; then
    prefix=(systemd-run --user --scope -p MemoryHigh=9G -p MemoryMax=11G "${prefix[@]}")
  fi
  "${prefix[@]}" "$@"
}

export CMAKE_BUILD_PARALLEL_LEVEL="${JOBS}"
export MAKEFLAGS="-j${JOBS}"

mkdir -p "${BUILD_DIR}" "$(dirname "${APPIMAGE_OUT}")"

pushd "${ROOT_DIR}" >/dev/null

# Build web assets if missing
if [[ ! -f "${ROOT_DIR}/build/assets/web/index.html" && -f "${ROOT_DIR}/package.json" ]]; then
  echo "[INFO] Compilando assets web..."
  npm install --no-audit --no-fund
  npm run build
fi

BRANCH_NAME="$(git rev-parse --abbrev-ref HEAD)"
COMMIT_SHA="$(git rev-parse HEAD)"

TESTS_OPT="OFF"
if [[ "${SKIP_TESTS}" == 0 ]]; then
  TESTS_OPT="ON"
fi

echo "[INFO] Configurando CMake para AppImage (jobs=${JOBS}, build_dir=${BUILD_DIR})..."
BUILD_VERSION="${BUILD_VERSION:-$(date -u +%Y.%m%d).0}"
BRANCH="${BRANCH_NAME}" \
BUILD_VERSION="${BUILD_VERSION}" \
COMMIT="${COMMIT_SHA}" \
  cmake -G Ninja \
    -B "${BUILD_DIR}" \
    -S "${ROOT_DIR}" \
    -DBUILD_DOCS=OFF \
    -DBUILD_TESTS="${TESTS_OPT}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DSUNSHINE_ASSETS_DIR=share/sunshine \
    -DSUNSHINE_BUILD_APPIMAGE=ON \
    -DSUNSHINE_ENABLE_CUDA=ON \
    -DCUDA_FAIL_ON_MISSING=OFF \
    -DSUNSHINE_ENABLE_DRM=ON \
    -DSUNSHINE_ENABLE_KWIN=ON \
    -DSUNSHINE_ENABLE_PORTAL=ON \
    -DSUNSHINE_ENABLE_WAYLAND=ON \
    -DSUNSHINE_ENABLE_X11=ON \
    -DSUNSHINE_PUBLISHER_NAME="jonas-oliveira-coder" \
    -DSUNSHINE_PUBLISHER_WEBSITE="https://github.com/jonas-oliveira-coder/Sunshine" \
    -DSUNSHINE_PUBLISHER_ISSUE_URL="https://github.com/jonas-oliveira-coder/Sunshine/issues"

echo "[INFO] Compilando Sunshine com --jobs=${JOBS} e limite de RAM..."
run_limited cmake --build "${BUILD_DIR}" --parallel "${JOBS}"

popd >/dev/null

pushd "${BUILD_DIR}" >/dev/null

rm -rf AppDir
DESTDIR="${BUILD_DIR}/AppDir" ninja install

# Fork helpers and default Bazzite apps.json
install -Dm755 "${ROOT_DIR}/scripts/sunshine-display-ctl" AppDir/usr/bin/sunshine-display-ctl
install -Dm755 "${ROOT_DIR}/scripts/sunshine-steam-bigpicture" AppDir/usr/bin/sunshine-steam-bigpicture
install -Dm644 "${ROOT_DIR}/packaging/linux/apps.bazzite.json" AppDir/usr/share/sunshine/apps.json
cp -f "${ROOT_DIR}/packaging/linux/AppImage/AppRun" AppDir/AppRun
chmod +x AppDir/AppRun

M_ARCH="$(uname -m)"
LINUXDEPLOY_GH="https://github.com/linuxdeploy/linuxdeploy"

if [[ ! -x "linuxdeploy-${M_ARCH}.AppImage" ]]; then
  echo "[INFO] Baixando linuxdeploy-${M_ARCH}.AppImage..."
  wget -q "${LINUXDEPLOY_GH}/releases/download/continuous/linuxdeploy-${M_ARCH}.AppImage"
  chmod +x "linuxdeploy-${M_ARCH}.AppImage"
fi
if [[ ! -x "linuxdeploy-plugin-qt-${M_ARCH}.AppImage" ]]; then
  echo "[INFO] Baixando linuxdeploy-plugin-qt-${M_ARCH}.AppImage..."
  wget -q "${LINUXDEPLOY_GH}-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-${M_ARCH}.AppImage"
  chmod +x "linuxdeploy-plugin-qt-${M_ARCH}.AppImage"
fi

QMAKE_BIN="$(command -v qmake6 || command -v qmake || echo /usr/lib64/qt6/bin/qmake6)"
export QMAKE="${QMAKE_BIN}"
export EXTRA_QT_MODULES="svg;"
export APPIMAGE_EXTRACT_AND_RUN=1
export NO_STRIP=1

# Ensure desktop file exists in BUILD_DIR
DESKTOP_FILE="${BUILD_DIR}/dev.lizardbyte.app.Sunshine.desktop"

echo "[INFO] Empacotando AppImage..."
rm -f Sunshine*.AppImage
run_limited "./linuxdeploy-${M_ARCH}.AppImage" \
  --appdir ./AppDir \
  --plugin qt \
  --executable ./sunshine \
  --exclude-library 'libva.so*' \
  --exclude-library 'libva-*.so*' \
  --icon-file "${ROOT_DIR}/sunshine.png" \
  --desktop-file "${DESKTOP_FILE}"

# Restore any system libraries with .relr.dyn that linuxdeploy's older patchelf may corrupt on newer distros (e.g. Fedora 43+)
for f in ./AppDir/usr/lib/*.so*; do
  base="$(basename "$f")"
  for sysdir in /usr/lib64 /lib64 /usr/lib/x86_64-linux-gnu; do
    if [[ -e "${sysdir}/${base}" ]] && readelf -S "${sysdir}/${base}" 2>/dev/null | grep -q '\.relr\.dyn'; then
      cp -L "${sysdir}/${base}" "$f"
      break
    fi
  done
done
for f in ./AppDir/usr/plugins/*/*.so; do
  [[ -e "$f" ]] || continue
  rel="${f#./AppDir/usr/plugins/}"
  for plugindir in /usr/lib64/qt6/plugins /usr/lib/x86_64-linux-gnu/qt6/plugins; do
    if [[ -e "${plugindir}/${rel}" ]] && readelf -S "${plugindir}/${rel}" 2>/dev/null | grep -q '\.relr\.dyn'; then
      cp -L "${plugindir}/${rel}" "$f"
      break
    fi
  done
done

rm -rf squashfs-root
"./linuxdeploy-${M_ARCH}.AppImage" --appimage-extract >/dev/null
ARCH="${M_ARCH}" run_limited ./squashfs-root/plugins/linuxdeploy-plugin-appimage/usr/bin/appimagetool ./AppDir "Sunshine-${M_ARCH}.AppImage"
rm -rf squashfs-root

GENERATED_APPIMAGE="$(ls -1 Sunshine*.AppImage | head -n 1)"
if [[ -z "${GENERATED_APPIMAGE}" || ! -f "${GENERATED_APPIMAGE}" ]]; then
  echo "[ERR] Falha ao gerar o arquivo .AppImage" >&2
  exit 1
fi

mv -f "${GENERATED_APPIMAGE}" "${APPIMAGE_OUT}"
chmod +x "${APPIMAGE_OUT}"
(cd "$(dirname "${APPIMAGE_OUT}")" && sha256sum "$(basename "${APPIMAGE_OUT}")" > SHA256SUMS.txt)

echo "[INFO] Validando AppImage gerado..."
APPIMAGE_EXTRACT_AND_RUN=1 "${APPIMAGE_OUT}" --help >/dev/null

popd >/dev/null

echo "[OK] AppImage gerado e validado em: ${APPIMAGE_OUT}"
