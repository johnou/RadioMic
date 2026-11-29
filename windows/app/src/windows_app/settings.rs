use std::mem::{size_of, size_of_val};

use windows::core::{w, HSTRING};
use windows::Win32::Foundation::{ERROR_SUCCESS, WIN32_ERROR};
use windows::Win32::System::Registry::{
    RegGetValueW, RegSetKeyValueW, HKEY_CURRENT_USER, REG_DWORD, REG_SZ, RRF_RT_REG_DWORD,
    RRF_RT_REG_SZ,
};

use super::wide;
use crate::render::Tuning;

const KEY: &HSTRING = w!(r"Software\RadioMic");

#[derive(Clone, Default)]
pub struct Settings {
    pub endpoint: Option<String>,
    pub tuning: Tuning,
}

impl Settings {
    pub fn read() -> Self {
        let mut tuning = Tuning::default();
        if let Some(raw) = read_dword(w!("ClickEnabled")) {
            tuning.click = raw != 0;
        }
        if let Some(raw) = read_dword(w!("ThresholdDBFS")) {
            tuning.threshold_dbfs = raw as i32;
        }
        if let Some(raw) = read_dword(w!("ReleaseMS")) {
            tuning.release_ms = raw;
        }
        tuning.clamp();
        Self {
            endpoint: read_endpoint(),
            tuning,
        }
    }

    pub fn write(&self) -> bool {
        let endpoint = wide(self.endpoint.as_deref().unwrap_or(""));
        let values = [
            (w!("ClickEnabled"), self.tuning.click.into()),
            (w!("ThresholdDBFS"), self.tuning.threshold_dbfs as u32),
            (w!("ReleaseMS"), self.tuning.release_ms),
        ];
        let mut success = unsafe {
            RegSetKeyValueW(
                HKEY_CURRENT_USER,
                KEY,
                w!("InputEndpoint"),
                REG_SZ.0,
                Some(endpoint.as_ptr().cast()),
                size_of_val(endpoint.as_slice()) as u32,
            ) == ERROR_SUCCESS
        };
        for (name, raw) in values {
            success &= write_dword(name, raw) == ERROR_SUCCESS;
        }
        success
    }
}

fn read_endpoint() -> Option<String> {
    let mut bytes = 0u32;
    unsafe {
        let status = RegGetValueW(
            HKEY_CURRENT_USER,
            KEY,
            w!("InputEndpoint"),
            RRF_RT_REG_SZ,
            None,
            None,
            Some(&mut bytes),
        );
        if status != ERROR_SUCCESS || !(2..=16_384).contains(&bytes) || bytes & 1 != 0 {
            return None;
        }
        let mut value = vec![0u16; bytes as usize / 2];
        let status = RegGetValueW(
            HKEY_CURRENT_USER,
            KEY,
            w!("InputEndpoint"),
            RRF_RT_REG_SZ,
            None,
            Some(value.as_mut_ptr().cast()),
            Some(&mut bytes),
        );
        if status != ERROR_SUCCESS {
            return None;
        }
        let end = value.iter().position(|&ch| ch == 0)?;
        (end > 0)
            .then(|| String::from_utf16(&value[..end]).ok())
            .flatten()
    }
}

fn read_dword(name: &HSTRING) -> Option<u32> {
    let mut bytes = size_of::<u32>() as u32;
    let mut raw = 0u32;
    let status = unsafe {
        RegGetValueW(
            HKEY_CURRENT_USER,
            KEY,
            name,
            RRF_RT_REG_DWORD,
            None,
            Some((&mut raw as *mut u32).cast()),
            Some(&mut bytes),
        )
    };
    (status == ERROR_SUCCESS).then_some(raw)
}

fn write_dword(name: &HSTRING, raw: u32) -> WIN32_ERROR {
    unsafe {
        RegSetKeyValueW(
            HKEY_CURRENT_USER,
            KEY,
            name,
            REG_DWORD.0,
            Some((&raw as *const u32).cast()),
            size_of::<u32>() as u32,
        )
    }
}
