use anyhow::{ensure, Result};
use windows::Win32::Media::Audio::*;
use windows::Win32::System::Com::CLSCTX_ALL;

use crate::render::{OUTPUT_RATE, PACKET_BYTES, PACKET_FRAMES};

pub struct Cable {
    client: IAudioClient,
    render: IAudioRenderClient,
    pub target_padding: u32,
}

impl Cable {
    pub fn open(device: &IMMDevice) -> Result<Self> {
        let format = WAVEFORMATEX {
            wFormatTag: 1, // WAVE_FORMAT_PCM
            nChannels: 2,
            nSamplesPerSec: OUTPUT_RATE,
            nAvgBytesPerSec: OUTPUT_RATE * 4,
            nBlockAlign: 4,
            wBitsPerSample: 16,
            cbSize: 0,
        };
        unsafe {
            let client: IAudioClient = device.Activate(CLSCTX_ALL, None)?;
            client.Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                1_000_000, // 100 ms of headroom for delayed capture callbacks
                0,
                &format,
                None,
            )?;
            let capacity = client.GetBufferSize()?;
            ensure!(
                capacity >= 2 * PACKET_FRAMES as u32,
                "VB-CABLE buffer too small"
            );
            let target_padding = (2 * PACKET_FRAMES as u32).min(capacity / 2);
            let render = client.GetService()?;
            client.Start()?;
            Ok(Self {
                client,
                render,
                target_padding,
            })
        }
    }

    pub fn padding(&self) -> Result<u32> {
        Ok(unsafe { self.client.GetCurrentPadding()? })
    }

    pub fn prime(&self, frames: usize) -> Result<()> {
        if frames > 0 {
            unsafe {
                self.render.GetBuffer(frames as u32)?;
                self.render
                    .ReleaseBuffer(frames as u32, AUDCLNT_BUFFERFLAGS_SILENT.0 as u32)?;
            }
        }
        Ok(())
    }

    pub fn clear(&self) -> Result<()> {
        unsafe {
            self.client.Stop()?;
            self.client.Reset()?;
            self.client.Start()?;
        }
        Ok(())
    }

    pub fn write(&self, mono: &[u8; PACKET_BYTES]) -> Result<()> {
        unsafe {
            let frames = PACKET_FRAMES as u32;
            let data = match self.render.GetBuffer(frames) {
                Ok(data) => data,
                // A delayed capture callback can deliver several packets at once.
                // Discard excess audio instead of blocking the microphone thread.
                Err(error) if error.code() == AUDCLNT_E_BUFFER_TOO_LARGE => return Ok(()),
                Err(error) => return Err(error.into()),
            };
            let stereo = std::slice::from_raw_parts_mut(data, PACKET_BYTES * 2);
            for (frame, sample) in stereo.chunks_exact_mut(4).zip(mono.chunks_exact(2)) {
                frame[..2].copy_from_slice(sample);
                frame[2..].copy_from_slice(sample);
            }
            self.render.ReleaseBuffer(frames, 0)?;
        }
        Ok(())
    }
}

impl Drop for Cable {
    fn drop(&mut self) {
        let _ = unsafe { self.client.Stop() };
    }
}
