use std::cell::{Cell, RefCell};
use std::mem::{self, size_of};

use anyhow::{Context, Result};
use windows::core::{w, Error, PCWSTR};
use windows::Win32::Foundation::{HANDLE, HINSTANCE, HWND, LPARAM, LRESULT, POINT, WPARAM};
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::System::Power::{
    RegisterSuspendResumeNotification, UnregisterSuspendResumeNotification,
    DEVICE_NOTIFY_WINDOW_HANDLE, HPOWERNOTIFY,
};
use windows::Win32::System::RemoteDesktop::{
    WTSRegisterSessionNotification, WTSUnRegisterSessionNotification, NOTIFY_FOR_THIS_SESSION,
};
use windows::Win32::UI::Shell::{
    ShellExecuteW, Shell_NotifyIconGetRect, Shell_NotifyIconW, NIF_ICON, NIF_MESSAGE, NIF_SHOWTIP,
    NIF_TIP, NIM_ADD, NIM_DELETE, NIM_MODIFY, NIM_SETFOCUS, NIM_SETVERSION, NINF_KEY, NIN_SELECT,
    NOTIFYICONDATAW, NOTIFYICONIDENTIFIER, NOTIFYICON_VERSION_4,
};
use windows::Win32::UI::WindowsAndMessaging::*;

use super::settings::Settings;
use super::wide;
use super::worker::{Command, Snapshot, Status, Worker};
use crate::render::Tuning;

const TRAY_MESSAGE: u32 = WM_APP + 1;
const KEY_SELECT: u32 = NIN_SELECT | NINF_KEY;
const ICON_ID: u32 = 1;
const REFRESH_TIMER: usize = 1;

pub fn run() -> Result<()> {
    unsafe {
        let instance = GetModuleHandleW(None)?;
        let tray = Box::new(Tray::new(instance)?);
        let class_name = w!("RadioMic.TrayWindow");
        let class = WNDCLASSW {
            hInstance: instance,
            lpszClassName: class_name.into(),
            lpfnWndProc: Some(window_proc),
            ..Default::default()
        };
        if RegisterClassW(&class) == 0 {
            return Err(Error::from_win32()).context("Register RadioMic tray window");
        }
        let hwnd = CreateWindowExW(
            WS_EX_TOOLWINDOW,
            class_name,
            w!("RadioMic"),
            WINDOW_STYLE(0),
            0,
            0,
            0,
            0,
            None,
            None,
            instance,
            None,
        );
        if hwnd.0 == 0 {
            return Err(Error::from_win32()).context("Create RadioMic tray window");
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (&*tray as *const Tray) as isize);
        if SetTimer(hwnd, REFRESH_TIMER, 250, None) == 0 {
            let error = Error::from_win32();
            DestroyWindow(hwnd);
            return Err(error).context("Schedule RadioMic tray updates");
        }
        tray.refresh(hwnd);
        let mut message = MSG::default();
        let result = loop {
            match GetMessageW(&mut message, None, 0, 0).0 {
                0 => break Ok(()),
                -1 => break Err(Error::from_win32()).context("Read RadioMic tray messages"),
                _ => {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        };
        if IsWindow(hwnd).as_bool() {
            DestroyWindow(hwnd);
        }
        result
    }
}

struct Icon(HICON);

impl Icon {
    fn microphone(instance: HINSTANCE) -> windows::core::Result<Self> {
        let pixels = [
            b"................",
            b"......oooo......",
            b".....o####o.....",
            b".....o####o.....",
            b".....o####o.....",
            b"...o.o####o.o...",
            b"..o#oo####oo#o..",
            b"..o#oo####oo#o..",
            b"..o#o.oooo.o#o..",
            b"...o#o....o#o...",
            b"....oo####oo....",
            b".....oo##oo.....",
            b"......o##o......",
            b"....ooo##ooo....",
            b"....oooooooo....",
            b"................",
        ];
        let mut and = [0u8; 32];
        let mut xor = [0u8; 32];
        for (y, row) in pixels.iter().enumerate() {
            for (x, pixel) in row.iter().enumerate() {
                let index = y * 2 + x / 8;
                let bit = 0x80 >> (x % 8);
                if *pixel == b'.' {
                    and[index] |= bit;
                }
                if *pixel == b'o' {
                    xor[index] |= bit;
                }
            }
        }
        unsafe { CreateIcon(instance, 16, 16, 1, 1, and.as_ptr(), xor.as_ptr()) }.map(Self)
    }
}

impl Drop for Icon {
    fn drop(&mut self) {
        unsafe { DestroyIcon(self.0) };
    }
}

struct Tray {
    worker: Worker,
    settings: RefCell<Settings>,
    enabled: Cell<bool>,
    settings_saved: Cell<bool>,
    taskbar_created: u32,
    icon: Icon,
    added: Cell<bool>,
    update_tip: RefCell<String>,
    session_events: Cell<bool>,
    power_events: Cell<Option<HPOWERNOTIFY>>,
    menu_open: Cell<bool>,
}

impl Tray {
    fn new(instance: HINSTANCE) -> Result<Self> {
        let settings = Settings::read();
        Ok(Self {
            worker: Worker::spawn(settings.clone())?,
            settings: RefCell::new(settings),
            enabled: Cell::new(false),
            settings_saved: Cell::new(true),
            taskbar_created: unsafe { RegisterWindowMessageW(w!("TaskbarCreated")) },
            icon: Icon::microphone(instance)?,
            added: Cell::new(false),
            update_tip: RefCell::default(),
            session_events: Cell::new(false),
            power_events: Cell::new(None),
            menu_open: Cell::new(false),
        })
    }

    fn notification(&self, hwnd: HWND) -> NOTIFYICONDATAW {
        NOTIFYICONDATAW {
            cbSize: size_of::<NOTIFYICONDATAW>() as u32,
            hWnd: hwnd,
            uID: ICON_ID,
            ..Default::default()
        }
    }

    fn refresh(&self, hwnd: HWND) {
        if !self.session_events.get() {
            self.session_events.set(unsafe {
                WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION).as_bool()
            });
        }
        if self.power_events.get().is_none() {
            self.power_events.set(unsafe {
                RegisterSuspendResumeNotification(HANDLE(hwnd.0), DEVICE_NOTIFY_WINDOW_HANDLE.0)
                    .ok()
            });
        }
        let snapshot = self.worker.snapshot();
        let tip = format!("RadioMic · {}", snapshot.status.label());
        let already_added = self.added.get();
        if already_added && *self.update_tip.borrow() == tip {
            return;
        }
        let mut data = self.notification(hwnd);
        data.uFlags = NIF_TIP | NIF_SHOWTIP;
        for (slot, code) in data.szTip.iter_mut().take(127).zip(tip.encode_utf16()) {
            *slot = code;
        }
        unsafe {
            if already_added {
                self.added
                    .set(Shell_NotifyIconW(NIM_MODIFY, &data).as_bool());
            } else {
                data.uFlags |= NIF_ICON | NIF_MESSAGE;
                data.uCallbackMessage = TRAY_MESSAGE;
                data.hIcon = self.icon.0;
                self.added.set(Shell_NotifyIconW(NIM_ADD, &data).as_bool());
                if self.added.get() {
                    data.Anonymous.uVersion = NOTIFYICON_VERSION_4;
                    Shell_NotifyIconW(NIM_SETVERSION, &data);
                }
            }
        }
        if self.added.get() {
            *self.update_tip.borrow_mut() = tip;
        }
    }

    fn show_menu(&self, hwnd: HWND) {
        if self.menu_open.replace(true) {
            return;
        }
        let snapshot = self.worker.snapshot();
        let menu = {
            let settings = self.settings.borrow();
            build_menu(
                &snapshot,
                &settings,
                self.enabled.get(),
                self.settings_saved.get(),
            )
        };
        if let Ok((menu, actions)) = menu {
            let id = unsafe {
                let identifier = NOTIFYICONIDENTIFIER {
                    cbSize: size_of::<NOTIFYICONIDENTIFIER>() as u32,
                    hWnd: hwnd,
                    uID: ICON_ID,
                    ..Default::default()
                };
                let point = match Shell_NotifyIconGetRect(&identifier) {
                    Ok(rect) => POINT {
                        x: rect.left + (rect.right - rect.left) / 2,
                        y: rect.top,
                    },
                    Err(_) => {
                        let mut point = POINT::default();
                        GetCursorPos(&mut point);
                        point
                    }
                };
                SetForegroundWindow(hwnd);
                let id = TrackPopupMenu(
                    menu.0,
                    TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
                    point.x,
                    point.y,
                    0,
                    hwnd,
                    None,
                );
                PostMessageW(hwnd, WM_NULL, WPARAM(0), LPARAM(0));
                Shell_NotifyIconW(NIM_SETFOCUS, &self.notification(hwnd));
                id.0 as usize
            };
            if let Some(action) = id
                .checked_sub(1)
                .and_then(|index| actions.into_iter().nth(index))
            {
                self.act(hwnd, action);
            }
        }
        self.menu_open.set(false);
    }

    fn act(&self, hwnd: HWND, action: Action) {
        match action {
            Action::StartStop => {
                let enabled = !self.enabled.get();
                self.enabled.set(enabled);
                self.worker.send(Command::Enable(enabled));
            }
            Action::Retry => self.worker.send(Command::Retry),
            Action::Open(url) => unsafe {
                let url = wide(url);
                ShellExecuteW(
                    hwnd,
                    w!("open"),
                    PCWSTR(url.as_ptr()),
                    None,
                    None,
                    SW_SHOWNORMAL,
                );
            },
            Action::Quit => unsafe {
                PostMessageW(hwnd, WM_CLOSE, WPARAM(0), LPARAM(0));
            },
            change => {
                let mut settings = self.settings.borrow_mut();
                match change {
                    Action::Input(endpoint) => settings.endpoint = endpoint,
                    Action::Click => settings.tuning.click = !settings.tuning.click,
                    Action::Threshold(dbfs) => settings.tuning.threshold_dbfs = dbfs,
                    Action::Release(ms) => settings.tuning.release_ms = ms,
                    _ => unreachable!(),
                }
                self.settings_saved.set(settings.write());
                self.worker.send(Command::Settings(settings.clone()));
            }
        }
    }
}

unsafe extern "system" fn window_proc(
    hwnd: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    let pointer = GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *const Tray;
    let Some(tray) = pointer.as_ref() else {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    };
    match message {
        TRAY_MESSAGE => {
            if matches!(
                lparam.0 as u32 & 0xffff,
                NIN_SELECT | KEY_SELECT | WM_CONTEXTMENU | WM_RBUTTONUP
            ) {
                tray.show_menu(hwnd);
            }
        }
        WM_TIMER => tray.refresh(hwnd),
        WM_POWERBROADCAST => {
            match wparam.0 as u32 {
                PBT_APMSUSPEND => tray.worker.send(Command::Sleep(true)),
                PBT_APMRESUMEAUTOMATIC => tray.worker.send(Command::Sleep(false)),
                _ => (),
            }
            return LRESULT(1);
        }
        WM_WTSSESSION_CHANGE => match wparam.0 as u32 {
            WTS_CONSOLE_DISCONNECT | WTS_REMOTE_DISCONNECT | WTS_SESSION_LOGOFF => {
                tray.worker.send(Command::SessionActive(false));
            }
            WTS_CONSOLE_CONNECT | WTS_REMOTE_CONNECT | WTS_SESSION_LOGON => {
                tray.worker.send(Command::SessionActive(true));
            }
            _ => (),
        },
        WM_ENDSESSION if wparam.0 != 0 => tray.worker.send(Command::Shutdown),
        WM_DESTROY => {
            KillTimer(hwnd, REFRESH_TIMER);
            if tray.session_events.get() {
                WTSUnRegisterSessionNotification(hwnd);
            }
            if let Some(notification) = tray.power_events.get() {
                UnregisterSuspendResumeNotification(notification);
            }
            Shell_NotifyIconW(NIM_DELETE, &tray.notification(hwnd));
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            PostQuitMessage(0);
        }
        _ if message == tray.taskbar_created => {
            tray.added.set(false);
            tray.refresh(hwnd);
        }
        _ => return DefWindowProcW(hwnd, message, wparam, lparam),
    }
    LRESULT(0)
}

struct Menu(HMENU);

impl Menu {
    fn new() -> windows::core::Result<Self> {
        unsafe { CreatePopupMenu() }.map(Self)
    }

    fn append(&self, flags: MENU_ITEM_FLAGS, id: usize, text: &str) -> windows::core::Result<()> {
        let label = wide(text);
        unsafe { AppendMenuW(self.0, flags, id, PCWSTR(label.as_ptr())) }.ok()
    }

    fn label(&self, text: &str) -> windows::core::Result<()> {
        self.append(MF_STRING | MF_GRAYED, 0, text)
    }

    fn action(
        &self,
        actions: &mut Vec<Action>,
        label: &str,
        action: Action,
        checked: bool,
    ) -> windows::core::Result<()> {
        actions.push(action);
        let flags = MF_STRING | if checked { MF_CHECKED } else { MF_UNCHECKED };
        self.append(flags, actions.len(), label)
    }

    fn submenu(&self, label: &str, menu: Self) -> windows::core::Result<()> {
        self.append(MF_POPUP, menu.0 .0 as usize, label)?;
        mem::forget(menu);
        Ok(())
    }

    fn separator(&self) -> windows::core::Result<()> {
        self.append(MF_SEPARATOR, 0, "")
    }
}

impl Drop for Menu {
    fn drop(&mut self) {
        unsafe { DestroyMenu(self.0) };
    }
}

enum Action {
    StartStop,
    Input(Option<String>),
    Click,
    Threshold(i32),
    Release(u32),
    Retry,
    Open(&'static str),
    Quit,
}

fn build_menu(
    snapshot: &Snapshot,
    settings: &Settings,
    enabled: bool,
    saved: bool,
) -> windows::core::Result<(Menu, Vec<Action>)> {
    let menu = Menu::new()?;
    let mut actions = Vec::new();
    menu.label(snapshot.status.label())?;
    if let Some(name) = &snapshot.active_endpoint {
        menu.label(&name.replace('&', "&&"))?;
    }
    if snapshot.cable_missing {
        menu.action(
            &mut actions,
            "Get VB-CABLE from VB-Audio…",
            Action::Open("https://vb-audio.com/Cable/"),
            false,
        )?;
    }
    if !saved {
        menu.label("Could not save settings for next launch")?;
    }
    menu.action(
        &mut actions,
        if enabled { "&Stop" } else { "&Start" },
        Action::StartStop,
        false,
    )?;
    if enabled
        && !matches!(
            snapshot.status,
            Status::OnAir | Status::Sleeping | Status::SessionInactive
        )
    {
        menu.action(&mut actions, "&Retry connection", Action::Retry, false)?;
    }
    menu.separator()?;

    let inputs = Menu::new()?;
    inputs.action(
        &mut actions,
        "Windows default microphone",
        Action::Input(None),
        settings.endpoint.is_none(),
    )?;
    for endpoint in &snapshot.endpoints {
        let checked = settings.endpoint.as_deref() == Some(endpoint.id.as_str());
        let name = endpoint.name.replace('&', "&&");
        let label = if endpoint.automatic {
            name
        } else {
            format!("{name} (unclassified)")
        };
        inputs.action(
            &mut actions,
            &label,
            Action::Input(Some(endpoint.id.clone())),
            checked,
        )?;
    }
    if settings
        .endpoint
        .as_ref()
        .is_some_and(|id| !snapshot.endpoints.iter().any(|endpoint| endpoint.id == *id))
    {
        inputs.append(
            MF_STRING | MF_GRAYED | MF_CHECKED,
            0,
            "Selected microphone disconnected",
        )?;
    } else if snapshot.endpoints.is_empty() {
        inputs.label("No input microphones found")?;
    }
    menu.submenu("&Input microphone", inputs)?;
    menu.action(
        &mut actions,
        "End-of-talk &click",
        Action::Click,
        settings.tuning.click,
    )?;

    let sensitivity = Menu::new()?;
    let threshold = settings.tuning.threshold_dbfs;
    for (value, verb) in [
        (threshold - 1, "Detect quieter speech"),
        (threshold + 1, "Require louder speech"),
    ] {
        if Tuning::THRESHOLD_RANGE.contains(&value) {
            sensitivity.action(
                &mut actions,
                &format!("{verb} ({value} dBFS)"),
                Action::Threshold(value),
                false,
            )?;
        }
    }
    sensitivity.separator()?;
    for (label, value) in [("High", -52), ("Default", -42), ("Low", -32)] {
        sensitivity.action(
            &mut actions,
            &format!("{label} ({value} dBFS)"),
            Action::Threshold(value),
            value == threshold,
        )?;
    }
    menu.submenu(
        &format!("Detection &sensitivity ({threshold} dBFS)"),
        sensitivity,
    )?;

    let release = Menu::new()?;
    let ms = settings.tuning.release_ms;
    for (value, verb) in [(ms.saturating_sub(50), "Shorten"), (ms + 50, "Lengthen")] {
        if Tuning::RELEASE_RANGE.contains(&value) {
            release.action(
                &mut actions,
                &format!("{verb} ({value} ms)"),
                Action::Release(value),
                false,
            )?;
        }
    }
    release.separator()?;
    for (label, value) in [("Short", 250), ("Default", 450), ("Long", 750)] {
        release.action(
            &mut actions,
            &format!("{label} ({value} ms)"),
            Action::Release(value),
            ms == value,
        )?;
    }
    menu.submenu(&format!("Release &interval ({ms} ms)"), release)?;
    menu.separator()?;
    menu.action(
        &mut actions,
        "Microphone &privacy settings…",
        Action::Open("ms-settings:privacy-microphone"),
        false,
    )?;
    menu.action(&mut actions, "&Quit RadioMic", Action::Quit, false)?;
    Ok((menu, actions))
}
