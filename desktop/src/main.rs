#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use eframe::egui::{
    self, Align, Color32, CornerRadius, Frame, Layout, Margin, RichText, Stroke, Vec2,
};
use std::collections::VecDeque;
use std::env;
use std::fs::{self, File, OpenOptions};
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::mpsc::{self, Receiver, Sender};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const APP_NAME: &str = "Darwin";
const VERSION: &str = env!("CARGO_PKG_VERSION");
const LOG_LIMIT: usize = 8000;

const BG: Color32 = Color32::from_rgb(8, 12, 17);
const PANEL: Color32 = Color32::from_rgb(16, 23, 30);
const PANEL_SOFT: Color32 = Color32::from_rgb(20, 29, 37);
const BORDER: Color32 = Color32::from_rgb(40, 55, 64);
const TEXT: Color32 = Color32::from_rgb(239, 245, 247);
const MUTED: Color32 = Color32::from_rgb(148, 164, 173);
const CYAN: Color32 = Color32::from_rgb(76, 196, 207);
const CYAN_BRIGHT: Color32 = Color32::from_rgb(112, 225, 231);
const GREEN: Color32 = Color32::from_rgb(86, 207, 143);
const AMBER: Color32 = Color32::from_rgb(241, 184, 88);
const RED: Color32 = Color32::from_rgb(244, 106, 111);

#[derive(Clone, Debug)]
struct Device {
    letter: char,
    label: String,
    filesystem: String,
    total_bytes: u64,
    free_bytes: u64,
    removable: bool,
    verified_ipod: bool,
}

impl Device {
    fn root(&self) -> String {
        format!("{}:\\", self.letter)
    }

    fn used_fraction(&self) -> f32 {
        if self.total_bytes == 0 {
            0.0
        } else {
            ((self.total_bytes.saturating_sub(self.free_bytes)) as f64 / self.total_bytes as f64)
                .clamp(0.0, 1.0) as f32
        }
    }

    fn total_gb(&self) -> f64 {
        self.total_bytes as f64 / 1_073_741_824.0
    }

    fn free_gb(&self) -> f64 {
        self.free_bytes as f64 / 1_073_741_824.0
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Page {
    Overview,
    Apps,
    Diagnostics,
    Activity,
    Settings,
}

#[derive(Clone, Debug)]
struct DeviceApp {
    name: String,
    executable: String,
    bundle_id: String,
    folder: String,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum JobState {
    Idle,
    Running,
    Complete,
    Failed,
}

#[derive(Debug)]
enum WorkerMessage {
    Output {
        stream: &'static str,
        line: String,
    },
    Finished {
        code: Option<i32>,
        error: Option<String>,
    },
}

struct DarwinManager {
    page: Page,
    devices: Vec<Device>,
    selected_drive: Option<char>,
    manual_confirm: bool,
    last_scan: Instant,

    repo_root: String,
    package_dir: String,
    firmware_revision: String,
    app_only: bool,
    diagnostic_report: String,

    job_state: JobState,
    progress: f32,
    phase: String,
    started_at: Option<Instant>,
    worker_rx: Option<Receiver<WorkerMessage>>,
    log_lines: VecDeque<String>,
    log_file: Option<File>,
    log_path: Option<PathBuf>,
    crash_message: Option<String>,
    disconnect_warned: bool,

    completed_count: u32,
    failed_count: u32,
    copied_at: Option<Instant>,
    app_started: Instant,
}

impl DarwinManager {
    fn new(cc: &eframe::CreationContext<'_>) -> Self {
        let mut style = (*cc.egui_ctx.style()).clone();
        style.visuals = egui::Visuals::dark();
        style.visuals.override_text_color = Some(TEXT);
        style.spacing.item_spacing = Vec2::new(10.0, 10.0);
        style.spacing.button_padding = Vec2::new(14.0, 9.0);
        cc.egui_ctx.set_style(style);

        let user = env::var("USERPROFILE").unwrap_or_else(|_| ".".to_owned());
        let default_repo = PathBuf::from(&user).join("Downloads").join("NanoApps");
        let default_package = PathBuf::from(&user)
            .join("Downloads")
            .join("Darwin")
            .join("launcher");
        let package_dir = discover_package_dir().unwrap_or(default_package);

        let mut app = Self {
            page: Page::Overview,
            devices: Vec::new(),
            selected_drive: None,
            manual_confirm: false,
            last_scan: Instant::now() - Duration::from_secs(10),
            repo_root: default_repo.to_string_lossy().into_owned(),
            package_dir: package_dir.to_string_lossy().into_owned(),
            firmware_revision: String::new(),
            app_only: false,
            diagnostic_report: "Connect an iPod and run the read-only preflight to identify missing PC tools and device stages.".to_owned(),
            job_state: JobState::Idle,
            progress: 0.0,
            phase: "Waiting for an iPod".to_owned(),
            started_at: None,
            worker_rx: None,
            log_lines: VecDeque::new(),
            log_file: None,
            log_path: None,
            crash_message: None,
            disconnect_warned: false,
            completed_count: 0,
            failed_count: 0,
            copied_at: None,
            app_started: Instant::now(),
        };
        app.scan_devices();
        app.app_only = app
            .selected_device()
            .map(Self::resident_is_verified)
            .unwrap_or(false);
        app.push_log("Darwin started. Device monitor is active.");
        app
    }

    fn scan_devices(&mut self) {
        let previous = self.selected_drive;
        self.devices = detect_devices();
        self.last_scan = Instant::now();

        if let Some(letter) = previous {
            if self.devices.iter().any(|device| device.letter == letter) {
                self.selected_drive = Some(letter);
            } else if self.job_state != JobState::Running {
                self.selected_drive = self
                    .devices
                    .iter()
                    .find(|d| d.verified_ipod)
                    .map(|d| d.letter);
                if self.selected_drive.is_none() {
                    self.selected_drive = self.devices.first().map(|d| d.letter);
                }
                self.manual_confirm = false;
            }
        } else {
            self.selected_drive = self
                .devices
                .iter()
                .find(|d| d.verified_ipod)
                .map(|d| d.letter);
            if self.selected_drive.is_none() {
                self.selected_drive = self.devices.first().map(|d| d.letter);
            }
        }

        if previous != self.selected_drive {
            self.app_only = self
                .selected_device()
                .map(Self::resident_is_verified)
                .unwrap_or(false);
        }

        if self.job_state == JobState::Running {
            let still_connected = self
                .selected_drive
                .map(|letter| self.devices.iter().any(|d| d.letter == letter))
                .unwrap_or(false);
            if !still_connected && !self.disconnect_warned {
                self.disconnect_warned = true;
                self.push_log("WARNING: the selected iPod drive is no longer visible. The build process may fail during copy.".to_owned());
            }
        }
    }

    fn selected_device(&self) -> Option<&Device> {
        self.selected_drive
            .and_then(|letter| self.devices.iter().find(|d| d.letter == letter))
    }

    fn resident_is_verified(device: &Device) -> bool {
        let marker = PathBuf::from(device.root())
            .join("Library")
            .join("DarwinResident.active");
        fs::read_to_string(marker)
            .map(|value| value.trim() == "DARWIN_RESIDENT_V3")
            .unwrap_or(false)
    }

    fn darwin_boot_is_verified(device: &Device) -> bool {
        let marker = PathBuf::from(device.root())
            .join("Library")
            .join("DarwinBoot.active");
        fs::read_to_string(marker)
            .map(|value| value.trim() == "DARWIN_BOOT_V3")
            .unwrap_or(false)
    }

    fn can_start(&self) -> bool {
        if self.job_state == JobState::Running {
            return false;
        }
        let Some(device) = self.selected_device() else {
            return false;
        };
        let device_ok = device.verified_ipod || self.manual_confirm;
        if self.app_only {
            device_ok && Self::resident_is_verified(device)
        } else {
            device_ok && matches!(self.firmware_revision.as_str(), "2012" | "2015")
        }
    }

    fn log_dir() -> PathBuf {
        let base = env::var_os("LOCALAPPDATA")
            .map(PathBuf::from)
            .unwrap_or_else(|| env::current_dir().unwrap_or_else(|_| PathBuf::from(".")));
        base.join("Darwin").join("logs")
    }

    fn begin_job(&mut self) {
        if self.job_state == JobState::Running {
            return;
        }
        let Some(device) = self.selected_device().cloned() else {
            self.fail_before_start("No connected drive is selected.");
            return;
        };
        if !device.verified_ipod && !self.manual_confirm {
            self.fail_before_start(
                "This drive is not identified as an iPod. Confirm it manually before using it.",
            );
            return;
        }

        let package = PathBuf::from(self.package_dir.trim());
        let script = package.join("Install-Darwin.ps1");
        let repo = PathBuf::from(self.repo_root.trim());
        if !script.is_file() {
            self.fail_before_start(&format!("Build helper not found: {}", script.display()));
            return;
        }
        if !repo.join("start").is_file() {
            self.fail_before_start(&format!(
                "NanoApps checkout not found. Expected a 'start' file in: {}",
                repo.display()
            ));
            return;
        }
        if self.app_only && !Self::resident_is_verified(&device) {
            self.fail_before_start("App-only mode requires Library/DarwinResident.active. Build and flash the matching firmware, then boot the iPod once.");
            return;
        }
        if !self.app_only && !matches!(self.firmware_revision.as_str(), "2012" | "2015") {
            self.fail_before_start("Choose the correct iPod firmware revision (2012 or 2015) in Settings before installing.");
            return;
        }

        let log_dir = Self::log_dir();
        if let Err(error) = fs::create_dir_all(&log_dir) {
            self.fail_before_start(&format!("Could not create the log directory: {error}"));
            return;
        }
        let stamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_millis();
        let log_path = log_dir.join(format!("session-{stamp}.log"));
        let mut file = match OpenOptions::new().create(true).append(true).open(&log_path) {
            Ok(file) => file,
            Err(error) => {
                self.fail_before_start(&format!("Could not create session log: {error}"));
                return;
            }
        };
        self.log_lines.clear();
        let banner = format!(
            "Darwin session\nTarget: {} ({})\nNanoApps checkout: {}\nInstaller: {}\nMode: {}\nFirmware revision: {}\nStarted: unix-seconds={}\n------------------------------------------------------------\n",
            device.root(), device.label, repo.display(), script.display(),
            if self.app_only { "App-only" } else { "Firmware + app" },
            if self.app_only { "already installed" } else { &self.firmware_revision }, stamp
        );
        let _ = file.write_all(banner.as_bytes());

        let mut command = Command::new("powershell.exe");
        command
            .arg("-NoLogo")
            .arg("-NoProfile")
            .arg("-ExecutionPolicy")
            .arg("Bypass")
            .arg("-File")
            .arg(&script)
            .arg("-Drive")
            .arg(device.letter.to_string())
            .arg("-RepoRoot")
            .arg(&repo);
        if self.app_only {
            command.arg("-AppOnly");
        } else {
            command.arg("-Firmware").arg(&self.firmware_revision);
        }
        command.stdout(Stdio::piped()).stderr(Stdio::piped());

        match command.spawn() {
            Ok(mut child) => {
                let (tx, rx) = mpsc::channel();
                let stdout_thread = child
                    .stdout
                    .take()
                    .map(|stdout| stream_pipe(stdout, "OUT", tx.clone()));
                let stderr_thread = child
                    .stderr
                    .take()
                    .map(|stderr| stream_pipe(stderr, "ERR", tx.clone()));
                let finish_tx = tx.clone();
                thread::spawn(move || {
                    supervise_child(&mut child, stdout_thread, stderr_thread, finish_tx)
                });

                self.worker_rx = Some(rx);
                self.log_file = Some(file);
                self.log_path = Some(log_path.clone());
                self.job_state = JobState::Running;
                self.progress = 0.04;
                self.phase = "Starting PowerShell build helper".to_owned();
                self.started_at = Some(Instant::now());
                self.crash_message = None;
                self.disconnect_warned = false;
                self.page = Page::Overview;
                self.push_log(format!(
                    "Started build + install for {} using {}.",
                    device.root(),
                    script.display()
                ));
                self.push_log(format!("Session log: {}", log_path.display()));
            }
            Err(error) => {
                self.fail_before_start(&format!("Could not start powershell.exe: {error}"));
            }
        }
    }

    fn fail_before_start(&mut self, message: &str) {
        self.log_file = None;
        self.log_path = None;
        self.log_lines.clear();
        self.job_state = JobState::Failed;
        self.phase = "Could not start".to_owned();
        self.progress = 0.0;
        self.crash_message = Some(message.to_owned());
        self.push_log(format!("ERROR: {message}"));
        self.failed_count = self.failed_count.saturating_add(1);
    }

    fn push_log(&mut self, line: impl Into<String>) {
        let elapsed = self
            .started_at
            .map(|start| start.elapsed().as_secs())
            .unwrap_or_else(|| self.app_started.elapsed().as_secs());
        let line = format!("[+{elapsed:>5}s] {}", line.into());
        if self.log_lines.len() >= LOG_LIMIT {
            self.log_lines.pop_front();
        }
        self.log_lines.push_back(line.clone());
        if let Some(file) = self.log_file.as_mut() {
            let _ = writeln!(file, "{line}");
            let _ = file.flush();
        }
    }

    fn process_worker_messages(&mut self) {
        let mut pending = Vec::new();
        if let Some(receiver) = self.worker_rx.as_ref() {
            while let Ok(message) = receiver.try_recv() {
                pending.push(message);
            }
        }
        for message in pending {
            match message {
                WorkerMessage::Output { stream, line } => {
                    self.update_progress_from_line(&line);
                    self.push_log(format!("{stream}: {line}"));
                }
                WorkerMessage::Finished { code, error } => {
                    self.worker_rx = None;
                    match (code, error) {
                        (Some(0), None) => {
                            self.job_state = JobState::Complete;
                            self.progress = 1.0;
                            self.phase = "Installed successfully".to_owned();
                            self.completed_count = self.completed_count.saturating_add(1);
                            self.push_log("SUCCESS: launcher build and copy completed. Safely eject the iPod before disconnecting it.");
                        }
                        (exit_code, wait_error) => {
                            let details = if let Some(error) = wait_error {
                                format!("The build process ended unexpectedly: {error}")
                            } else {
                                format!(
                                    "The build helper exited with code {}.",
                                    exit_code
                                        .map(|v| v.to_string())
                                        .unwrap_or_else(|| "unknown".to_owned())
                                )
                            };
                            self.job_state = JobState::Failed;
                            self.phase = "Build failed / process crashed".to_owned();
                            self.crash_message = Some(details.clone());
                            self.failed_count = self.failed_count.saturating_add(1);
                            self.push_log(format!("CRASH / FAILURE: {details}"));
                            self.push_log(
                                "The full session log is available from the Copy Log button.",
                            );
                        }
                    }
                    self.log_file = None;
                }
            }
        }
    }

    fn update_progress_from_line(&mut self, line: &str) {
        let lower = line.to_ascii_lowercase();
        if lower.contains("darwin: applying the darwin app")
            || lower.contains("darwin: applying the darwin app, app catalog")
        {
            self.phase = "Updating launcher source and resident boot bridge".to_owned();
            self.progress = self.progress.max(0.14);
        } else if lower.contains("darwin: verifying python modules")
            || lower.contains("darwin: checking wsl package manager")
        {
            self.phase = "Checking WSL build dependencies".to_owned();
            self.progress = self.progress.max(0.22);
        } else if lower.contains("darwin: building and packaging")
            || lower.contains("darwin_resume: home package")
        {
            self.phase = "Building or reusing Darwin home package".to_owned();
            self.progress = self.progress.max(0.48);
        } else if lower.contains("darwin: building matching resident firmware")
            || lower.contains("darwin_resume: firmware")
        {
            self.phase = "Building or reusing matching firmware".to_owned();
            self.progress = self.progress.max(0.68);
        } else if lower.contains("darwin: installing the app")
            || lower.contains("darwin_stage_app=installed")
        {
            self.phase = "Installing Darwin app without replacing other apps".to_owned();
            self.progress = self.progress.max(0.88);
        } else if lower.contains("wallpaper sync complete") || lower.contains("darwin_success=1") {
            self.phase = "Finishing app and wallpaper sync".to_owned();
            self.progress = self.progress.max(0.97);
        } else if lower.contains("checking/applying the launcher patch") {
            self.phase = "Checking and applying launcher patch".to_owned();
            self.progress = self.progress.max(0.12);
        } else if lower.contains("installing/checking build dependencies") {
            self.phase = "Preparing WSL build dependencies".to_owned();
            self.progress = self.progress.max(0.28);
        } else if lower.contains("building and packaging the home launcher") {
            self.phase = "Building and packaging launcher".to_owned();
            self.progress = self.progress.max(0.52);
        } else if lower.contains("copying launcher package") {
            self.phase = "Copying launcher onto iPod".to_owned();
            self.progress = self.progress.max(0.88);
        } else if lower.contains("done. safely eject") {
            self.phase = "Finishing installation".to_owned();
            self.progress = self.progress.max(0.97);
        }

        // Respect explicit percentage output from future build steps, if present.
        if let Some(percent) = extract_percent(&line) {
            self.progress = self.progress.max((percent as f32 / 100.0).clamp(0.0, 0.99));
        }
    }

    fn copy_log(&mut self, ctx: &egui::Context) {
        let memory_copy = || {
            self.log_lines
                .iter()
                .cloned()
                .collect::<Vec<_>>()
                .join("\n")
        };
        let content = self
            .log_path
            .as_ref()
            .and_then(|path| fs::read_to_string(path).ok())
            .unwrap_or_else(memory_copy);
        ctx.copy_text(content);
        self.copied_at = Some(Instant::now());
    }

    fn open_log_folder(&mut self) {
        let target = self
            .log_path
            .as_ref()
            .and_then(|path| path.parent())
            .or_else(|| self.log_path.as_deref());
        if let Some(path) = target {
            let _ = Command::new("explorer.exe").arg(path).spawn();
        }
    }

    fn elapsed_label(&self) -> String {
        self.started_at
            .map(|start| format_duration(start.elapsed()))
            .unwrap_or_else(|| "—".to_owned())
    }

    fn top_bar(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.horizontal(|ui| {
                ui.label(
                    RichText::new("🐈")
                        .size(25.0)
                        .color(Color32::from_rgb(242, 140, 40))
                        .strong(),
                );
                ui.vertical(|ui| {
                    ui.label(RichText::new("DARWIN").size(17.0).strong().color(TEXT));
                    ui.label(
                        RichText::new(format!("IPOD MANAGER  ·  v{VERSION}"))
                            .size(9.5)
                            .color(MUTED)
                            .strong(),
                    );
                });
            });
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if ui
                    .add(
                        egui::Button::new("⚙  Settings")
                            .fill(PANEL_SOFT)
                            .stroke(Stroke::new(1.0, BORDER)),
                    )
                    .clicked()
                {
                    self.page = Page::Settings;
                }
                status_chip(ui, "LIVE DEVICE MONITOR", GREEN);
            });
        });
    }

    fn nav_bar(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            nav_button(ui, &mut self.page, Page::Overview, "▦  Overview");
            nav_button(ui, &mut self.page, Page::Apps, "▣  iPod Apps");
            nav_button(ui, &mut self.page, Page::Diagnostics, "✓  PC Check");
            nav_button(
                ui,
                &mut self.page,
                Page::Activity,
                &format!("≋  Activity  {}", self.log_lines.len()),
            );
            nav_button(ui, &mut self.page, Page::Settings, "⚙  Configuration");
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let label = format!("LAST SCAN  {}s AGO", self.last_scan.elapsed().as_secs());
                ui.label(RichText::new(label).size(9.0).color(MUTED));
            });
        });
        ui.add(egui::Separator::default().spacing(2.0).shrink(0.0));
    }

    fn stat_cards(&self, ui: &mut egui::Ui) {
        let ipods = self.devices.iter().filter(|d| d.verified_ipod).count();
        let removable = self.devices.iter().filter(|d| d.removable).count();
        ui.columns(4, |columns| {
            stat_card(
                &mut columns[0],
                "IPODS IDENTIFIED",
                &ipods.to_string(),
                "Drive markers / volume label",
                CYAN,
            );
            stat_card(
                &mut columns[1],
                "REMOVABLE DRIVES",
                &removable.to_string(),
                "Available USB volumes",
                MUTED,
            );
            stat_card(
                &mut columns[2],
                "COMPLETED BUILDS",
                &self.completed_count.to_string(),
                "This app session",
                GREEN,
            );
            stat_card(
                &mut columns[3],
                "FAILED / CRASHED",
                &self.failed_count.to_string(),
                "Requires attention",
                if self.failed_count > 0 { RED } else { MUTED },
            );
        });
    }

    fn hero(&mut self, ui: &mut egui::Ui) {
        card(ui, |ui| {
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.add_space(4.0);
                    ui.label(RichText::new("BUILD. DEPLOY.\nGET BACK TO LISTENING.").size(27.0).strong().color(TEXT));
                    ui.add_space(7.0);
                    ui.label(RichText::new("A native Windows companion for building and updating Darwin on your iPod.").size(12.0).color(MUTED));
                    ui.add_space(13.0);
                    let found = self.devices.iter().any(|device| device.verified_ipod);
                    if found {
                        status_chip(ui, "IPOD DETECTED", GREEN);
                    } else if !self.devices.is_empty() {
                        status_chip(ui, "USB DRIVE FOUND · VERIFY DEVICE", AMBER);
                    } else {
                        status_chip(ui, "WAITING FOR IPOD CONNECTION", MUTED);
                    }
                    ui.add_space(12.0);
                    ui.horizontal(|ui| {
                        let build_label = if self.job_state == JobState::Running { "BUILD IN PROGRESS…" } else { "▶  BUILD & INSTALL" };
                        let build = egui::Button::new(RichText::new(build_label).size(12.0).strong().color(Color32::from_rgb(8, 22, 27)))
                            .fill(if self.can_start() { CYAN_BRIGHT } else { Color32::from_rgb(62, 86, 93) })
                            .stroke(Stroke::NONE);
                        if ui.add_enabled(self.can_start(), build).clicked() {
                            self.begin_job();
                        }
                        if ui.add(egui::Button::new("⟳  Rescan").fill(PANEL_SOFT).stroke(Stroke::new(1.0, BORDER))).clicked() {
                            self.scan_devices();
                            self.push_log("Manual device rescan requested.");
                        }
                    });
                });
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    draw_ipod_art(ui);
                });
            });
        });
    }

    fn device_section(&mut self, ui: &mut egui::Ui) {
        section_header(
            ui,
            "CONNECTED DEVICES",
            "Auto-detected from Windows mounted volumes",
        );
        card(ui, |ui| {
            if self.devices.is_empty() {
                ui.horizontal(|ui| {
                    ui.label(RichText::new("◎").size(34.0).color(MUTED));
                    ui.vertical(|ui| {
                        ui.label(RichText::new("No iPod volume detected").size(15.0).strong());
                        ui.label(RichText::new("Connect the iPod in disk mode. It should appear as a drive in File Explorer.").size(11.0).color(MUTED));
                    });
                });
            } else {
                for device in self.devices.clone() {
                    let selected = self.selected_drive == Some(device.letter);
                    let border = if selected { CYAN } else { BORDER };
                    Frame::new()
                        .fill(if selected {
                            Color32::from_rgb(19, 39, 45)
                        } else {
                            PANEL_SOFT
                        })
                        .stroke(Stroke::new(if selected { 1.5 } else { 1.0 }, border))
                        .corner_radius(CornerRadius::same(13))
                        .inner_margin(Margin::same(12))
                        .show(ui, |ui| {
                            ui.horizontal(|ui| {
                                ui.label(RichText::new("▣").size(25.0).color(CYAN));
                                ui.vertical(|ui| {
                                    let title = format!("{}:  {}", device.letter, device.label);
                                    ui.label(RichText::new(title).size(13.0).strong().color(TEXT));
                                    let kind = if device.verified_ipod {
                                        "iPod marker detected"
                                    } else if device.removable {
                                        "Removable drive · not confirmed as iPod"
                                    } else {
                                        "Fixed volume · iPod marker detected"
                                    };
                                    ui.label(
                                        RichText::new(format!(
                                            "{}  ·  {}",
                                            kind, device.filesystem
                                        ))
                                        .size(10.0)
                                        .color(if device.verified_ipod { GREEN } else { AMBER }),
                                    );
                                });
                                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                    if ui
                                        .selectable_label(
                                            selected,
                                            if selected { "SELECTED" } else { "SELECT" },
                                        )
                                        .clicked()
                                    {
                                        self.selected_drive = Some(device.letter);
                                        self.manual_confirm = false;
                                        self.app_only = Self::resident_is_verified(&device);
                                    }
                                });
                            });
                            ui.add_space(7.0);
                            mini_storage_bar(ui, device.used_fraction());
                            ui.horizontal(|ui| {
                                ui.label(
                                    RichText::new(format!("{:.1} GB total", device.total_gb()))
                                        .size(9.5)
                                        .color(MUTED),
                                );
                                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                    ui.label(
                                        RichText::new(format!("{:.1} GB free", device.free_gb()))
                                            .size(9.5)
                                            .color(MUTED),
                                    );
                                });
                            });
                        });
                    ui.add_space(7.0);
                }
            }

            if let Some(device) = self.selected_device().cloned() {
                if !device.verified_ipod {
                    ui.add_space(5.0);
                    ui.checkbox(
                        &mut self.manual_confirm,
                        format!(
                            "I confirm {} is my iPod and I want to install to it.",
                            device.root()
                        ),
                    );
                    ui.label(RichText::new("Only confirm this when the selected drive is your iPod. The helper extracts the launcher into its Apps folder.").size(9.5).color(AMBER));
                }
            }
        });
    }

    fn progress_section(&self, ui: &mut egui::Ui) {
        section_header(
            ui,
            "BUILD & INSTALL PROGRESS",
            "PowerShell + WSL output is monitored in real time",
        );
        card(ui, |ui| {
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.label(RichText::new(&self.phase).size(15.0).strong().color(TEXT));
                    ui.label(
                        RichText::new(if self.job_state == JobState::Running {
                            "The build helper is active. Keep the iPod connected."
                        } else if self.job_state == JobState::Complete {
                            "Launcher package copied. Safely eject the device before unplugging."
                        } else if self.job_state == JobState::Failed {
                            "A failure was detected. Review or copy the session log below."
                        } else {
                            "Choose a connected iPod, then start Build & Install."
                        })
                        .size(10.5)
                        .color(MUTED),
                    );
                });
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    let pct = (self.progress * 100.0).round() as u32;
                    ui.label(
                        RichText::new(format!("{pct:02}%"))
                            .size(24.0)
                            .strong()
                            .color(if self.job_state == JobState::Failed {
                                RED
                            } else {
                                CYAN_BRIGHT
                            }),
                    );
                });
            });
            ui.add_space(13.0);
            modern_progress_bar(ui, self.progress, self.job_state == JobState::Running);
            ui.add_space(8.0);
            ui.horizontal(|ui| {
                ui.label(
                    RichText::new(if self.job_state == JobState::Running {
                        "●  PROCESS RUNNING"
                    } else if self.job_state == JobState::Complete {
                        "✓  SUCCESS"
                    } else if self.job_state == JobState::Failed {
                        "!  ATTENTION REQUIRED"
                    } else {
                        "○  STANDING BY"
                    })
                    .size(9.0)
                    .strong()
                    .color(match self.job_state {
                        JobState::Running | JobState::Complete => GREEN,
                        JobState::Failed => RED,
                        JobState::Idle => MUTED,
                    }),
                );
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    ui.label(
                        RichText::new(format!("ELAPSED  {}", self.elapsed_label()))
                            .size(9.0)
                            .color(MUTED),
                    );
                });
            });
        });
    }

    fn log_preview(&mut self, ui: &mut egui::Ui, compact: bool, ctx: &egui::Context) {
        ui.horizontal(|ui| {
            section_header(
                ui,
                if compact {
                    "LIVE OUTPUT"
                } else {
                    "SESSION ACTIVITY LOG"
                },
                "Captured stdout + stderr",
            );
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if ui
                    .button(
                        if self
                            .copied_at
                            .map(|t| t.elapsed() < Duration::from_secs(2))
                            .unwrap_or(false)
                        {
                            "✓ Copied"
                        } else {
                            "▣ Copy Log"
                        },
                    )
                    .clicked()
                {
                    self.copy_log(ctx);
                }
                if ui.button("↗ Open log folder").clicked() {
                    self.open_log_folder();
                }
            });
        });
        card(ui, |ui| {
            let max_rows = if compact { 8 } else { 35 };
            egui::ScrollArea::vertical()
                .max_height(if compact { 180.0 } else { 510.0 })
                .stick_to_bottom(true)
                .show(ui, |ui| {
                    let start = self.log_lines.len().saturating_sub(max_rows);
                    for line in self.log_lines.iter().skip(start) {
                        let color = if line.contains("CRASH") || line.contains("ERROR") {
                            RED
                        } else if line.contains("WARNING") {
                            AMBER
                        } else if line.contains("SUCCESS") {
                            GREEN
                        } else if line.contains("ERR:") {
                            Color32::from_rgb(235, 160, 139)
                        } else {
                            MUTED
                        };
                        ui.label(RichText::new(line).monospace().size(9.5).color(color));
                    }
                    if self.log_lines.is_empty() {
                        ui.label(
                            RichText::new(
                                "No activity yet. Start a build to see live output here.",
                            )
                            .size(11.0)
                            .color(MUTED),
                        );
                    }
                });
        });
    }

    fn device_apps(&self) -> Vec<DeviceApp> {
        let Some(device) = self.selected_device() else {
            return Vec::new();
        };
        let apps_root = PathBuf::from(device.root()).join("Apps");
        let mut apps = Vec::new();
        let Ok(entries) = fs::read_dir(apps_root) else {
            return apps;
        };
        for entry in entries.flatten() {
            let path = entry.path();
            if !path.is_dir() {
                continue;
            }
            let folder = entry.file_name().to_string_lossy().into_owned();
            if !folder.to_ascii_lowercase().ends_with(".nanoapp") {
                continue;
            }
            let plist = fs::read_to_string(path.join("Info.plist")).unwrap_or_default();
            let name = plist_xml_value(&plist, "CFBundleName")
                .unwrap_or_else(|| folder.trim_end_matches(".nanoapp").to_owned());
            let executable = plist_xml_value(&plist, "CFBundleExecutable").unwrap_or_default();
            let bundle_id = plist_xml_value(&plist, "CFBundleIdentifier").unwrap_or_default();
            apps.push(DeviceApp {
                name,
                executable,
                bundle_id,
                folder,
            });
        }
        apps.sort_by(|a, b| {
            a.name
                .to_ascii_lowercase()
                .cmp(&b.name.to_ascii_lowercase())
        });
        apps
    }

    fn device_apps_page(&self, ui: &mut egui::Ui) {
        section_header(ui, "INSTALLED IPOD APPS", "Read directly from every .nanoapp folder on the device, including apps missing from the resident registry");
        let Some(device) = self.selected_device() else {
            card(ui, |ui| {
                ui.label(
                    RichText::new("Connect an iPod to inspect its installed apps.").color(MUTED),
                );
            });
            return;
        };
        let root = PathBuf::from(device.root());
        let apps_root = root.join("Apps");
        let apps = self.device_apps();
        let homeboot = apps_root.join(".homeboot").is_file();
        let resident = Self::resident_is_verified(device);
        let darwin_booted = Self::darwin_boot_is_verified(device);
        ui.columns(4, |columns| {
            stat_card(
                &mut columns[0],
                "APP PACKAGES",
                &apps.len().to_string(),
                "Found in /Apps",
                CYAN,
            );
            let darwin_found = apps
                .iter()
                .any(|a| a.folder.to_ascii_lowercase().starts_with("darwin"));
            stat_card(
                &mut columns[1],
                "DARWIN APP",
                if darwin_found { "Present" } else { "Missing" },
                "Home launcher package",
                if darwin_found { GREEN } else { AMBER },
            );
            stat_card(
                &mut columns[2],
                "BOOT MARKER",
                if homeboot { "Present" } else { "Missing" },
                "Apps/.homeboot",
                if homeboot { GREEN } else { AMBER },
            );
            stat_card(
                &mut columns[3],
                "RESIDENT",
                if resident { "Verified" } else { "Not verified" },
                "Library/DarwinResident.active",
                if resident { GREEN } else { AMBER },
            );
        });
        ui.add_space(6.0);
        card(ui, |ui| {
            ui.horizontal(|ui| {
                ui.label(
                    RichText::new("DARWIN AUTO-BOOT")
                        .size(9.5)
                        .strong()
                        .color(MUTED),
                );
                ui.with_layout(Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(
                        RichText::new(if darwin_booted {
                            "Darwin launched successfully"
                        } else if resident {
                            "Resident active; waiting for Darwin launch"
                        } else {
                            "Firmware proof not present"
                        })
                        .strong()
                        .color(if darwin_booted { GREEN } else { AMBER }),
                    );
                });
            });
            ui.label(RichText::new("Library/DarwinBoot.active is written by Darwin itself only after the .homeboot launch enters the app.").size(10.0).color(MUTED));
        });
        ui.add_space(12.0);
        if !apps.is_empty() {
            card(ui, |ui| {
                ui.label(RichText::new("Darwin's catalog is built from the actual Apps folder. The native Home Screen registry is merged for launch support, so a package remains visible even if its registry entry is missing.").size(10.5).color(MUTED));
            });
            ui.add_space(8.0);
        }
        if !resident {
            card(ui, |ui| {
                ui.label(
                    RichText::new("Darwin's resident firmware has not confirmed a boot yet.")
                        .strong()
                        .color(AMBER),
                );
                ui.label(RichText::new("The .homeboot marker alone cannot launch Darwin. Install the matching firmware IPSW with Apple Devices/iTunes using Shift + Check for Update, then boot the iPod once. Do not choose Restore.").size(10.5).color(TEXT));
            });
            ui.add_space(10.0);
        }
        section_header(
            ui,
            "APP CATALOG",
            "App name, executable and bundle identity are read from Info.plist",
        );
        card(ui, |ui| {
            if apps.is_empty() {
                ui.label(RichText::new("No .nanoapp folders found in /Apps.").color(AMBER));
            } else {
                for app in apps {
                    ui.horizontal(|ui| {
                        let glyph = icon_glyph(&app.executable, &app.name);
                        Frame::new()
                            .fill(Color32::from_rgb(30, 43, 53))
                            .corner_radius(CornerRadius::same(10))
                            .inner_margin(Margin::same(9))
                            .show(ui, |ui| {
                                ui.label(
                                    RichText::new(glyph).size(18.0).strong().color(CYAN_BRIGHT),
                                );
                            });
                        ui.vertical(|ui| {
                            ui.label(RichText::new(&app.name).strong().color(TEXT));
                            ui.label(
                                RichText::new(format!(
                                    "{}  ·  {}",
                                    if app.executable.is_empty() {
                                        "executable unknown"
                                    } else {
                                        &app.executable
                                    },
                                    app.folder
                                ))
                                .size(9.0)
                                .color(MUTED),
                            );
                            if !app.bundle_id.is_empty() {
                                ui.label(RichText::new(&app.bundle_id).size(8.5).color(MUTED));
                            }
                        });
                    });
                    ui.add(egui::Separator::default().spacing(5.0));
                }
            }
        });
    }

    fn diagnostics_page(&mut self, ui: &mut egui::Ui) {
        section_header(
            ui,
            "PC + IPOD PREFLIGHT",
            "Read-only checks for Windows, WSL, NanoApps, build dependencies and device stages",
        );
        card(ui, |ui| {
            ui.horizontal(|ui| {
                if ui.button("Run full checks").clicked() {
                    self.diagnostic_report = self.run_preflight();
                }
                if ui.button("Open NanoApps folder").clicked() {
                    let _ = Command::new("explorer.exe").arg(&self.repo_root).spawn();
                }
            });
            ui.label(
                RichText::new(
                    "Checks do not install packages, alter the device or rebuild firmware.",
                )
                .size(10.0)
                .color(MUTED),
            );
        });
        ui.add_space(10.0);
        card(ui, |ui| {
            ui.label(
                RichText::new("DIAGNOSTIC REPORT")
                    .size(9.5)
                    .strong()
                    .color(MUTED),
            );
            ui.add(
                egui::TextEdit::multiline(&mut self.diagnostic_report)
                    .font(egui::TextStyle::Monospace)
                    .desired_rows(22)
                    .desired_width(f32::INFINITY)
                    .interactive(false),
            );
            if ui.button("Copy report").clicked() {
                ui.ctx().copy_text(self.diagnostic_report.clone());
            }
        });
    }

    fn run_preflight(&self) -> String {
        let mut report = String::from("DARWIN PREFLIGHT\n================\n");
        let mut ok_count = 0usize;
        let mut missing_count = 0usize;
        // An empty label appends `detail` as-is (headings and notes), so the
        // report is only written through this closure while it is alive.
        let mut add = |label: &str, ok: bool, detail: &str| {
            if label.is_empty() {
                report.push_str(detail);
                return;
            }
            if ok {
                ok_count += 1;
            } else {
                missing_count += 1;
            }
            report.push_str(&format!(
                "[{}] {} — {}\n",
                if ok { "OK" } else { "MISSING" },
                label,
                detail
            ));
        };
        let repo = PathBuf::from(self.repo_root.trim());
        let installer = PathBuf::from(self.package_dir.trim()).join("Install-Darwin.ps1");
        add(
            "NanoApps checkout",
            repo.join("start").is_file(),
            &repo.display().to_string(),
        );
        add(
            "Darwin installer",
            installer.is_file(),
            &installer.display().to_string(),
        );
        add(
            "Windows PowerShell",
            Command::new("powershell.exe")
                .arg("-NoProfile")
                .arg("-Command")
                .arg("$PSVersionTable.PSVersion.ToString()")
                .output()
                .map(|o| o.status.success())
                .unwrap_or(false),
            "powershell.exe",
        );
        add(
            "WSL",
            Command::new("wsl.exe")
                .arg("--status")
                .output()
                .map(|o| o.status.success())
                .unwrap_or(false),
            "wsl.exe --status",
        );
        let distro_output = Command::new("wsl.exe").args(["--list", "--quiet"]).output();
        let distro_present = distro_output
            .as_ref()
            .map(|o| {
                o.status.success()
                    && !String::from_utf8_lossy(&o.stdout)
                        .replace('\0', "")
                        .trim()
                        .is_empty()
            })
            .unwrap_or(false);
        add(
            "WSL Linux distribution",
            distro_present,
            "wsl.exe --list --quiet",
        );
        if let Some(device) = self.selected_device() {
            let root = PathBuf::from(device.root());
            add("iPod Apps", root.join("Apps").is_dir(), "Apps/");
            add("iPod Data", root.join("Data").is_dir(), "Data/");
            add("iPod iOS", root.join("iOS").is_dir(), "iOS/");
            add("iPod Library", root.join("Library").is_dir(), "Library/");
            let installed_apps = self.device_apps();
            let darwin_installed = installed_apps
                .iter()
                .any(|app| app.folder.to_ascii_lowercase().starts_with("darwin"));
            add(
                "Darwin app package",
                darwin_installed,
                "A Darwin*.nanoapp folder under Apps/",
            );
            add(
                "Darwin home-boot marker",
                root.join("Apps/.homeboot").is_file(),
                "Apps/.homeboot",
            );
            add(
                "Resident boot proof",
                Self::resident_is_verified(device),
                "Library/DarwinResident.active appears after patched firmware runs",
            );
            add(
                "Darwin home launch proof",
                Self::darwin_boot_is_verified(device),
                "Library/DarwinBoot.active appears after Darwin launches from .homeboot",
            );
            let wallpaper_dir = root.join("Data/Home/Wallpapers");
            let wallpaper_count = fs::read_dir(&wallpaper_dir)
                .map(|entries| {
                    entries
                        .flatten()
                        .filter(|entry| {
                            entry
                                .path()
                                .extension()
                                .map(|ext| ext.eq_ignore_ascii_case("bmp"))
                                .unwrap_or(false)
                        })
                        .count()
                })
                .unwrap_or(0);
            add(
                "Darwin wallpapers",
                wallpaper_count >= 4,
                &format!("{wallpaper_count} of 4 wallpaper bitmaps present"),
            );
        } else {
            add("", true, "[WAIT] No iPod selected.\n");
        }
        add(
            "",
            true,
            "\nWINDOWS BUILD REQUIREMENTS\n-------------------------\n",
        );
        let cargo_available = Command::new("cargo.exe")
            .arg("--version")
            .output()
            .map(|o| o.status.success())
            .unwrap_or(false);
        add(
            "Windows Cargo (manager rebuild only)",
            cargo_available,
            "cargo.exe",
        );
        let vswhere =
            env::var("ProgramFiles(x86)").unwrap_or_else(|_| "C:\\Program Files (x86)".to_owned());
        let vswhere_path =
            PathBuf::from(vswhere).join("Microsoft Visual Studio\\Installer\\vswhere.exe");
        let msvc_available = vswhere_path.is_file()
            && Command::new(&vswhere_path)
                .args([
                    "-latest",
                    "-products",
                    "*",
                    "-requires",
                    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                    "-property",
                    "installationPath",
                ])
                .output()
                .map(|o| {
                    o.status.success() && !String::from_utf8_lossy(&o.stdout).trim().is_empty()
                })
                .unwrap_or(false);
        add(
            "Visual C++ Build Tools (manager rebuild only)",
            msvc_available,
            &vswhere_path.display().to_string(),
        );

        report.push_str("\nWSL BUILD REQUIREMENTS\n----------------------\n");
        if let Some(repo_wsl) = windows_path_to_wsl(&self.repo_root) {
            let escaped = repo_wsl.replace('\'', "'\\''");
            let command = format!(
                r#"
if [ -f "$HOME/.cargo/env" ]; then . "$HOME/.cargo/env"; fi
REPO='{}'
check_bin() {{
  if command -v "$1" >/dev/null 2>&1; then echo "[OK] $1"; else echo "[MISSING] $1"; fi
}}
check_bin git
check_bin make
check_bin arm-none-eabi-gcc
check_bin cargo
if [ -x "$REPO/.venv/bin/python" ] && "$REPO/.venv/bin/python" -c 'from PIL import Image; import elftools' >/dev/null 2>&1; then
  echo '[OK] NanoApps Python venv + Pillow + pyelftools'
else
  echo '[MISSING] NanoApps Python venv / Pillow / pyelftools (installer provisions these)'
fi
if [ -f "$REPO/build/packages/home.zip" ]; then echo '[READY] cached Darwin home package'; else echo '[WAIT] Darwin home package will be built'; fi
RUSTUP="$HOME/.cargo/bin/rustup"
if [ ! -x "$RUSTUP" ]; then RUSTUP="$(command -v rustup || true)"; fi
if [ -n "$RUSTUP" ] && "$RUSTUP" target list --installed 2>/dev/null | grep -qx thumbv6m-none-eabi; then
  echo '[OK] Rust target thumbv6m-none-eabi'
else
  echo '[MISSING] Rust target thumbv6m-none-eabi (required only for firmware rebuild)'
fi
if command -v dpkg >/dev/null 2>&1 && [ -z "$(dpkg --audit 2>/dev/null)" ]; then
  echo '[OK] Ubuntu package database'
else
  echo '[CHECK] Ubuntu package configuration may need repair'
fi
"#,
                escaped
            );
            match Command::new("wsl.exe")
                .args(["--exec", "bash", "-lc", command.as_str()])
                .output()
            {
                Ok(output) => {
                    report.push_str(&String::from_utf8_lossy(&output.stdout));
                    if !output.stderr.is_empty() {
                        report.push_str(&String::from_utf8_lossy(&output.stderr));
                    }
                }
                Err(error) => {
                    report.push_str(&format!("[MISSING] Could not run WSL checks: {error}\n"))
                }
            }
        } else {
            report.push_str(
                "[MISSING] NanoApps path cannot be converted to WSL /mnt/<drive> form.\n",
            );
        }
        report.push_str(&format!("\nWindows/device checks: {ok_count} OK, {missing_count} missing. WSL dependency statuses are listed above.\n"));
        report
    }

    fn settings_page(&mut self, ui: &mut egui::Ui) {
        section_header(
            ui,
            "DARWIN CONFIGURATION",
            "Choose the NanoApps source and the exact iPod hardware revision",
        );
        card(ui, |ui| {
            ui.label(
                RichText::new("NANOAPPS SOURCE CHECKOUT")
                    .size(9.5)
                    .strong()
                    .color(MUTED),
            );
            ui.horizontal(|ui| {
                ui.add(
                    egui::TextEdit::singleline(&mut self.repo_root)
                        .desired_width(ui.available_width() - 112.0),
                );
                if ui.button("Browse…").clicked() {
                    if let Some(path) = rfd::FileDialog::new()
                        .set_title("Select NanoApps source root (contains start)")
                        .pick_folder()
                    {
                        self.repo_root = path.to_string_lossy().into_owned();
                    }
                }
            });
            ui.label(RichText::new("Expected file: <checkout>\\start. Dependencies are provisioned by the upstream build system inside WSL.").size(10.0).color(MUTED));
            ui.add_space(12.0);
            ui.horizontal(|ui| {
                ui.label(
                    RichText::new("IPOD FIRMWARE REVISION")
                        .size(9.5)
                        .strong()
                        .color(MUTED),
                );
                egui::ComboBox::from_id_salt("darwin_firmware_revision")
                    .selected_text(if self.firmware_revision.is_empty() {
                        "Select revision"
                    } else {
                        &self.firmware_revision
                    })
                    .show_ui(ui, |ui| {
                        ui.selectable_value(
                            &mut self.firmware_revision,
                            "2012".to_owned(),
                            "2012 hardware",
                        );
                        ui.selectable_value(
                            &mut self.firmware_revision,
                            "2015".to_owned(),
                            "2015 hardware",
                        );
                    });
            });
            ui.horizontal(|ui| {
                ui.label(RichText::new("UPDATE MODE").size(9.5).strong().color(MUTED));
                ui.selectable_value(&mut self.app_only, false, "Firmware + app");
                let ready = self
                    .selected_device()
                    .map(Self::resident_is_verified)
                    .unwrap_or(false);
                ui.add_enabled_ui(ready, |ui| {
                    ui.selectable_value(&mut self.app_only, true, "App-only / resume");
                });
            });
            if self.app_only {
                ui.label(RichText::new("App-only skips firmware. It is enabled only after the matching resident firmware has actually booted on this iPod.").size(10.0).color(GREEN));
            } else {
                ui.label(RichText::new("Firmware + app builds the matching IPSW and installs Darwin. The IPSW is never flashed automatically.").size(10.0).color(AMBER));
            }
            ui.label(RichText::new("Do not guess. Select the revision matching the physical iPod. Darwin builds a matching IPSW but never flashes it.").size(10.0).color(AMBER));
            ui.add_space(12.0);
            let script = PathBuf::from(self.package_dir.trim()).join("Install-Darwin.ps1");
            let repo = PathBuf::from(self.repo_root.trim()).join("start");
            validation_line(
                ui,
                "Darwin installer",
                script.is_file(),
                &script.display().to_string(),
            );
            validation_line(
                ui,
                "NanoApps source",
                repo.is_file(),
                &repo.display().to_string(),
            );
        });

        ui.add_space(14.0);
        section_header(
            ui,
            "DEVICE SAFETY",
            "Backups, app-preserving install, and manual firmware approval",
        );
        card(ui, |ui| {
            ui.label(RichText::new("• Darwin identifies mounted iPods using iPod_Control, Apps and volume markers; unverified drives require manual confirmation.").size(11.0).color(TEXT));
            ui.label(RichText::new("• The updater uses NanoApps' merge installer and backs up files it changes. Unrelated app packages are retained.").size(11.0).color(TEXT));
            ui.label(RichText::new("• A matching firmware image is built and copied to Downloads\\Darwin-Output. You must install it yourself with Apple Devices/iTunes.").size(11.0).color(TEXT));
            ui.label(RichText::new("• Cargo fetches Rust dependencies automatically. WSL/Ubuntu must be installed; its build dependencies are installed by the NanoApps build script.").size(11.0).color(TEXT));
            ui.label(RichText::new("• For app-only updates after the resident firmware is installed, run Install-Darwin.ps1 with -AppOnly.").size(11.0).color(TEXT));
        });
    }
}

impl eframe::App for DarwinManager {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.process_worker_messages();
        if self.last_scan.elapsed() >= Duration::from_secs(3) {
            self.scan_devices();
        }

        egui::CentralPanel::default()
            .frame(Frame::new().fill(BG).inner_margin(Margin::same(22)))
            .show(ctx, |ui| {
                egui::ScrollArea::vertical()
                    .auto_shrink([false, false])
                    .show(ui, |ui| {
                        self.top_bar(ui);
                        ui.add_space(14.0);
                        self.nav_bar(ui);
                        if let Some(message) = self.crash_message.clone() {
                            ui.add_space(8.0);
                            Frame::new()
                                .fill(Color32::from_rgb(49, 25, 29))
                                .stroke(Stroke::new(1.0, RED))
                                .corner_radius(CornerRadius::same(12))
                                .inner_margin(Margin::same(12))
                                .show(ui, |ui| {
                                    ui.horizontal(|ui| {
                                        ui.label(
                                            RichText::new("⚠  PROCESS FAILURE").strong().color(RED),
                                        );
                                        ui.label(RichText::new(message).size(10.5).color(TEXT));
                                        ui.with_layout(
                                            Layout::right_to_left(Align::Center),
                                            |ui| {
                                                if ui.button("Dismiss").clicked() {
                                                    self.crash_message = None;
                                                }
                                                if ui.button("▣  Copy Log").clicked() {
                                                    self.copy_log(ctx);
                                                }
                                            },
                                        );
                                    });
                                });
                        }
                        ui.add_space(14.0);
                        match self.page {
                            Page::Overview => {
                                self.stat_cards(ui);
                                ui.add_space(14.0);
                                self.hero(ui);
                                ui.add_space(14.0);
                                self.device_section(ui);
                                ui.add_space(14.0);
                                self.progress_section(ui);
                                ui.add_space(14.0);
                                self.log_preview(ui, true, ctx);
                            }
                            Page::Apps => self.device_apps_page(ui),
                            Page::Diagnostics => self.diagnostics_page(ui),
                            Page::Activity => self.log_preview(ui, false, ctx),
                            Page::Settings => self.settings_page(ui),
                        }
                        ui.add_space(8.0);
                        ui.horizontal(|ui| {
                            ui.label(
                                RichText::new("DARWIN  /  LOCAL DEVICE TOOL")
                                    .size(8.5)
                                    .color(Color32::from_rgb(91, 108, 118)),
                            );
                            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                ui.label(
                                    RichText::new("Firmware build only  ·  Manual IPSW install")
                                        .size(8.5)
                                        .color(Color32::from_rgb(91, 108, 118)),
                                );
                            });
                        });
                    });
            });

        if self.job_state == JobState::Running {
            ctx.request_repaint_after(Duration::from_millis(220));
        } else {
            ctx.request_repaint_after(Duration::from_millis(900));
        }
    }
}

fn plist_xml_value(plist: &str, key: &str) -> Option<String> {
    let key_tag = format!("<key>{key}</key>");
    let start = plist.find(&key_tag)? + key_tag.len();
    let rest = &plist[start..];
    let open = rest.find("<string>")? + "<string>".len();
    let value = &rest[open..];
    let end = value.find("</string>")?;
    Some(
        value[..end]
            .replace("&amp;", "&")
            .replace("&lt;", "<")
            .replace("&gt;", ">"),
    )
}

fn icon_glyph(executable: &str, name: &str) -> &'static str {
    let id = format!("{} {}", executable, name).to_ascii_lowercase();
    if id.contains("minecraft") || id.contains("voxel") {
        "▰"
    } else if id.contains("connect4") || id.contains("connect four") {
        "⊞"
    } else if id.contains("music") {
        "♫"
    } else if id.contains("photo") || id.contains("camera") {
        "◉"
    } else if id.contains("file") {
        "▤"
    } else if id.contains("game") || id.contains("arcade") {
        "✦"
    } else if id.contains("setting") {
        "⚙"
    } else {
        "◇"
    }
}

fn windows_path_to_wsl(path: &str) -> Option<String> {
    let path = path.trim().replace('\\', "/");
    let (drive, tail) = path.split_once(':')?;
    if drive.len() != 1 {
        return None;
    }
    Some(format!("/mnt/{}{}", drive.to_ascii_lowercase(), tail))
}

fn card(ui: &mut egui::Ui, content: impl FnOnce(&mut egui::Ui)) {
    Frame::new()
        .fill(PANEL)
        .stroke(Stroke::new(1.0, BORDER))
        .corner_radius(CornerRadius::same(16))
        .inner_margin(Margin::same(16))
        .show(ui, content);
}

fn section_header(ui: &mut egui::Ui, title: &str, subtitle: &str) {
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.label(RichText::new(title).size(10.5).strong().color(TEXT));
            ui.label(RichText::new(subtitle).size(9.0).color(MUTED));
        });
    });
    ui.add_space(7.0);
}

fn status_chip(ui: &mut egui::Ui, label: &str, color: Color32) {
    Frame::new()
        .fill(Color32::from_rgba_unmultiplied(
            color.r(),
            color.g(),
            color.b(),
            24,
        ))
        .stroke(Stroke::new(
            1.0,
            Color32::from_rgba_unmultiplied(color.r(), color.g(), color.b(), 110),
        ))
        .corner_radius(CornerRadius::same(30))
        .inner_margin(Margin::symmetric(10, 5))
        .show(ui, |ui| {
            ui.label(RichText::new(label).size(8.5).strong().color(color));
        });
}

fn stat_card(ui: &mut egui::Ui, title: &str, value: &str, caption: &str, accent: Color32) {
    Frame::new()
        .fill(PANEL)
        .stroke(Stroke::new(1.0, BORDER))
        .corner_radius(CornerRadius::same(13))
        .inner_margin(Margin::same(12))
        .show(ui, |ui| {
            ui.set_min_height(77.0);
            ui.horizontal(|ui| {
                ui.label(RichText::new("●").size(9.0).color(accent));
                ui.label(RichText::new(title).size(8.5).strong().color(MUTED));
            });
            ui.label(RichText::new(value).size(25.0).strong().color(TEXT));
            ui.label(RichText::new(caption).size(8.5).color(MUTED));
        });
}

fn nav_button(ui: &mut egui::Ui, selected_page: &mut Page, page: Page, label: &str) {
    let selected = *selected_page == page;
    let color = if selected { CYAN_BRIGHT } else { MUTED };
    let button = egui::Button::new(RichText::new(label).size(10.5).strong().color(color))
        .fill(if selected {
            Color32::from_rgb(21, 45, 51)
        } else {
            Color32::TRANSPARENT
        })
        .stroke(if selected {
            Stroke::new(1.0, Color32::from_rgb(48, 106, 114))
        } else {
            Stroke::NONE
        });
    if ui.add(button).clicked() {
        *selected_page = page;
    }
}

fn modern_progress_bar(ui: &mut egui::Ui, progress: f32, animated: bool) {
    let width = ui.available_width();
    let (rect, _) = ui.allocate_exact_size(Vec2::new(width, 17.0), egui::Sense::hover());
    let painter = ui.painter();
    painter.rect_filled(rect, CornerRadius::same(9), Color32::from_rgb(34, 46, 54));
    let fraction = progress.clamp(0.0, 1.0);
    if fraction > 0.0 {
        let mut fill = rect;
        fill.max.x = rect.min.x + rect.width() * fraction;
        painter.rect_filled(fill, CornerRadius::same(9), Color32::from_rgb(54, 160, 174));
        let bright_width = (fill.width() * 0.38).min(110.0);
        let shine = egui::Rect::from_min_max(
            egui::pos2(
                (fill.max.x - bright_width).max(fill.min.x),
                fill.min.y + 2.0,
            ),
            egui::pos2(fill.max.x - 2.0, fill.max.y - 2.0),
        );
        if shine.width() > 0.0 {
            painter.rect_filled(
                shine,
                CornerRadius::same(7),
                Color32::from_rgb(97, 213, 220),
            );
        }
        if animated {
            // A traveling highlight gives the filled portion a subtle motion cue
            // while the actual percentage remains tied to detected build stages.
            if fill.width() > 22.0 {
                let phase = ((ui.input(|input| input.time) as f32) * 0.62).fract();
                let glint_width = 22.0_f32.min(fill.width());
                let max_start = (fill.max.x - glint_width).max(fill.min.x);
                let glint_x = fill.min.x + (max_start - fill.min.x) * phase;
                let glint = egui::Rect::from_min_size(
                    egui::pos2(glint_x, fill.min.y + 2.0),
                    Vec2::new(glint_width, fill.height() - 4.0),
                );
                painter.rect_filled(
                    glint,
                    CornerRadius::same(7),
                    Color32::from_rgb(138, 232, 235),
                );
            }
            painter.circle_filled(
                egui::pos2(fill.max.x - 5.0, rect.center().y),
                5.0,
                CYAN_BRIGHT,
            );
        }
    }
}

fn mini_storage_bar(ui: &mut egui::Ui, fraction: f32) {
    let (rect, _) =
        ui.allocate_exact_size(Vec2::new(ui.available_width(), 5.0), egui::Sense::hover());
    ui.painter()
        .rect_filled(rect, CornerRadius::same(3), Color32::from_rgb(39, 51, 59));
    let mut fill = rect;
    fill.max.x = rect.min.x + rect.width() * fraction.clamp(0.0, 1.0);
    ui.painter().rect_filled(fill, CornerRadius::same(3), CYAN);
}

fn draw_ipod_art(ui: &mut egui::Ui) {
    let (rect, _) = ui.allocate_exact_size(Vec2::new(220.0, 184.0), egui::Sense::hover());
    let painter = ui.painter();
    let center = rect.center();
    painter.circle_filled(
        center,
        82.0,
        Color32::from_rgba_unmultiplied(65, 191, 201, 18),
    );
    painter.circle_stroke(
        center,
        72.0,
        Stroke::new(1.0, Color32::from_rgba_unmultiplied(94, 212, 219, 70)),
    );
    let device = egui::Rect::from_center_size(center, Vec2::new(76.0, 145.0));
    painter.rect_filled(
        device.translate(Vec2::new(0.0, 5.0)),
        CornerRadius::same(19),
        Color32::from_rgb(4, 8, 12),
    );
    painter.rect_filled(
        device,
        CornerRadius::same(19),
        Color32::from_rgb(62, 77, 85),
    );
    let inner = device.shrink(3.0);
    painter.rect_filled(inner, CornerRadius::same(17), Color32::from_rgb(18, 28, 34));
    let screen = egui::Rect::from_min_max(
        egui::pos2(inner.min.x + 7.0, inner.min.y + 9.0),
        egui::pos2(inner.max.x - 7.0, inner.min.y + 76.0),
    );
    painter.rect_filled(screen, CornerRadius::same(8), Color32::from_rgb(9, 34, 42));
    painter.circle_filled(
        egui::pos2(center.x, inner.min.y + 100.0),
        22.0,
        Color32::from_rgb(31, 43, 49),
    );
    painter.circle_stroke(
        egui::pos2(center.x, inner.min.y + 100.0),
        20.0,
        Stroke::new(2.0, Color32::from_rgb(82, 112, 119)),
    );
    painter.circle_filled(
        egui::pos2(center.x, inner.min.y + 100.0),
        6.0,
        Color32::from_rgb(70, 191, 201),
    );
    painter.text(
        screen.center(),
        egui::Align2::CENTER_CENTER,
        "NANO",
        egui::FontId::proportional(11.0),
        CYAN_BRIGHT,
    );
    painter.text(
        egui::pos2(rect.center().x, rect.max.y - 3.0),
        egui::Align2::CENTER_BOTTOM,
        "GLASS LAUNCHER",
        egui::FontId::proportional(8.0),
        MUTED,
    );
}

fn validation_line(ui: &mut egui::Ui, label: &str, valid: bool, detail: &str) {
    ui.horizontal(|ui| {
        ui.label(
            RichText::new(if valid { "✓" } else { "!" })
                .strong()
                .color(if valid { GREEN } else { AMBER }),
        );
        ui.label(RichText::new(label).strong().size(10.5).color(TEXT));
        ui.label(RichText::new(detail).size(9.5).color(MUTED));
    });
}

fn discover_package_dir() -> Option<PathBuf> {
    let mut candidates = Vec::new();
    if let Ok(exe) = env::current_exe() {
        if let Some(parent) = exe.parent() {
            for ancestor in parent.ancestors() {
                candidates.push(ancestor.join("launcher"));
                candidates.push(ancestor.join("launcher-package"));
                candidates.push(ancestor.to_path_buf());
            }
        }
    }
    if let Some(user) = env::var_os("USERPROFILE") {
        candidates.push(
            PathBuf::from(user)
                .join("Downloads")
                .join("Darwin")
                .join("launcher"),
        );
    }
    candidates
        .into_iter()
        .find(|path| path.join("Install-Darwin.ps1").is_file())
}

fn extract_percent(line: &str) -> Option<u8> {
    let bytes = line.as_bytes();
    for index in 1..bytes.len() {
        if bytes[index] == b'%' {
            let mut start = index;
            while start > 0 && bytes[start - 1].is_ascii_digit() {
                start -= 1;
            }
            if start < index {
                if let Ok(value) = line[start..index].parse::<u8>() {
                    if value <= 100 {
                        return Some(value);
                    }
                }
            }
        }
    }
    None
}

fn format_duration(duration: Duration) -> String {
    let total = duration.as_secs();
    format!("{:02}:{:02}", total / 60, total % 60)
}

fn stream_pipe<R: std::io::Read + Send + 'static>(
    reader: R,
    stream: &'static str,
    tx: Sender<WorkerMessage>,
) -> thread::JoinHandle<()> {
    thread::spawn(move || {
        let mut reader = BufReader::new(reader);
        let mut bytes = Vec::new();
        loop {
            bytes.clear();
            match reader.read_until(b'\n', &mut bytes) {
                Ok(0) => break,
                Ok(_) => {
                    // PowerShell 5.1 may emit text using the active Windows code page.
                    // Lossy UTF-8 decoding preserves readable ASCII build output instead
                    // of terminating the log reader on a non-UTF8 byte.
                    let clean = String::from_utf8_lossy(&bytes)
                        .trim_end_matches(['\r', '\n'])
                        .to_owned();
                    if tx
                        .send(WorkerMessage::Output {
                            stream,
                            line: clean,
                        })
                        .is_err()
                    {
                        break;
                    }
                }
                Err(error) => {
                    let _ = tx.send(WorkerMessage::Output {
                        stream,
                        line: format!("[log reader error: {error}]"),
                    });
                    break;
                }
            }
        }
    })
}

fn supervise_child(
    child: &mut Child,
    stdout_thread: Option<thread::JoinHandle<()>>,
    stderr_thread: Option<thread::JoinHandle<()>>,
    tx: Sender<WorkerMessage>,
) {
    let result = child.wait();
    if let Some(handle) = stdout_thread {
        let _ = handle.join();
    }
    if let Some(handle) = stderr_thread {
        let _ = handle.join();
    }
    match result {
        Ok(status) => {
            let _ = tx.send(WorkerMessage::Finished {
                code: status.code(),
                error: None,
            });
        }
        Err(error) => {
            let _ = tx.send(WorkerMessage::Finished {
                code: None,
                error: Some(error.to_string()),
            });
        }
    }
}

#[cfg(windows)]
fn detect_devices() -> Vec<Device> {
    use windows_sys::Win32::Storage::FileSystem::{
        GetDiskFreeSpaceExW, GetDriveTypeW, GetLogicalDrives, GetVolumeInformationW,
    };

    let mask = unsafe { GetLogicalDrives() };
    let mut devices = Vec::new();
    for index in 0..26u32 {
        if mask & (1 << index) == 0 {
            continue;
        }
        let letter = char::from(b'A' + index as u8);
        let root = format!("{letter}:\\");
        let wide: Vec<u16> = root.encode_utf16().chain(std::iter::once(0)).collect();
        let drive_type = unsafe { GetDriveTypeW(wide.as_ptr()) };
        let removable = drive_type == 2;
        if !removable && drive_type != 3 {
            continue;
        }

        let mut label_buf = [0u16; 261];
        let mut fs_buf = [0u16; 261];
        let info_ok = unsafe {
            GetVolumeInformationW(
                wide.as_ptr(),
                label_buf.as_mut_ptr(),
                label_buf.len() as u32,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                fs_buf.as_mut_ptr(),
                fs_buf.len() as u32,
            ) != 0
        };
        let label = if info_ok {
            String::from_utf16_lossy(
                &label_buf[..label_buf
                    .iter()
                    .position(|v| *v == 0)
                    .unwrap_or(label_buf.len())],
            )
        } else {
            "Removable volume".to_owned()
        };
        let filesystem = if info_ok {
            String::from_utf16_lossy(
                &fs_buf[..fs_buf.iter().position(|v| *v == 0).unwrap_or(fs_buf.len())],
            )
        } else {
            "Unknown filesystem".to_owned()
        };

        let root_path = Path::new(&root);
        let control_marker = root_path.join("iPod_Control").is_dir();
        let apps_marker = root_path.join("Apps").is_dir();
        let label_marker = label.to_ascii_lowercase().contains("ipod");
        let verified_ipod = control_marker || label_marker;
        // Include removable media for manual selection, and fixed drives only when
        // the iPod_Control folder or volume label provides a positive marker.
        if !removable && !verified_ipod {
            continue;
        }
        let (mut free, mut total, mut total_free) = (0u64, 0u64, 0u64);
        unsafe {
            let _ = GetDiskFreeSpaceExW(wide.as_ptr(), &mut free, &mut total, &mut total_free);
        }
        let display_label = if label.is_empty() {
            if verified_ipod {
                "iPod".to_owned()
            } else if apps_marker {
                "Removable drive with Apps folder".to_owned()
            } else {
                "Removable drive".to_owned()
            }
        } else {
            label
        };
        devices.push(Device {
            letter,
            label: display_label,
            filesystem,
            total_bytes: total,
            free_bytes: free,
            removable,
            verified_ipod,
        });
    }
    devices.sort_by_key(|device| (!device.verified_ipod, device.letter));
    devices
}

#[cfg(not(windows))]
fn detect_devices() -> Vec<Device> {
    Vec::new()
}

fn main() -> eframe::Result {
    let rgba = image::load_from_memory(include_bytes!("../assets/darwin-cat.png"))
        .expect("Darwin application icon must be a valid PNG")
        .resize_exact(64, 64, image::imageops::FilterType::Lanczos3)
        .to_rgba8();
    let icon = std::sync::Arc::new(egui::IconData {
        rgba: rgba.into_raw(),
        width: 64,
        height: 64,
    });
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_title(APP_NAME)
            .with_icon(icon)
            .with_inner_size([1380.0, 980.0])
            .with_min_inner_size([1020.0, 760.0]),
        ..Default::default()
    };
    eframe::run_native(
        APP_NAME,
        options,
        Box::new(|cc| Ok(Box::new(DarwinManager::new(cc)))),
    )
}
