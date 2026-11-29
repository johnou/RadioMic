#[derive(Clone, Copy)]
pub enum Encoding {
    Float32,
    Unsigned8,
    Signed16,
    Signed24,
    Signed32,
}

impl Encoding {
    fn bytes(self) -> usize {
        match self {
            Self::Unsigned8 => 1,
            Self::Signed16 => 2,
            Self::Signed24 => 3,
            Self::Signed32 | Self::Float32 => 4,
        }
    }

    fn decode(self, sample: &[u8]) -> f32 {
        match self {
            Self::Float32 => {
                let sample = f32::from_le_bytes(sample.try_into().unwrap());
                if sample.is_finite() {
                    sample.clamp(-1.0, 1.0)
                } else {
                    0.0
                }
            }
            Self::Unsigned8 => (sample[0] as f32 - 128.0) / 128.0,
            Self::Signed16 => i16::from_le_bytes(sample.try_into().unwrap()) as f32 / 32768.0,
            Self::Signed24 => {
                i32::from_le_bytes([0, sample[0], sample[1], sample[2]]) as f32 / 2147483648.0
            }
            Self::Signed32 => i32::from_le_bytes(sample.try_into().unwrap()) as f32 / 2147483648.0,
        }
    }
}

pub struct MixFormat {
    pub sample_rate: u32,
    pub stride: usize,
    channels: usize,
    encoding: Encoding,
}

impl MixFormat {
    pub fn new(sample_rate: u32, channels: u16, stride: u16, encoding: Encoding) -> Option<Self> {
        let channels = usize::from(channels);
        let stride = usize::from(stride);
        if !(8_000..=384_000).contains(&sample_rate)
            || !(1..=64).contains(&channels)
            || stride < channels * encoding.bytes()
        {
            return None;
        }
        Some(Self {
            sample_rate,
            stride,
            channels,
            encoding,
        })
    }

    pub fn downmix(&self, input: &[u8], output: &mut [f32]) {
        let size = self.encoding.bytes();
        for (frame, out) in input.chunks_exact(self.stride).zip(output) {
            *out = frame[..size * self.channels]
                .chunks_exact(size)
                .map(|sample| self.encoding.decode(sample))
                .sum::<f32>()
                / self.channels as f32;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn downmixes_padded_float_frames_and_ignores_nonfinite_samples() {
        let format = MixFormat::new(48_000, 2, 12, Encoding::Float32).unwrap();
        let input: Vec<_> = [0.8f32, -0.4, 123.0, f32::NAN, -0.5, 456.0]
            .into_iter()
            .flat_map(f32::to_le_bytes)
            .collect();
        let mut output = [0.0; 2];
        format.downmix(&input, &mut output);
        assert_eq!(output, [0.2, -0.25]);
        assert_eq!(format.sample_rate, 48_000);
        assert!(MixFormat::new(48_000, 2, 4, Encoding::Float32).is_none());
    }

    #[test]
    fn normalizes_pcm_containers() {
        for (encoding, raw) in [
            (Encoding::Unsigned8, vec![64, 192]),
            (Encoding::Signed16, vec![0x00, 0xc0, 0x00, 0x40]),
            (Encoding::Signed24, vec![0x00, 0x00, 0xc0, 0x00, 0x00, 0x40]),
            (Encoding::Signed32, vec![0, 0, 0, 0xc0, 0, 0, 0, 0x40]),
        ] {
            let format = MixFormat::new(44_100, 1, encoding.bytes() as u16, encoding).unwrap();
            let mut output = [0.0; 2];
            format.downmix(&raw, &mut output);
            assert_eq!(output, [-0.5, 0.5]);
        }
    }
}
