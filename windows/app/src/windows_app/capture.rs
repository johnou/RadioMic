use std::{ptr, slice};

use anyhow::{anyhow, bail, Context, Result};
use windows::core::{GUID, PCWSTR, PWSTR};
use windows::Win32::Devices::DeviceAndDriverInstallation::{
    CM_Get_Device_IDW, CM_Get_Parent, CM_Locate_DevNodeW, CR_SUCCESS,
};
use windows::Win32::Devices::FunctionDiscovery::{
    PKEY_DeviceInterface_FriendlyName, PKEY_Device_DeviceDesc, PKEY_Device_FriendlyName,
    PKEY_Device_InstanceId,
};
use windows::Win32::Media::Audio::*;
use windows::Win32::Media::KernelStreaming::KSDATAFORMAT_SUBTYPE_PCM;
use windows::Win32::Media::Multimedia::KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
use windows::Win32::System::Com::StructuredStorage::PropVariantClear;
use windows::Win32::System::Com::{
    CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, CLSCTX_ALL,
    COINIT_MULTITHREADED, STGM_READ,
};
use windows::Win32::UI::Shell::PropertiesSystem::{
    IPropertyStore, PropVariantToStringAlloc, PropVariantToUInt32, PROPERTYKEY,
};

use super::{wide, Event};
use crate::audio::{Encoding, MixFormat};
use crate::input_device::{classify, is_cable_input, is_virtual_parent, Eligibility};

const RADIOMIC_ENDPOINT: PROPERTYKEY = PROPERTYKEY {
    fmtid: GUID::from_u128(0xa77b7102_6f95_4b0c_8988_9b65c7b70cd8),
    pid: 2,
};

pub struct Com;

impl Com {
    pub fn initialize() -> windows::core::Result<Self> {
        unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) }?;
        Ok(Self)
    }
}

impl Drop for Com {
    fn drop(&mut self) {
        unsafe { CoUninitialize() };
    }
}

struct ComBuffer<T>(*mut T);

impl<T> Drop for ComBuffer<T> {
    fn drop(&mut self) {
        unsafe { CoTaskMemFree(Some(self.0.cast())) };
    }
}

fn take_wide(raw: PWSTR) -> Option<String> {
    let buffer = ComBuffer(raw.0);
    if buffer.0.is_null() {
        return None;
    }
    unsafe { raw.to_string() }.ok()
}

fn endpoint_id(device: &IMMDevice) -> Result<String> {
    take_wide(unsafe { device.GetId()? }).context("Microphone has no endpoint ID")
}

fn property_string(store: &IPropertyStore, key: &PROPERTYKEY) -> Option<String> {
    unsafe {
        let mut value = store.GetValue(key).ok()?;
        let string = PropVariantToStringAlloc(&value).ok();
        let _ = PropVariantClear(&mut value);
        string.and_then(take_wide)
    }
}

fn has_virtual_parent(instance: &str) -> bool {
    let instance = wide(instance);
    let mut node = 0;
    unsafe {
        if CM_Locate_DevNodeW(&mut node, PCWSTR(instance.as_ptr()), 0) != CR_SUCCESS {
            return false;
        }
        loop {
            let mut id = [0u16; 200];
            if CM_Get_Device_IDW(node, &mut id, 0) == CR_SUCCESS {
                let len = id.iter().position(|&ch| ch == 0).unwrap_or(id.len());
                if is_virtual_parent(&String::from_utf16_lossy(&id[..len])) {
                    return true;
                }
            }
            let mut parent = 0;
            if CM_Get_Parent(&mut parent, node, 0) != CR_SUCCESS {
                return false;
            }
            node = parent;
        }
    }
}

fn property_u32(store: &IPropertyStore, key: &PROPERTYKEY) -> Option<u32> {
    unsafe {
        let mut value = store.GetValue(key).ok()?;
        let number = PropVariantToUInt32(&value).ok();
        let _ = PropVariantClear(&mut value);
        number
    }
}

fn eligibility(store: &IPropertyStore, name: &str) -> Eligibility {
    let form_factor = property_u32(store, &PKEY_AudioEndpoint_FormFactor)
        .map(|factor| EndpointFormFactor(factor as i32));
    let microphone = form_factor.and_then(|factor| {
        if [Microphone, Headset, Handset].contains(&factor) {
            Some(true)
        } else if [
            RemoteNetworkDevice,
            Speakers,
            Headphones,
            DigitalAudioDisplayDevice,
        ]
        .contains(&factor)
        {
            Some(false)
        } else {
            None
        }
    });
    let marked_virtual = property_u32(store, &RADIOMIC_ENDPOINT) == Some(1);
    let virtual_parent =
        property_string(store, &PKEY_Device_InstanceId).is_some_and(|id| has_virtual_parent(&id));
    let description = property_string(store, &PKEY_Device_DeviceDesc);
    let adapter = property_string(store, &PKEY_DeviceInterface_FriendlyName);
    let labels = [
        name,
        description.as_deref().unwrap_or(""),
        adapter.as_deref().unwrap_or(""),
    ];
    classify(marked_virtual, virtual_parent, microphone, &labels)
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Endpoint {
    pub id: String,
    pub name: String,
    pub automatic: bool,
}

pub struct EndpointList {
    enumerator: IMMDeviceEnumerator,
    pub endpoints: Vec<Endpoint>,
    default_id: Option<String>,
    pub cable_id: Option<String>,
}

impl EndpointList {
    pub fn read() -> Result<Self> {
        unsafe {
            let enumerator: IMMDeviceEnumerator =
                CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL)?;
            let devices = enumerator.EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE)?;
            let mut endpoints = Vec::new();
            for index in 0..devices.GetCount()? {
                let Ok(device) = devices.Item(index) else {
                    continue;
                };
                let Ok(id) = endpoint_id(&device) else {
                    continue;
                };
                let Ok(store) = device.OpenPropertyStore(STGM_READ) else {
                    continue;
                };
                let name = property_string(&store, &PKEY_Device_FriendlyName)
                    .unwrap_or_else(|| "Microphone".into());
                let eligible = eligibility(&store, &name);
                if eligible != Eligibility::Excluded {
                    endpoints.push(Endpoint {
                        id,
                        name,
                        automatic: eligible == Eligibility::Automatic,
                    });
                }
            }
            endpoints
                .sort_by(|left, right| left.name.cmp(&right.name).then(left.id.cmp(&right.id)));
            let default_id = [eConsole, eCommunications, eMultimedia]
                .into_iter()
                .filter_map(|role| enumerator.GetDefaultAudioEndpoint(eCapture, role).ok())
                .filter_map(|device| endpoint_id(&device).ok())
                .find(|id| {
                    endpoints
                        .iter()
                        .any(|endpoint| endpoint.automatic && endpoint.id == *id)
                });
            let render = enumerator.EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE)?;
            let mut cable_id = None;
            for index in 0..render.GetCount()? {
                let Ok(device) = render.Item(index) else {
                    continue;
                };
                let Ok(store) = device.OpenPropertyStore(STGM_READ) else {
                    continue;
                };
                let property = |key| property_string(&store, key).unwrap_or_default();
                if is_cable_input(
                    &property(&PKEY_Device_FriendlyName),
                    &property(&PKEY_Device_DeviceDesc),
                    &property(&PKEY_DeviceInterface_FriendlyName),
                ) {
                    cable_id = Some(endpoint_id(&device)?);
                    break;
                }
            }
            Ok(Self {
                cable_id,
                enumerator,
                endpoints,
                default_id,
            })
        }
    }

    pub fn choose(&self, preferred: Option<&str>) -> Option<&Endpoint> {
        match preferred.or(self.default_id.as_deref()) {
            Some(id) => self.endpoints.iter().find(|endpoint| endpoint.id == id),
            None => self.endpoints.iter().find(|endpoint| endpoint.automatic),
        }
    }

    pub fn device(&self, id: &str) -> Result<IMMDevice> {
        let id = wide(id);
        Ok(unsafe { self.enumerator.GetDevice(PCWSTR(id.as_ptr()))? })
    }

    pub fn open(&self, endpoint: &Endpoint) -> Result<Capture> {
        Capture::open(&self.device(&endpoint.id)?)
    }
}

fn mix_format(raw: *const WAVEFORMATEX) -> Result<MixFormat> {
    const PCM: u16 = 1;
    const IEEE_FLOAT: u16 = 3;
    const EXTENSIBLE: u16 = 0xfffe;

    let format = unsafe { raw.read_unaligned() };
    let tag = if format.wFormatTag == EXTENSIBLE && format.cbSize >= 22 {
        let format = unsafe { raw.cast::<WAVEFORMATEXTENSIBLE>().read_unaligned() };
        let subtype = format.SubFormat;
        match subtype {
            KSDATAFORMAT_SUBTYPE_PCM => PCM,
            KSDATAFORMAT_SUBTYPE_IEEE_FLOAT => IEEE_FLOAT,
            _ => bail!("Unsupported microphone stream format"),
        }
    } else {
        format.wFormatTag
    };
    let encoding = match (tag, format.wBitsPerSample) {
        (IEEE_FLOAT, 32) => Encoding::Float32,
        (PCM, 8) => Encoding::Unsigned8,
        (PCM, 16) => Encoding::Signed16,
        (PCM, 24) => Encoding::Signed24,
        (PCM, 32) => Encoding::Signed32,
        _ => bail!("Unsupported microphone stream format"),
    };
    MixFormat::new(
        format.nSamplesPerSec,
        format.nChannels,
        format.nBlockAlign,
        encoding,
    )
    .context("Invalid microphone stream format")
}

pub struct Capture {
    client: IAudioClient,
    capture_client: IAudioCaptureClient,
    buffer: Vec<f32>,
    format: MixFormat,
    pub ready: Event,
}

pub struct Frames<'a> {
    pub mono: &'a mut [f32],
    pub discontinuity: bool,
}

impl Capture {
    fn open(device: &IMMDevice) -> Result<Self> {
        unsafe {
            let ready = Event::new()?;
            let client: IAudioClient = device.Activate(CLSCTX_ALL, None)?;
            let raw = ComBuffer(client.GetMixFormat()?);
            if raw.0.is_null() {
                bail!("Microphone returned no mix format");
            }
            let format = mix_format(raw.0)?;
            client.Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                0,
                0,
                raw.0,
                None,
            )?;
            client.SetEventHandle(ready.raw())?;
            let frames = client.GetBufferSize()?;
            if frames == 0 || frames > format.sample_rate * 2 {
                bail!("Invalid microphone buffer size");
            }
            let buffer = vec![0.0; frames as usize];
            let capture_client = client.GetService()?;
            client.Start()?;
            Ok(Self {
                client,
                capture_client,
                buffer,
                format,
                ready,
            })
        }
    }

    pub fn sample_rate(&self) -> u32 {
        self.format.sample_rate
    }

    pub fn next(&mut self) -> Result<Option<Frames<'_>>> {
        unsafe {
            if self.capture_client.GetNextPacketSize()? == 0 {
                return Ok(None);
            }
            let mut data = ptr::null_mut();
            let mut count = 0;
            let mut flags = 0;
            self.capture_client
                .GetBuffer(&mut data, &mut count, &mut flags, None, None)?;
            if count == 0 {
                self.capture_client.ReleaseBuffer(0)?;
                return Ok(None);
            }
            let silent = flags & AUDCLNT_BUFFERFLAGS_SILENT.0 as u32 != 0;
            if count as usize > self.buffer.len() || (!silent && data.is_null()) {
                self.capture_client.ReleaseBuffer(0)?;
                return Err(anyhow!("Invalid microphone packet"));
            }
            let mono = &mut self.buffer[..count as usize];
            if silent {
                mono.fill(0.0);
            } else {
                let input = slice::from_raw_parts(data, mono.len() * self.format.stride);
                self.format.downmix(input, mono);
            }
            self.capture_client.ReleaseBuffer(count)?;
            Ok(Some(Frames {
                mono,
                discontinuity: flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY.0 as u32 != 0,
            }))
        }
    }
}

impl Drop for Capture {
    fn drop(&mut self) {
        let _ = unsafe { self.client.Stop() };
    }
}
