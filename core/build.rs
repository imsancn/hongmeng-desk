fn main() {
    println!("cargo:rerun-if-changed=upstream/message.proto");
    println!("cargo:rerun-if-changed=upstream/rendezvous.proto");
    protobuf_codegen::Codegen::new()
        .pure()
        .cargo_out_dir("protos")
        .input("upstream/message.proto")
        .input("upstream/rendezvous.proto")
        .include("upstream")
        .customize(protobuf_codegen::Customize::default().tokio_bytes(true))
        .run()
        .expect("RustDesk message codegen");
}
