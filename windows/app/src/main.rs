#![cfg_attr(all(windows, not(test)), windows_subsystem = "windows")]

#[cfg(any(windows, test))]
mod audio;
#[cfg(any(windows, test))]
mod input_device;
#[cfg(any(windows, test))]
mod render;
#[cfg(windows)]
mod windows_app;

#[cfg(windows)]
fn main() {
    windows_app::run();
}

#[cfg(not(windows))]
fn main() {
    eprintln!("RadioMic requires Windows 11.");
}
