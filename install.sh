#!/usr/bin/env bash
set -euo pipefail

REPO="${SUNSHINE_FORK_REPO:-jonas-oliveira-coder/Sunshine}"
BUNDLE_NAME="sunshine-bazzite-portable.tar.gz"
CHECKSUM_NAME="SHA256SUMS.txt"

VERSION="latest"
CHECK_ONLY=0
UNINSTALL=0
ASSUME_YES=0
SKIP_SYSTEM=0
LOCAL_BUNDLE=""
CHECKSUM_FILE=""

BIN_DIR="${HOME}/.local/bin"
CFG_DIR="${HOME}/.config/sunshine"
SYSTEMD_DIR="${HOME}/.config/systemd/user"
UDEV_RULE_PATH="/etc/udev/rules.d/99-sunshine-bazzite.rules"

log_info() { printf '[INFO] %s\n' "$*"; }
log_ok()   { printf '[OK]   %s\n' "$*"; }
log_warn() { printf '[WARN] %s\n' "$*" >&2; }
log_err()  { printf '[ERR]  %s\n' "$*" >&2; }

usage() {
  cat <<EOF
Uso: $0 [opções]

Opções:
  --version <tag>       Versão/tag da GitHub Release (padrão: latest)
  --check-only          Apenas valida compatibilidade do sistema e permissões
  --uninstall           Remove binários, serviço systemd e regra udev
  --yes, -y             Não pede confirmação interativa
  --local-bundle <arq>  Instala a partir de um .tar.gz local (sem download)
  --checksum-file <arq> Arquivo SHA256SUMS.txt para validar --local-bundle
  --skip-system         Pula sudo/udev/setcap/systemctl (útil para testes)
  --help, -h            Mostra esta ajuda
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --version)
      VERSION="${2:?--version requer um valor}"
      shift 2
      ;;
    --check-only)
      CHECK_ONLY=1
      shift
      ;;
    --uninstall)
      UNINSTALL=1
      shift
      ;;
    --yes|-y)
      ASSUME_YES=1
      shift
      ;;
    --local-bundle)
      LOCAL_BUNDLE="${2:?--local-bundle requer um caminho}"
      shift 2
      ;;
    --checksum-file)
      CHECKSUM_FILE="${2:?--checksum-file requer um caminho}"
      shift 2
      ;;
    --skip-system)
      SKIP_SYSTEM=1
      shift
      ;;
    --help|-h)
      usage
      exit 0
      ;;
    *)
      log_err "Opção desconhecida: $1"
      usage >&2
      exit 1
      ;;
  esac
done

require_cmd() {
  local cmd="$1"
  if ! command -v "$cmd" >/dev/null 2>&1; then
    log_err "Comando obrigatório não encontrado: $cmd"
    return 1
  fi
  return 0
}

check_optional_cmd() {
  local cmd="$1"
  local desc="$2"
  if command -v "$cmd" >/dev/null 2>&1; then
    log_ok "$cmd encontrado ($desc)"
  else
    log_warn "$cmd não encontrado ($desc)"
  fi
}

confirm_or_abort() {
  local prompt="$1"
  if [[ "$ASSUME_YES" == 1 ]]; then
    return 0
  fi
  if [[ -r /dev/tty ]]; then
    local reply
    printf '%s [s/N] ' "$prompt" >/dev/tty
    read -r reply </dev/tty
    case "$reply" in
      s|S|sim|SIM|y|Y|yes|YES) return 0 ;;
      *) log_info "Operação cancelada."; exit 1 ;;
    esac
  fi
  log_err "Sem TTY interativo para confirmação. Use --yes para continuar."
  exit 1
}

run_preflight_checks() {
  local arch
  arch="$(uname -m)"
  if [[ "$arch" != "x86_64" ]]; then
    log_err "Arquitetura não suportada: ${arch} (requer x86_64)"
    return 1
  fi
  log_ok "Arquitetura suportada: ${arch}"

  local os_id="unknown" os_like="" os_name="Linux"
  if [[ -r /etc/os-release ]]; then
    # shellcheck disable=SC1091
    source /etc/os-release
    os_id="${ID:-unknown}"
    os_like="${ID_LIKE:-}"
    os_name="${PRETTY_NAME:-$os_id}"
  fi

  if [[ -e /run/ostree-booted ]]; then
    log_ok "Sistema imutável detectado (${os_name}) — instalação portátil em ~/.local/bin sem reboot"
  elif [[ "$os_id" == "bazzite" || "$os_id" == "fedora" || "$os_like" == *fedora* ]]; then
    log_ok "Sistema Fedora compatível detectado (${os_name})"
  else
    log_warn "Sistema não testado (${os_name}); o binário é compilado em Fedora 43"
  fi

  local missing=0
  for cmd in tar install sha256sum ldd; do
    require_cmd "$cmd" || missing=1
  done
  if [[ -z "$LOCAL_BUNDLE" ]]; then
    require_cmd curl || missing=1
  fi
  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    require_cmd sudo || missing=1
    require_cmd systemctl || missing=1
  fi
  if [[ "$missing" != 0 ]]; then
    return 1
  fi
  log_ok "Ferramentas obrigatórias disponíveis"

  check_optional_cmd setcap "necessário para cap_sys_admin+p (captura Wayland/KMS)"
  check_optional_cmd udevadm "necessário para recarregar regras udev"
  check_optional_cmd kscreen-doctor "controle de modos de exibição no KDE"
  check_optional_cmd adb "túnel USB/ADB para Moonlight"

  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    if systemctl --user show-environment >/dev/null 2>&1; then
      log_ok "Sessão systemd --user ativa"
    else
      log_err "Sessão systemd --user indisponível (execute dentro da sessão gráfica do usuário)"
      return 1
    fi

    if [[ "$CHECK_ONLY" == 1 ]]; then
      if sudo -n true 2>/dev/null; then
        log_ok "Permissão sudo em cache"
      else
        log_info "sudo será solicitado na instalação para udev/setcap"
      fi
    else
      log_info "Validando permissão sudo (para regras udev e setcap)..."
      if [[ -r /dev/tty ]]; then
        sudo -v </dev/tty
      else
        sudo -v
      fi
      log_ok "Permissão sudo validada"
    fi
  fi

  return 0
}

do_uninstall() {
  confirm_or_abort "Remover Sunshine portátil (${BIN_DIR}/sunshine) e serviço systemd?"
  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    systemctl --user disable --now sunshine.service 2>/dev/null || true
    if [[ -f "$UDEV_RULE_PATH" ]]; then
      sudo rm -f "$UDEV_RULE_PATH"
      sudo udevadm control --reload-rules || true
    fi
  fi
  rm -f "${BIN_DIR}/sunshine" "${BIN_DIR}/sunshine-display-ctl" "${SYSTEMD_DIR}/sunshine.service"
  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    systemctl --user daemon-reload || true
  fi
  log_ok "Sunshine portátil removido (configurações em ${CFG_DIR} mantidas)."
}

verify_bundle_libs() {
  local bin_path="$1"
  local ldd_out
  if ldd_out="$(ldd "$bin_path" 2>&1)"; then
    if printf '%s\n' "$ldd_out" | grep -q 'not found'; then
      log_err "Bibliotecas compartilhadas ausentes para ${bin_path}:"
      printf '%s\n' "$ldd_out" | grep 'not found' >&2
      return 1
    fi
  else
    log_err "Falha ao inspecionar bibliotecas de ${bin_path}: ${ldd_out}"
    return 1
  fi
  log_ok "Dependências dinâmicas (ldd) validadas"
  return 0
}

install_from_extracted() {
  local src_dir="$1"
  mkdir -p "${BIN_DIR}" "${CFG_DIR}" "${SYSTEMD_DIR}"

  verify_bundle_libs "${src_dir}/sunshine"

  if [[ -f "${BIN_DIR}/sunshine" ]]; then
    cp -f "${BIN_DIR}/sunshine" "${BIN_DIR}/sunshine.bak"
    log_info "Backup do binário anterior salvo em ${BIN_DIR}/sunshine.bak"
  fi

  install -m 0755 "${src_dir}/sunshine" "${BIN_DIR}/sunshine"
  install -m 0755 "${src_dir}/sunshine-display-ctl" "${BIN_DIR}/sunshine-display-ctl"

  if [[ ! -f "${CFG_DIR}/apps.json" && -f "${src_dir}/apps.bazzite.json" ]]; then
    install -m 0644 "${src_dir}/apps.bazzite.json" "${CFG_DIR}/apps.json"
    log_ok "apps.json instalado em ${CFG_DIR}/apps.json"
  else
    log_info "apps.json mantido em ${CFG_DIR}/apps.json"
  fi

  cat > "${SYSTEMD_DIR}/sunshine.service" <<EOF
[Unit]
Description=Sunshine self-hosted game stream host
StartLimitIntervalSec=500
StartLimitBurst=5

[Service]
ExecStart=${BIN_DIR}/sunshine
Restart=on-failure
RestartSec=5s

[Install]
WantedBy=graphical-session.target
EOF

  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    if [[ -f "${src_dir}/99-sunshine-bazzite.rules" ]]; then
      log_info "Instalando regras udev em ${UDEV_RULE_PATH}..."
      sudo install -m 0644 "${src_dir}/99-sunshine-bazzite.rules" "${UDEV_RULE_PATH}"
      sudo udevadm control --reload-rules
      sudo udevadm trigger
    fi

    if command -v setcap >/dev/null 2>&1; then
      sudo setcap cap_sys_admin+p "${BIN_DIR}/sunshine" || log_warn "Falha ao aplicar setcap em ${BIN_DIR}/sunshine"
    fi

    systemctl --user daemon-reload
    systemctl --user enable sunshine.service
    systemctl --user restart sunshine.service
  fi

  rm -f "${BIN_DIR}/sunshine.bak"
  log_ok "Sunshine portátil instalado e pronto!"
}

main() {
  if [[ "$UNINSTALL" == 1 ]]; then
    do_uninstall
    exit 0
  fi

  run_preflight_checks
  if [[ "$CHECK_ONLY" == 1 ]]; then
    log_ok "Pré-validação concluída com sucesso."
    exit 0
  fi

  TMP_DIR="$(mktemp -d)"
  trap 'rm -rf "${TMP_DIR:-}"' EXIT

  local bundle_path="${TMP_DIR}/${BUNDLE_NAME}"
  local checksum_path="${TMP_DIR}/${CHECKSUM_NAME}"

  if [[ -n "$LOCAL_BUNDLE" ]]; then
    if [[ ! -f "$LOCAL_BUNDLE" ]]; then
      log_err "Bundle local não encontrado: ${LOCAL_BUNDLE}"
      exit 1
    fi
    cp -f "$LOCAL_BUNDLE" "$bundle_path"
    if [[ -n "$CHECKSUM_FILE" ]]; then
      cp -f "$CHECKSUM_FILE" "$checksum_path"
      (cd "$TMP_DIR" && sha256sum -c --ignore-missing "$CHECKSUM_NAME")
      log_ok "Checksum SHA256 validado"
    fi
  else
    local base_url
    if [[ "$VERSION" == "latest" ]]; then
      base_url="https://github.com/${REPO}/releases/latest/download"
    else
      base_url="https://github.com/${REPO}/releases/download/${VERSION}"
    fi
    log_info "Baixando ${BUNDLE_NAME} (${VERSION}) de ${REPO}..."
    curl -fsSL "${base_url}/${BUNDLE_NAME}" -o "$bundle_path"
    curl -fsSL "${base_url}/${CHECKSUM_NAME}" -o "$checksum_path"
    (cd "$TMP_DIR" && sha256sum -c --ignore-missing "$CHECKSUM_NAME")
    log_ok "Checksum SHA256 validado"
  fi

  local extract_dir="${TMP_DIR}/extract"
  mkdir -p "$extract_dir"
  tar -xzf "$bundle_path" -C "$extract_dir"

  if [[ ! -f "${extract_dir}/sunshine" || ! -f "${extract_dir}/sunshine-display-ctl" ]]; then
    log_err "Bundle inválido: binários esperados ausentes"
    exit 1
  fi

  install_from_extracted "$extract_dir"
}

main "$@"
