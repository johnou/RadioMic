mod capture;
mod producer;
mod settings;
mod tray;
mod worker;

use windows::core::{w, PCWSTR};
use windows::Win32::Foundation::{CloseHandle, GetLastError, ERROR_ALREADY_EXISTS, HANDLE};
use windows::Win32::System::Threading::{CreateEventW, CreateMutexW, SetEvent};
use windows::Win32::UI::WindowsAndMessaging::{MessageBoxW, MB_ICONERROR, MB_OK};

pub(super) fn run() {
    if let Err(error) = run_once() {
        let message = wide(&format!("RadioMic could not start.\n\n{error:#}"));
        unsafe {
            MessageBoxW(
                None,
                PCWSTR(message.as_ptr()),
                w!("RadioMic"),
                MB_OK | MB_ICONERROR,
            )
        };
    }
}

fn run_once() -> anyhow::Result<()> {
    let (_instance, already_running) = unsafe {
        let instance = OwnedHandle(CreateMutexW(None, false, w!(r"Local\RadioMic.Tray"))?);
        (instance, GetLastError() == ERROR_ALREADY_EXISTS)
    };
    if !already_running {
        tray::run()?;
    }
    Ok(())
}

fn wide(value: &str) -> Vec<u16> {
    value.encode_utf16().chain(std::iter::once(0)).collect()
}

struct OwnedHandle(HANDLE);

impl Drop for OwnedHandle {
    fn drop(&mut self) {
        unsafe { CloseHandle(self.0) };
    }
}

struct Event(OwnedHandle);

impl Event {
    fn new() -> windows::core::Result<Self> {
        unsafe { CreateEventW(None, false, false, None) }.map(|handle| Self(OwnedHandle(handle)))
    }

    fn raw(&self) -> HANDLE {
        self.0 .0
    }

    fn signal(&self) {
        unsafe { SetEvent(self.raw()) };
    }
}
