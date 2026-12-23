#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build-flatpak"
BUNDLE_OUT="${ROOT_DIR}/artifacts/sunshine-bazzite-x86_64.flatpak"
JOBS="${SUNSHINE_BUILD_JOBS:-4}"
SKIP_TESTS=0

usage() {
  cat <<EOF
Uso: $0 [opções]

Compila o Sunshine em Flatpak localmente com limites seguros de CPU/RAM
para evitar travamentos em máquinas com pouca memória (ex.: 16 threads / 14 GiB RAM).

Opções:
  --jobs <n>         Número máximo de jobs paralelos (padrão: ${JOBS})
  --build-dir <dir>  Diretório de build (padrão: ${BUILD_DIR})
  --bundle-out <arq> Caminho do .flatpak gerado (padrão: ${BUNDLE_OUT})
  --skip-tests       Pula testes dentro do flatpak-builder
  --help, -h         Mostra esta ajuda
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
    --bundle-out)
      BUNDLE_OUT="${2:?--bundle-out requer um caminho}"
      shift 2
      ;;
    --skip-tests)
      SKIP_TESTS=1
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

for cmd in cmake flatpak uv; do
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

echo "[INFO] Preparando build Flatpak seguro (jobs=${JOBS}, build_dir=${BUILD_DIR})..."
export CMAKE_BUILD_PARALLEL_LEVEL="${JOBS}"
export MAKEFLAGS="-j${JOBS}"

mkdir -p "${BUILD_DIR}" "$(dirname "${BUNDLE_OUT}")"

pushd "${ROOT_DIR}" >/dev/null

uv sync --locked --only-group flatpak --no-install-project
if [[ ! -f "${BUILD_DIR}/generated-sources.json" ]]; then
  uv run --locked --no-build --no-sync python -m flatpak_node_generator npm package-lock.json
  cp generated-sources.json "${BUILD_DIR}/"
fi

kde_ver="$(
  uv run --locked --no-build --no-sync python - <<'PY'
import yaml
from pathlib import Path
m = yaml.safe_load(Path("packaging/linux/flatpak/dev.lizardbyte.app.Sunshine.yml").read_text())
print(m["runtime-version"])
PY
)"

if [[ ! -f "${BUILD_DIR}/glad-dependencies.json" ]]; then
  uv export \
    --quiet \
    --locked \
    --only-group glad \
    --no-emit-project \
    --no-emit-local \
    --no-header \
    --output-file "${BUILD_DIR}/glad-requirements.txt"

  ignore_installed="$(
    uv run --locked --no-build --no-sync python - "${BUILD_DIR}/glad-requirements.txt" <<'PY'
import sys
from pathlib import Path
import requirements

with Path(sys.argv[1]).open(encoding="utf-8") as f:
    pkgs = requirements.parse(f)
    print(",".join(sorted({p.name.casefold() for p in pkgs if p.name})))
PY
)"

  uv run --locked --no-build --no-sync python \
    ./packaging/linux/flatpak/deps/flatpak-builder-tools/pip/flatpak-pip-generator.py \
    --runtime="org.kde.Sdk//${kde_ver}" \
    --output "${BUILD_DIR}/glad-dependencies" \
    --build-only \
    --ignore-installed="${ignore_installed}" \
    --requirements-file="${BUILD_DIR}/glad-requirements.txt"
fi

BRANCH="$(git rev-parse --abbrev-ref HEAD)" \
COMMIT="$(git rev-parse HEAD)" \
BUILD_VERSION="0.0.0-local" \
CLONE_URL="file://${ROOT_DIR}" \
  cmake -DGITHUB_CLONE_URL="file://${ROOT_DIR}" \
    -B "${BUILD_DIR}" \
    -S . \
    -DSUNSHINE_CONFIGURE_FLATPAK_MAN=ON \
    -DSUNSHINE_CONFIGURE_ONLY=ON

cp package-lock.json "${BUILD_DIR}/"

echo "[INFO] Preparando código-fonte local dentro do diretório do manifesto..."
rm -rf "${BUILD_DIR}/sunshine-src"
mkdir -p "${BUILD_DIR}/sunshine-src"
tar --exclude='./build*' --exclude='./.flatpak-builder' --exclude='./artifacts' --exclude='./.venv' -cf - . | tar -xf - -C "${BUILD_DIR}/sunshine-src"

# Use local checkout inside build_dir so uncommitted changes work in --sandbox mode.
uv run --locked --no-build --no-sync python - "${BUILD_DIR}/dev.lizardbyte.app.Sunshine.yml" "${SKIP_TESTS}" <<'PY'
import sys
from pathlib import Path
import yaml

manifest_path = Path(sys.argv[1])
skip_tests = sys.argv[2] == "1"

data = yaml.safe_load(manifest_path.read_text(encoding="utf-8"))
for mod in data.get("modules", []):
    if isinstance(mod, dict) and mod.get("name") == "sunshine":
        if skip_tests:
            mod["run-tests"] = False
        new_sources = []
        for src in mod.get("sources", []):
            if isinstance(src, dict) and src.get("type") == "git":
                new_sources.append({"type": "dir", "path": "sunshine-src"})
            else:
                new_sources.append(src)
        mod["sources"] = new_sources
manifest_path.write_text(yaml.safe_dump(data, sort_keys=False), encoding="utf-8")
PY

popd >/dev/null

pushd "${BUILD_DIR}" >/dev/null
BUILDER_USER_FLAG=()
if flatpak info --user "org.kde.Sdk//${kde_ver}" >/dev/null 2>&1; then
  BUILDER_USER_FLAG=(--user)
fi
echo "[INFO] Executando org.flatpak.Builder com --jobs=${JOBS} ${BUILDER_USER_FLAG[*]}..."
run_limited flatpak run org.flatpak.Builder \
  "${BUILDER_USER_FLAG[@]}" \
  --arch=x86_64 \
  --force-clean \
  --jobs="${JOBS}" \
  --repo=repo \
  --sandbox \
  build-sunshine dev.lizardbyte.app.Sunshine.yml

flatpak build-bundle --arch=x86_64 ./repo "${BUNDLE_OUT}" dev.lizardbyte.app.Sunshine
(cd "$(dirname "${BUNDLE_OUT}")" && sha256sum "$(basename "${BUNDLE_OUT}")" > SHA256SUMS.txt)
popd >/dev/null

echo "[OK] Bundle Flatpak gerado em: ${BUNDLE_OUT}"
