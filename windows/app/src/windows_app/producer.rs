use anyhow::{bail, Result};
use windows::core::{w, Error};
use windows::Win32::Storage::FileSystem::{
    CreateFileW, WriteFile, FILE_FLAGS_AND_ATTRIBUTES, FILE_GENERIC_WRITE, FILE_SHARE_MODE,
    OPEN_EXISTING,
};
use windows::Win32::System::IO::DeviceIoControl;

use super::OwnedHandle;
use crate::render::PACKET_BYTES;

const CLEAR: u32 = 0x22A000;
const QUEUE_STATUS: u32 = 0x22A004;

pub struct QueueStatus {
    pub queued: i32,
    pub target: u32,
    pub readers: u32,
}

pub struct Producer(OwnedHandle);

impl Producer {
    pub fn open() -> Result<Self> {
        let handle = unsafe {
            CreateFileW(
                w!(r"\\.\RadioMicProducer"),
                FILE_GENERIC_WRITE,
                FILE_SHARE_MODE(0),
                None,
                OPEN_EXISTING,
                FILE_FLAGS_AND_ATTRIBUTES(0),
                None,
            )?
        };
        let producer = Self(OwnedHandle(handle));
        producer.clear()?;
        Ok(producer)
    }

    pub fn clear(&self) -> Result<()> {
        self.control(CLEAR, &mut [])
    }

    pub fn status(&self) -> Result<QueueStatus> {
        let mut bytes = [0u8; 12];
        self.control(QUEUE_STATUS, &mut bytes)?;
        let queued = i32::from_le_bytes(bytes[..4].try_into().unwrap());
        let target = u32::from_le_bytes(bytes[4..8].try_into().unwrap());
        let readers = u32::from_le_bytes(bytes[8..].try_into().unwrap());
        if target == 0 || target > 4_800 {
            bail!("Invalid queue target from RadioMic driver");
        }
        Ok(QueueStatus {
            queued,
            target,
            readers,
        })
    }

    fn control(&self, code: u32, buffer: &mut [u8]) -> Result<()> {
        let mut received = 0;
        let output = (!buffer.is_empty()).then_some(buffer.as_mut_ptr().cast());
        unsafe {
            DeviceIoControl(
                self.0 .0,
                code,
                None,
                0,
                output,
                buffer.len() as u32,
                Some(&mut received),
                None,
            )
            .ok()?;
        }
        if received as usize != buffer.len() {
            bail!("Incomplete reply from RadioMic driver");
        }
        Ok(())
    }

    pub fn prime(&self, frames: usize) -> Result<()> {
        let silence = [0u8; PACKET_BYTES];
        for remaining in (0..frames).step_by(PACKET_BYTES / 2) {
            self.write(&silence[..((frames - remaining) * 2).min(PACKET_BYTES)])?;
        }
        Ok(())
    }

    pub fn write(&self, bytes: &[u8]) -> Result<()> {
        let mut written = 0;
        let ok = unsafe {
            WriteFile(
                self.0 .0,
                Some(bytes.as_ptr().cast()),
                bytes.len() as u32,
                Some(&mut written),
                None,
            )
        };
        if !ok.as_bool() {
            return Err(Error::from_win32().into());
        }
        if written as usize != bytes.len() {
            bail!("Incomplete audio write to RadioMic driver");
        }
        Ok(())
    }
}

impl Drop for Producer {
    fn drop(&mut self) {
        let _ = self.clear();
    }
}
