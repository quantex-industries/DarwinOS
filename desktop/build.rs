fn main() {
    #[cfg(target_os = "windows")]
    {
        let mut resource = winres::WindowsResource::new();
        resource
            .set_icon("assets/darwin-cat.ico")
            .set("FileDescription", "Darwin iPod nano launcher manager")
            .set("ProductName", "Darwin")
            .set("InternalName", "darwin")
            .set("OriginalFilename", "darwin.exe");
        resource
            .compile()
            .expect("failed to embed the Darwin orange cat application icon");
    }
}
