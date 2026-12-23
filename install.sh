#!/usr/bin/env bash
set -euo pipefail

REPO="${SUNSHINE_FORK_REPO:-jonas-oliveira-coder/Sunshine}"
APP_ID="dev.lizardbyte.app.Sunshine"
BUNDLE_NAME="sunshine-bazzite-x86_64.AppImage"
CHECKSUM_NAME="SHA256SUMS.txt"

VERSION="latest"
CHECK_ONLY=0
UNINSTALL=0
ASSUME_YES=0
SKIP_SYSTEM=0
LOCAL_BUNDLE=""
CHECKSUM_FILE=""

BIN_DIR="${HOME}/.local/bin"
APPIMAGE_PATH="${BIN_DIR}/sunshine.AppImage"
OPT_DIR="${HOME}/.local/opt/sunshine"
CFG_DIR="${HOME}/.config/sunshine"
FLATPAK_CFG_DIR="${HOME}/.var/app/${APP_ID}/config/sunshine"
APPLICATIONS_DIR="${HOME}/.local/share/applications"
SYSTEMD_DIR="${HOME}/.config/systemd/user"
UDEV_RULE_PATH="/etc/udev/rules.d/60-sunshine.rules"
LEGACY_UDEV_RULE_PATH="/etc/udev/rules.d/99-sunshine-bazzite.rules"
UHID_CONF_PATH="/etc/modules-load.d/60-sunshine.conf"

log_info() { printf '[INFO] %s\n' "$*"; }
log_ok()   { printf '[OK]   %s\n' "$*"; }
log_warn() { printf '[WARN] %s\n' "$*" >&2; }
log_err()  { printf '[ERR]  %s\n' "$*" >&2; }

usage() {
  cat <<EOF
Uso: $0 [opções]

Instala ou atualiza o Sunshine (Fork Bazzite) como AppImage (${APPIMAGE_PATH}),
remove binários/Flatpak antigos e configura permissões/regras do sistema sem reboot.

Opções:
  --version <tag>       Versão/tag da GitHub Release (padrão: latest)
  --check-only          Apenas valida compatibilidade do sistema e permissões
  --uninstall           Remove o AppImage, regras udev/uhid e serviço systemd
  --yes, -y             Não pede confirmação interativa
  --local-bundle <arq>  Instala a partir de um .AppImage local (sem download)
  --checksum-file <arq> Arquivo SHA256SUMS.txt para validar --local-bundle
  --skip-system         Pula sudo/udev/uhid/systemctl (útil para testes)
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
    log_ok "Sistema imutável detectado (${os_name}) — instalação AppImage em ~/.local/bin sem reboot"
  elif [[ "$os_id" == "bazzite" || "$os_id" == "fedora" || "$os_like" == *fedora* ]]; then
    log_ok "Sistema Fedora compatível detectado (${os_name})"
  else
    log_info "Sistema detectado (${os_name}) — instalação via AppImage"
  fi

  local missing=0
  for cmd in install sha256sum; do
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
        log_info "sudo será solicitado na instalação para regras udev/uhid"
      fi
    else
      log_info "Validando permissão sudo (para regras udev/uhid)..."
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

cleanup_legacy_install() {
  log_info "Limpando binários e serviços legados do Sunshine..."
  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    systemctl --user disable --now sunshine-fork.service 2>/dev/null || true
    systemctl --user disable --now sunshine.service 2>/dev/null || true
    systemctl --user disable --now "app-${APP_ID}.service" 2>/dev/null || true
    pkill -f '/\.local/opt/sunshine/bin/sunshine' 2>/dev/null || true
    pkill -f 'sunshine\.AppImage' 2>/dev/null || true
    pkill -f 'sunshine-bazzite-x86_64\.AppImage' 2>/dev/null || true
    if command -v flatpak >/dev/null 2>&1; then
      flatpak uninstall --user -y "${APP_ID}" 2>/dev/null || true
    fi
  fi

  rm -rf "${OPT_DIR}"
  rm -f \
    "${BIN_DIR}/sunshine" \
    "${BIN_DIR}/sunshine-fork" \
    "${BIN_DIR}/sunshine-display-ctl" \
    "${BIN_DIR}/sunshine-steam-bigpicture" \
    "${HOME}/.config/autostart/sunshine.desktop" \
    "${APPLICATIONS_DIR}/sunshine.desktop" \
    "${SYSTEMD_DIR}/sunshine-fork.service" \
    "${SYSTEMD_DIR}/sunshine.service"

  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    systemctl --user daemon-reload || true
  fi
}

migrate_flatpak_config_back() {
  mkdir -p "${CFG_DIR}"
  local f
  for f in apps.json sunshine.conf sunshine_state.json; do
    if [[ -f "${FLATPAK_CFG_DIR}/${f}" && ! -f "${CFG_DIR}/${f}" ]]; then
      cp -f "${FLATPAK_CFG_DIR}/${f}" "${CFG_DIR}/${f}"
      log_ok "Configuração migrada: ${f} -> ${CFG_DIR}/${f}"
    fi
  done
}

install_system_rules() {
  log_info "Configurando regras udev e módulo uhid no host..."
  sudo install -d /etc/udev/rules.d /etc/modules-load.d
  sudo tee "${UHID_CONF_PATH}" >/dev/null <<'EOF'
uhid
EOF
  sudo tee "${UDEV_RULE_PATH}" >/dev/null <<'EOF'
KERNEL=="uinput", SUBSYSTEM=="misc", OPTIONS+="static_node=uinput", TAG+="uaccess"
KERNEL=="uhid", SUBSYSTEM=="misc", TAG+="uaccess"
SUBSYSTEMS=="usb", ATTRS{idVendor}=="*", MODE="0660", TAG+="uaccess"
EOF
  sudo rm -f "${LEGACY_UDEV_RULE_PATH}"
  sudo modprobe uhid || true
  if command -v udevadm >/dev/null 2>&1; then
    sudo udevadm control --reload-rules
    sudo udevadm trigger --property-match=DEVNAME=/dev/uinput || true
    sudo udevadm trigger --property-match=DEVNAME=/dev/uhid || true
  fi
  log_ok "Regras udev e uhid configuradas"
}

do_uninstall() {
  confirm_or_abort "Remover Sunshine AppImage (${APPIMAGE_PATH}), serviço systemd e regras udev?"
  cleanup_legacy_install
  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    if [[ -f "$UDEV_RULE_PATH" || -f "$LEGACY_UDEV_RULE_PATH" || -f "$UHID_CONF_PATH" ]]; then
      sudo rm -f "$UDEV_RULE_PATH" "$LEGACY_UDEV_RULE_PATH" "$UHID_CONF_PATH"
      sudo udevadm control --reload-rules || true
    fi
  fi
  rm -f \
    "${APPIMAGE_PATH}" \
    "${APPLICATIONS_DIR}/${APP_ID}.desktop" \
    "${SYSTEMD_DIR}/app-${APP_ID}.service"
  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    systemctl --user daemon-reload || true
  fi
  log_ok "Sunshine AppImage removido (configurações em ${CFG_DIR} mantidas)."
}

install_appimage_bundle() {
  local bundle_path="$1"

  cleanup_legacy_install
  migrate_flatpak_config_back

  mkdir -p "${BIN_DIR}" "${APPLICATIONS_DIR}" "${SYSTEMD_DIR}" "${CFG_DIR}"
  install -m 0755 "${bundle_path}" "${APPIMAGE_PATH}"

  cat > "${APPLICATIONS_DIR}/${APP_ID}.desktop" <<EOF
[Desktop Entry]
Categories=RemoteAccess;Network;
Comment=Self-hosted game stream host for Moonlight
Exec=${APPIMAGE_PATH}
Icon=sunshine
Keywords=gamestream;stream;moonlight;remote play;
Name=Sunshine
Type=Application
Version=1.0
X-KDE-Wayland-Interfaces=zkde_screencast_unstable_v1;
EOF

  cat > "${SYSTEMD_DIR}/app-${APP_ID}.service" <<EOF
[Unit]
Description=Self-hosted game stream host for Moonlight
StartLimitIntervalSec=500
StartLimitBurst=5
After=graphical-session.target
PartOf=graphical-session.target

[Service]
ExecStart=${APPIMAGE_PATH}
Restart=on-failure
RestartSec=5s

[Install]
WantedBy=graphical-session.target
EOF

  if [[ "$SKIP_SYSTEM" == 0 ]]; then
    install_system_rules
    systemctl --user daemon-reload
    systemctl --user enable --now "app-${APP_ID}.service"
  fi

  log_ok "Sunshine AppImage instalado e pronto em ${APPIMAGE_PATH}!"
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
      log_err "AppImage local não encontrado: ${LOCAL_BUNDLE}"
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

  install_appimage_bundle "$bundle_path"
}

main "$@"
