fn main() {
    let core = "../../Sources/RadioDSP";
    println!("cargo:rerun-if-changed={core}/RadioDSP.c");
    println!("cargo:rerun-if-changed={core}/include/RadioDSP.h");
    cc::Build::new()
        .include(format!("{core}/include"))
        .file(format!("{core}/RadioDSP.c"))
        .std("c11")
        .compile("radiodsp");
}
