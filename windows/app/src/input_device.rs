#[derive(Debug, PartialEq, Eq)]
pub enum Eligibility {
    Automatic,
    ExplicitOnly,
    Excluded,
}

pub fn is_virtual_parent(id: &str) -> bool {
    const PREFIXES: [&str; 5] = [
        "ROOT\\RADIOMICMIC\\",
        "ROOT\\VBAUDIO",
        "ROOT\\VAC\\",
        "ROOT\\VIRTUALAUDIOCABLE\\",
        "ROOT\\VOICEMEETER",
    ];
    let id = id.to_ascii_uppercase();
    PREFIXES.iter().any(|prefix| id.starts_with(prefix))
}

pub fn classify(
    marked_virtual: bool,
    known_virtual_parent: bool,
    mic_form_factor: Option<bool>,
    names: &[&str],
) -> Eligibility {
    if marked_virtual || known_virtual_parent || names.iter().any(|name| known_virtual_name(name)) {
        return Eligibility::Excluded;
    }
    match mic_form_factor {
        Some(true) => Eligibility::Automatic,
        None => Eligibility::ExplicitOnly,
        Some(false) => Eligibility::Excluded,
    }
}

fn known_virtual_name(name: &str) -> bool {
    let name = name.trim().to_ascii_lowercase();
    let label = name
        .split_once('(')
        .map_or(name.as_str(), |(label, _)| label.trim_end());
    matches!(
        label,
        "radiomic microphone" | "stereo mix" | "waveout mix" | "mixed output" | "what you hear"
    ) || ["vb-audio", "voicemeeter", "virtual audio cable"]
        .iter()
        .any(|word| name.contains(word))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_radio_loopbacks_and_known_cables() {
        assert!(is_virtual_parent(r"root\RadioMicMic\0000"));
        assert!(is_virtual_parent(r"ROOT\VBAudioVBVAIO\0000"));
        assert_eq!(
            classify(true, false, Some(true), &["Renamed input"]),
            Eligibility::Excluded
        );
        for name in [
            "Stereo Mix (Realtek Audio)",
            "CABLE Output (VB-Audio Virtual Cable)",
        ] {
            assert_eq!(
                classify(false, false, Some(true), &[name]),
                Eligibility::Excluded
            );
        }
    }

    #[test]
    fn allows_builtin_bluetooth_and_usb_mics_and_preserves_unknown_choices() {
        for (id, name) in [
            (r"INTELAUDIO\FUNC_01&VEN_10EC\1", "Microphone Array"),
            (r"BTHHFENUM\BthHFPAudio\2", "Headset"),
            (r"USB\VID_046D&PID_0825&MI_00\3", "USB Microphone"),
        ] {
            let virtual_parent = is_virtual_parent(id);
            assert_eq!(
                classify(false, virtual_parent, Some(true), &[name]),
                Eligibility::Automatic
            );
            assert_eq!(
                classify(false, virtual_parent, None, &[name]),
                Eligibility::ExplicitOnly
            );
        }
        assert_eq!(
            classify(false, false, Some(false), &["Remote Audio"]),
            Eligibility::Excluded
        );
    }
}
