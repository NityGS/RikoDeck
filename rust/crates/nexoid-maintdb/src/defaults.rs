//! Universal Void Linux + KDE Plasma 6 built-in benign maintenance exclusions.

use crate::model::{ExclusionMatchType, ExclusionScope, MaintenanceExclusion};

#[allow(clippy::too_many_arguments)]
fn make_built_in(
    slug: &str,
    scope: ExclusionScope,
    match_type: ExclusionMatchType,
    pattern: &str,
    label_en: &str,
    label_es: &str,
    reason_en: &str,
    reason_es: &str,
    section_hint: &str,
) -> MaintenanceExclusion {
    MaintenanceExclusion {
        id: format!("builtin:{slug}"),
        scope,
        match_type,
        pattern: pattern.to_string(),
        label: label_en.to_string(),
        label_es: label_es.to_string(),
        reason: reason_en.to_string(),
        reason_es: reason_es.to_string(),
        section_hint: section_hint.to_string(),
        sample_line: String::new(),
        excluded_items: Vec::new(),
        built_in: true,
        enabled: true,
        created_at_iso: String::new(),
        last_matched_at_iso: String::new(),
        match_count: 0,
        host_origin: String::new(),
    }
}

/// Returns the 9 locked universal Void Linux + KDE Plasma 6 built-in exclusions.
#[must_use]
pub fn built_in_defaults() -> Vec<MaintenanceExclusion> {
    let log_sec = "Smart Log Analysis";
    let gpu_sec = "DKMS, GPU & Session";

    vec![
        make_built_in(
            "kde-dbus-locale-c",
            ExclusionScope::Log,
            ExclusionMatchType::Regex,
            r#"(?:org\.kde\.\S+.*Detected locale "C"|Detected locale "C" with character encoding "ANSI_X3\.4-1968")"#,
            "KDE / Qt6 D-Bus helper locale 'C' fallback",
            "Fallback de idioma 'C' en auxiliares D-Bus de KDE / Qt6",
            "Harmless Qt6 fallback emitted when system D-Bus helpers run under Void's default C locale.",
            "Aviso inofensivo de Qt6 cuando los auxiliares D-Bus del sistema se ejecutan con la configuración regional C de Void.",
            log_sec,
        ),
        make_built_in(
            "ufw-block",
            ExclusionScope::Log,
            ExclusionMatchType::Regex,
            r"\[UFW BLOCK\]",
            "UFW firewall normal block log ([UFW BLOCK])",
            "Registro normal de bloqueo del cortafuegos UFW ([UFW BLOCK])",
            "Standard packet-drop log produced by UFW when blocking unsolicited traffic.",
            "Registro estándar generado por UFW al bloquear tráfico no solicitado.",
            log_sec,
        ),
        make_built_in(
            "nm-modemmanager-absent",
            ExclusionScope::Log,
            ExclusionMatchType::Regex,
            r"modem-manager: error poking ModemManager:.*ServiceUnknown",
            "NetworkManager ModemManager unavailable (no cellular modem)",
            "ModemManager no disponible en NetworkManager (sin módem celular)",
            "Expected on Void Linux desktops/laptops using NetworkManager without a cellular WWAN modem.",
            "Esperado en equipos Void Linux con NetworkManager sin módem celular WWAN.",
            log_sec,
        ),
        make_built_in(
            "nm-shutdown-dispatcher",
            ExclusionScope::Log,
            ExclusionMatchType::Regex,
            r"NetworkManager\[(?:\d+|<pid>)\]:\s+<warn>\s+\[(?:[\d.]+|<ts>)\]\s+dispatcher:\s+\(\d+\)\s+failed\s+\(after\s+[\d.]+\s+sec\):\s+The connection is closed",
            "NetworkManager shutdown dispatcher D-Bus closed race (runit teardown)",
            "Cierre D-Bus del dispatcher de NetworkManager al apagar (runit)",
            "Harmless race condition during runit shutdown when D-Bus stops before NetworkManager dispatcher.",
            "Condición de carrera inofensiva durante el apagado de runit cuando D-Bus se detiene antes que el dispatcher.",
            log_sec,
        ),
        make_built_in(
            "nvidia-out-of-tree-taint",
            ExclusionScope::Log,
            ExclusionMatchType::Regex,
            r"(?:loading out-of-tree module taints kernel\.|module license 'NVIDIA' taints kernel\.|module verification failed: signature and/or required key missing - tainting kernel|NVRM:\s+loading NVIDIA UNIX (?:Open )?Kernel Module)",
            "Out-of-tree / DKMS kernel module load & taint notice",
            "Aviso de carga / taint de módulo del kernel externo o DKMS",
            "Standard Linux kernel notice and NVIDIA driver startup banner when loading proprietary or DKMS modules on Void Linux.",
            "Aviso estándar del kernel Linux y banner de inicio del controlador NVIDIA al cargar módulos propietarios o DKMS en Void Linux.",
            log_sec,
        ),
        make_built_in(
            "sudo-noninteractive-probe",
            ExclusionScope::Log,
            ExclusionMatchType::Regex,
            r"sudo:\s*(pam_unix\(sudo:auth\): (conversation failed|auth could not identify password)|.*a password is required\s*;.*COMMAND=(/usr/)?s?bin/true)",
            "Non-interactive sudo probe (sudo -n true)",
            "Sondeo no interactivo de sudo (sudo -n true)",
            "Normal PAM log when tools check whether sudo credentials are already cached.",
            "Registro PAM normal cuando una herramienta comprueba si las credenciales de sudo siguen en caché.",
            log_sec,
        ),
        make_built_in(
            "elogind-inhibit-inprogress",
            ExclusionScope::Log,
            ExclusionMatchType::Regex,
            r"org\.freedesktop\.login1\.OperationInProgress",
            "elogind suspend/shutdown inhibitor lock transition (OperationInProgress)",
            "Transición de bloqueo inhibidor de elogind al suspender/apagar (OperationInProgress)",
            "Benign UPower / NetworkManager race on Void Linux when a sleep or shutdown transition is already in progress.",
            "Condición de carrera inofensiva de UPower / NetworkManager en Void Linux cuando ya hay una suspensión o apagado en curso.",
            log_sec,
        ),
        make_built_in(
            "chronyd-offline-jump",
            ExclusionScope::Log,
            ExclusionMatchType::Regex,
            r"chronyd\[(?:\d+|<pid>)\]:\s+(?:Forward time jump detected!|Can't synchronise: no selectable sources)",
            "chronyd offline / wake-from-sleep clock sync notice",
            "Aviso de sincronización de chronyd sin red o tras despertar",
            "Normal chrony notice on Void Linux right after boot or waking from suspend before network connectivity returns.",
            "Aviso normal de chrony en Void Linux justo tras arrancar o despertar de suspensión antes de recuperar la red.",
            log_sec,
        ),
        make_built_in(
            "check-portal-idle",
            ExclusionScope::Check,
            ExclusionMatchType::Contains,
            "xdg-desktop-portal-kde",
            "xdg-desktop-portal-kde idle (D-Bus on-demand activation intact)",
            "xdg-desktop-portal-kde inactivo (activación D-Bus bajo demanda intacta)",
            "KDE Plasma activates xdg-desktop-portal-kde automatically via D-Bus on first portal request.",
            "KDE Plasma activa xdg-desktop-portal-kde automáticamente mediante D-Bus ante la primera solicitud.",
            gpu_sec,
        ),
    ]
}
