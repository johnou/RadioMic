use std::ffi::c_void;
use std::ptr::NonNull;

pub const OUTPUT_RATE: u32 = 48_000;
pub const PACKET_FRAMES: usize = 480;
pub const PACKET_BYTES: usize = PACKET_FRAMES * 2;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Tuning {
    pub click: bool,
    pub threshold_dbfs: i32,
    pub release_ms: u32,
}

impl Default for Tuning {
    fn default() -> Self {
        Self {
            click: true,
            threshold_dbfs: -42,
            release_ms: 450,
        }
    }
}

impl Tuning {
    pub const THRESHOLD_RANGE: std::ops::RangeInclusive<i32> = -60..=-20;
    pub const RELEASE_RANGE: std::ops::RangeInclusive<u32> = 100..=2_000;

    pub fn clamp(&mut self) {
        self.threshold_dbfs = self
            .threshold_dbfs
            .clamp(*Self::THRESHOLD_RANGE.start(), *Self::THRESHOLD_RANGE.end());
        self.release_ms = self
            .release_ms
            .clamp(*Self::RELEASE_RANGE.start(), *Self::RELEASE_RANGE.end());
    }
}

extern "C" {
    fn RadioDSPCreate(sample_rate: f64) -> *mut c_void;
    fn RadioDSPDestroy(dsp: *mut c_void);
    fn RadioDSPConfigure(dsp: *mut c_void, click: bool, threshold_dbfs: f32, release_secs: f64);
    fn RadioDSPProcessBlock(dsp: *mut c_void, input: *const f32, output: *mut f32, frames: usize);
    fn RadioDSPReset(dsp: *mut c_void);
}

pub struct Dsp(NonNull<c_void>);

impl Dsp {
    pub fn new(sample_rate: u32) -> Option<Self> {
        NonNull::new(unsafe { RadioDSPCreate(f64::from(sample_rate)) }).map(Self)
    }

    pub fn configure(&mut self, tuning: Tuning) {
        unsafe {
            RadioDSPConfigure(
                self.0.as_ptr(),
                tuning.click,
                tuning.threshold_dbfs as f32,
                f64::from(tuning.release_ms) / 1_000.0,
            );
        }
    }

    pub fn reset(&mut self) {
        unsafe { RadioDSPReset(self.0.as_ptr()) };
    }

    pub fn process(&mut self, mono: &mut [f32]) {
        let samples = mono.as_mut_ptr();
        unsafe { RadioDSPProcessBlock(self.0.as_ptr(), samples, samples, mono.len()) };
    }
}

impl Drop for Dsp {
    fn drop(&mut self) {
        unsafe { RadioDSPDestroy(self.0.as_ptr()) };
    }
}

#[derive(Default)]
struct ClockCorrection {
    integrator: f64,
    adjustment: f64,
    active: bool,
}

impl ClockCorrection {
    fn observe(&mut self, queued: i32, target: u32, readers: u32, elapsed_secs: f64) -> usize {
        if readers == 0 {
            *self = Self::default();
            return 0;
        }
        let target = i64::from(target);
        let queued = i64::from(queued);
        if !self.active || queued < -(PACKET_FRAMES as i64) {
            let prime_frames = (target - queued.max(0)).clamp(0, target) as usize;
            self.integrator = 0.0;
            self.adjustment = 0.0;
            self.active = true;
            return prime_frames;
        }

        // Queue depth feeds a bounded PI controller. Positive correction consumes source
        // samples faster, so the virtual mic receives fewer frames per physical frame.
        let error = ((queued - target) as f64 / target as f64).clamp(-2.0, 2.0);
        self.integrator = (self.integrator + error * elapsed_secs * 0.0004).clamp(-0.008, 0.008);
        self.adjustment = (error * 0.003 + self.integrator).clamp(-0.008, 0.008);
        0
    }
}

pub struct PcmStream {
    nominal_step: f64,
    position: f64,
    previous: Option<f32>,
    packet: [u8; PACKET_BYTES],
    written: usize,
    clock: ClockCorrection,
}

impl PcmStream {
    pub fn new(sample_rate: u32) -> Self {
        Self {
            nominal_step: f64::from(sample_rate) / f64::from(OUTPUT_RATE),
            position: 0.0,
            previous: None,
            packet: [0; PACKET_BYTES],
            written: 0,
            clock: ClockCorrection::default(),
        }
    }

    pub fn reset(&mut self) {
        self.previous = None;
        self.position = 0.0;
        self.written = 0;
        self.clock = ClockCorrection::default();
    }

    pub fn has_reader(&self) -> bool {
        self.clock.active
    }

    pub fn observe_queue(
        &mut self,
        queued: i32,
        target: u32,
        readers: u32,
        elapsed_secs: f64,
    ) -> usize {
        if readers == 0 && self.has_reader() {
            self.reset();
        }
        self.clock.observe(queued, target, readers, elapsed_secs)
    }

    pub fn push<E>(
        &mut self,
        input: &[f32],
        mut write: impl FnMut(&[u8; PACKET_BYTES]) -> Result<(), E>,
    ) -> Result<(), E> {
        let step = self.nominal_step * (1.0 + self.clock.adjustment);
        for &sample in input {
            let Some(previous) = self.previous.replace(sample) else {
                self.append(sample, &mut write)?;
                self.position = step;
                continue;
            };
            while self.position <= 1.0 {
                let output = previous + (sample - previous) * self.position as f32;
                self.append(output, &mut write)?;
                self.position += step;
            }
            self.position -= 1.0;
        }
        Ok(())
    }

    fn append<E>(
        &mut self,
        sample: f32,
        write: &mut impl FnMut(&[u8; PACKET_BYTES]) -> Result<(), E>,
    ) -> Result<(), E> {
        let pcm = (sample * 32768.0).round() as i16;
        self.packet[self.written..self.written + 2].copy_from_slice(&pcm.to_le_bytes());
        self.written += 2;
        if self.written == self.packet.len() {
            self.written = 0;
            write(&self.packet)?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pcm(input: &[f32], block_size: usize) -> Vec<u8> {
        let mut stream = PcmStream::new(44_100);
        let mut output = Vec::new();
        for block in input.chunks(block_size) {
            stream
                .push(block, |packet| {
                    output.extend_from_slice(packet);
                    Ok::<(), ()>(())
                })
                .unwrap();
        }
        output
    }

    #[test]
    fn packet_timing_and_samples_are_independent_of_input_block_size() {
        let input: Vec<_> = (0..44_101)
            .map(|frame| (frame as f32 * 0.08).sin() * 0.5)
            .collect();
        let output = pcm(&input, 44_101);
        assert_eq!(output.len(), 48_000 * 2);
        assert_eq!(pcm(&input, 127), output);
        assert_eq!(pcm(&input, 1), output);
        assert_eq!(&output[..6], &[0, 0, 0xb3, 0x04, 0x5f, 0x09]);
    }

    #[test]
    fn queue_feedback_tracks_fast_and_slow_clocks_without_losing_packets() {
        for physical_frames_per_second in [47_976.0, 48_024.0] {
            let mut stream = PcmStream::new(48_000);
            let input = [0.0; 481];
            let mut queued = 0i32;
            let mut emitted = 0usize;
            let mut previous_input = 0usize;
            for tick in 1..36_001 {
                queued -= 480;
                let available = (tick as f64 * physical_frames_per_second / 100.0) as usize;
                let input_len = available - previous_input;
                previous_input = available;
                let prime = if tick % 4 == 1 {
                    stream.observe_queue(queued, 960, 1, 0.04)
                } else {
                    0
                };
                if prime > 0 {
                    queued = queued.max(0) + prime as i32;
                }
                stream
                    .push(&input[..input_len], |_| {
                        queued = queued.max(0) + PACKET_FRAMES as i32;
                        emitted += PACKET_FRAMES;
                        Ok::<(), ()>(())
                    })
                    .unwrap();
                if tick > 6_000 {
                    assert_eq!(prime, 0);
                    assert!((480..=1_920).contains(&queued));
                }
            }
            assert!(emitted.abs_diff(360 * OUTPUT_RATE as usize) <= PACKET_FRAMES * 2);
        }
    }

    #[test]
    fn reset_discards_partial_audio_and_old_clock_correction() {
        let mut stream = PcmStream::new(48_000);
        stream.push(&[0.5; 90], |_| Err(())).unwrap();
        assert_eq!(stream.observe_queue(0, 960, 1, 0.01), 960);
        stream.observe_queue(1_800, 960, 1, 0.01);
        stream.reset();
        assert_eq!(stream.clock.adjustment, 0.0);
        let mut packets = 0;
        stream
            .push(&[0.0; PACKET_FRAMES], |packet| {
                assert_eq!(packet, &[0; PACKET_BYTES]);
                packets += 1;
                Ok::<(), ()>(())
            })
            .unwrap();
        assert_eq!(packets, 1);
    }

    #[test]
    fn losing_last_reader_discards_partial_packet_before_new_reader() {
        let mut stream = PcmStream::new(48_000);
        assert!(!stream.has_reader());
        assert_eq!(stream.observe_queue(0, 960, 1, 0.01), 960);
        assert!(stream.has_reader());
        stream.push(&[0.5; 90], |_| Err(())).unwrap();
        assert_eq!(stream.observe_queue(0, 960, 0, 0.04), 0);
        assert!(!stream.has_reader());
        assert_eq!(stream.observe_queue(0, 960, 1, 0.01), 960);
        let mut packets = 0;
        stream
            .push(&[0.0; PACKET_FRAMES], |packet| {
                assert_eq!(packet, &[0; PACKET_BYTES]);
                packets += 1;
                Ok::<(), ()>(())
            })
            .unwrap();
        assert_eq!(packets, 1);
    }

    #[test]
    fn shared_dsp_runs_in_place_and_resets_to_fresh_output() {
        let tuning = Tuning::default();
        let mut dsp = Dsp::new(48_000).unwrap();
        dsp.configure(tuning);
        let input: Vec<_> = (0..4_800)
            .map(|frame| (frame as f32 * 0.07).sin() * 0.25)
            .collect();
        let mut output = input.clone();
        dsp.process(&mut output);
        assert!(output.iter().any(|sample| *sample != 0.0));
        assert_ne!(output, input);
        dsp.reset();
        let mut again = input;
        dsp.process(&mut again);
        assert_eq!(again, output);
        let mut tuning = Tuning {
            threshold_dbfs: -90,
            release_ms: 10_000,
            ..tuning
        };
        tuning.clamp();
        assert_eq!((tuning.threshold_dbfs, tuning.release_ms), (-60, 2_000));
    }
}
