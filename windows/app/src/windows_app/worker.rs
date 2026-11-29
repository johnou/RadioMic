use std::sync::{mpsc, Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

use anyhow::{Context, Result};
use windows::core::{w, Error, HRESULT};
use windows::Win32::Foundation::{E_ACCESSDENIED, HANDLE, WAIT_FAILED};
use windows::Win32::Media::Audio::{AUDCLNT_E_DEVICE_INVALIDATED, AUDCLNT_E_RESOURCES_INVALIDATED};
use windows::Win32::System::Threading::{
    AvRevertMmThreadCharacteristics, AvSetMmThreadCharacteristicsW, WaitForMultipleObjects,
};

use super::cable::Cable;
use super::capture::{Capture, Com, Endpoint, EndpointList};
use super::settings::Settings;
use super::Event;
use crate::render::{Dsp, PcmStream, Tuning};

const PROBE: Duration = Duration::from_secs(1);
const EMPTY: Duration = Duration::from_millis(350);
const REOPEN: Duration = Duration::from_secs(3);
const FEEDBACK: Duration = Duration::from_millis(40);

#[derive(Clone, Debug, Default, Eq, PartialEq)]
pub enum Status {
    #[default]
    Stopped,
    Connecting,
    WaitingForAudio,
    OnAir,
    Sleeping,
    SessionInactive,
    NoInput,
    SelectInput,
    SelectedInputMissing,
    NoCable,
    CableUnavailable,
    InputDenied,
    InputUnavailable,
    AudioServiceUnavailable,
    WorkerUnavailable,
}

impl Status {
    pub fn label(&self) -> &'static str {
        match self {
            Self::Stopped => "Stopped",
            Self::Connecting => "Connecting",
            Self::WaitingForAudio => "Waiting for audio from microphone",
            Self::OnAir => "Sending to VB-CABLE. Select CABLE Output in your call app.",
            Self::Sleeping => "Paused while Windows sleeps",
            Self::SessionInactive => "Paused while this Windows session is inactive",
            Self::NoInput => "No input microphone found",
            Self::SelectInput => "Choose an input microphone from the tray menu",
            Self::SelectedInputMissing => "Selected microphone disconnected",
            Self::NoCable => "VB-CABLE missing or disabled. Install or enable CABLE Input.",
            Self::CableUnavailable => "Could not open VB-CABLE. Retrying.",
            Self::InputDenied => "Microphone access blocked. Check Windows privacy settings.",
            Self::InputUnavailable => "Input microphone unavailable. Retrying.",
            Self::AudioServiceUnavailable => "Windows Audio service unavailable. Retrying.",
            Self::WorkerUnavailable => "Audio engine unavailable. Restart RadioMic.",
        }
    }
}

#[derive(Clone, Default)]
pub struct Snapshot {
    pub status: Status,
    pub cable_missing: bool,
    pub active_endpoint: Option<String>,
    pub endpoints: Vec<Endpoint>,
}

pub enum Command {
    Enable(bool),
    Settings(Settings),
    Sleep(bool),
    SessionActive(bool),
    Retry,
    Shutdown,
}

pub struct Worker {
    sender: mpsc::Sender<Command>,
    ready: Arc<Event>,
    state: Arc<Mutex<Snapshot>>,
    thread: Option<JoinHandle<()>>,
}

impl Worker {
    pub fn spawn(settings: Settings) -> Result<Self> {
        let ready = Arc::new(Event::new()?);
        let state = Arc::new(Mutex::new(Snapshot::default()));
        let (sender, receiver) = mpsc::channel();
        let (thread_ready, thread_state) = (ready.clone(), state.clone());
        let thread = thread::Builder::new()
            .name("RadioMic WASAPI capture".into())
            .spawn(move || {
                if run(&receiver, &thread_ready, &thread_state, settings).is_err() {
                    thread_state.lock().unwrap().status = Status::WorkerUnavailable;
                }
            })?;
        Ok(Self {
            sender,
            ready,
            state,
            thread: Some(thread),
        })
    }

    pub fn send(&self, command: Command) {
        let _ = self.sender.send(command);
        self.ready.signal();
    }

    pub fn snapshot(&self) -> Snapshot {
        self.state.lock().unwrap().clone()
    }
}

impl Drop for Worker {
    fn drop(&mut self) {
        self.send(Command::Shutdown);
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

struct AudioPriority(HANDLE);

impl AudioPriority {
    fn acquire() -> Option<Self> {
        unsafe { AvSetMmThreadCharacteristicsW(w!("Audio"), &mut 0) }
            .ok()
            .map(Self)
    }
}

impl Drop for AudioPriority {
    fn drop(&mut self) {
        unsafe { AvRevertMmThreadCharacteristics(self.0) };
    }
}

struct Route {
    cable: Cable,
    cable_id: String,
    capture: Capture,
    dsp: Dsp,
    pcm: PcmStream,
    endpoint: Endpoint,
    last_audio: Instant,
    last_feedback: Option<Instant>,
    activity: Status,
    empty: bool,
    _priority: Option<AudioPriority>,
}

fn error_code(error: &anyhow::Error) -> Option<HRESULT> {
    error.downcast_ref::<Error>().map(Error::code)
}

fn capture_failure(error: anyhow::Error) -> Status {
    match error_code(&error) {
        Some(E_ACCESSDENIED) => Status::InputDenied,
        Some(AUDCLNT_E_DEVICE_INVALIDATED | AUDCLNT_E_RESOURCES_INVALIDATED) => {
            Status::SelectedInputMissing
        }
        _ => Status::InputUnavailable,
    }
}

impl Route {
    fn connect(list: &EndpointList, endpoint: &Endpoint, tuning: Tuning) -> Result<Self, Status> {
        let cable_id = list.cable_id.as_deref().ok_or(Status::NoCable)?;
        let cable = list
            .device(cable_id)
            .and_then(|device| Cable::open(&device))
            .map_err(|_| Status::CableUnavailable)?;
        let capture = list.open(endpoint).map_err(capture_failure)?;
        let rate = capture.sample_rate();
        let mut dsp = Dsp::new(rate).ok_or(Status::InputUnavailable)?;
        dsp.configure(tuning);
        Ok(Self {
            cable,
            cable_id: cable_id.to_owned(),
            capture,
            dsp,
            pcm: PcmStream::new(rate),
            endpoint: endpoint.clone(),
            last_audio: Instant::now(),
            last_feedback: None,
            activity: Status::WaitingForAudio,
            empty: true,
            _priority: AudioPriority::acquire(),
        })
    }

    fn pump(&mut self, now: Instant) -> Result<(), Status> {
        let gap = now.duration_since(self.last_audio);
        if gap >= REOPEN {
            return Err(Status::WaitingForAudio);
        }
        if gap >= EMPTY && !self.empty {
            self.cable.clear().map_err(|_| Status::CableUnavailable)?;
            self.dsp.reset();
            self.pcm.reset();
            self.last_feedback = None;
            self.empty = true;
        }
        for _ in 0..16 {
            let Some(frames) = self.capture.next().map_err(capture_failure)? else {
                break;
            };
            self.last_audio = now;
            self.empty = false;
            if frames.discontinuity {
                self.cable.clear().map_err(|_| Status::CableUnavailable)?;
                self.dsp.reset();
                self.pcm.reset();
                self.last_feedback = None;
            }
            let elapsed = self
                .last_feedback
                .map_or(FEEDBACK, |last| now.duration_since(last));
            if self.last_feedback.is_none() || elapsed >= FEEDBACK {
                self.last_feedback = Some(now);
                let padding = self.cable.padding().map_err(|_| Status::CableUnavailable)?;
                let prime = self.pcm.observe_queue(
                    padding,
                    self.cable.target_padding,
                    elapsed.min(EMPTY).as_secs_f64(),
                );
                self.cable
                    .prime(prime)
                    .map_err(|_| Status::CableUnavailable)?;
            }
            self.dsp.process(frames.mono);
            self.pcm
                .push(frames.mono, |packet| self.cable.write(packet))
                .map_err(|_| Status::CableUnavailable)?;
        }
        self.activity = if self.empty {
            Status::WaitingForAudio
        } else {
            Status::OnAir
        };
        Ok(())
    }
}

fn run(
    commands: &mpsc::Receiver<Command>,
    command_ready: &Event,
    snapshot: &Mutex<Snapshot>,
    mut settings: Settings,
) -> Result<()> {
    let _com = Com::initialize().context("Initialize audio COM apartment")?;
    let mut route: Option<Route> = None;
    let mut next_probe = Instant::now();
    let mut enabled = false;
    let mut sleeping = false;
    let mut session_active = true;
    let mut published = Status::Stopped;
    let mut status = Status::Stopped;
    loop {
        for command in commands.try_iter() {
            match command {
                Command::Enable(requested) => {
                    if !requested {
                        route = None;
                    }
                    enabled = requested;
                    status = Status::Connecting;
                }
                Command::Settings(updated) => {
                    if updated.endpoint != settings.endpoint {
                        route = None;
                        status = Status::Connecting;
                    }
                    if let Some(route) = &mut route {
                        route.dsp.configure(updated.tuning);
                    }
                    settings = updated;
                }
                Command::Sleep(requested) => {
                    route = None;
                    sleeping = requested;
                }
                Command::SessionActive(active) => {
                    if !active {
                        route = None;
                    }
                    session_active = active;
                }
                Command::Retry => {
                    route = None;
                    status = Status::Connecting;
                }
                Command::Shutdown => return Ok(()),
            }
            next_probe = Instant::now();
        }
        let paused = if !enabled {
            Some(Status::Stopped)
        } else if sleeping {
            Some(Status::Sleeping)
        } else if !session_active {
            Some(Status::SessionInactive)
        } else {
            None
        };
        if let Some(paused) = &paused {
            route = None;
            status = paused.clone();
        }
        let now = Instant::now();
        let mut changed_endpoint = false;
        if now >= next_probe {
            next_probe = now + PROBE;
            let endpoints = EndpointList::read();
            match endpoints {
                Ok(list) => {
                    if paused.is_none() {
                        let selected = list.choose(settings.endpoint.as_deref());
                        if route.as_ref().map(|route| route.endpoint.id.as_str())
                            != selected.map(|endpoint| endpoint.id.as_str())
                            || route.as_ref().is_some_and(|route| {
                                Some(&route.cable_id) != list.cable_id.as_ref()
                            })
                        {
                            route = None;
                        }
                        match (route.as_mut(), selected) {
                            (Some(route), Some(endpoint)) => {
                                route.endpoint.name.clone_from(&endpoint.name)
                            }
                            (None, Some(endpoint)) => {
                                match Route::connect(&list, endpoint, settings.tuning) {
                                    Ok(opened) => route = Some(opened),
                                    Err(failed) => status = failed,
                                }
                            }
                            (_, None) => {
                                status = if settings.endpoint.is_some() {
                                    Status::SelectedInputMissing
                                } else if list.endpoints.is_empty() {
                                    Status::NoInput
                                } else {
                                    Status::SelectInput
                                };
                            }
                        }
                    }
                    let mut state = snapshot.lock().unwrap();
                    state.cable_missing = list.cable_id.is_none();
                    state.endpoints = list.endpoints;
                }
                Err(_) => {
                    snapshot.lock().unwrap().endpoints.clear();
                    if paused.is_none() {
                        route = None;
                        status = Status::AudioServiceUnavailable;
                    }
                }
            }
            changed_endpoint = true;
        }
        if let Some(active) = &mut route {
            match active.pump(Instant::now()) {
                Ok(()) => status = active.activity.clone(),
                Err(failed) => {
                    changed_endpoint = true;
                    route = None;
                    next_probe = Instant::now() + PROBE;
                    status = failed;
                }
            }
        }
        if changed_endpoint || published != status {
            let mut snapshot = snapshot.lock().unwrap();
            snapshot.status = status.clone();
            snapshot.active_endpoint = route.as_ref().map(|route| route.endpoint.name.clone());
            published = status.clone();
        }
        let handles = [
            command_ready.raw(),
            route
                .as_ref()
                .map_or(HANDLE(0), |route| route.capture.ready.raw()),
        ];
        let count = if route.is_some() { 2 } else { 1 };
        let timeout = if route.is_some() {
            100
        } else {
            PROBE.as_millis() as u32
        };
        if unsafe { WaitForMultipleObjects(&handles[..count], false, timeout) } == WAIT_FAILED {
            return Err(Error::from_win32()).context("Wait for microphone audio");
        }
    }
}
