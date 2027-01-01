use super::*;

fn repository() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..")
}

fn write(root: &Path, rel: &str, text: &str) {
    let path = at(root, rel);
    fs::create_dir_all(path.parent().unwrap()).unwrap();
    fs::write(path, text).unwrap();
}

#[test]
fn every_source_the_recipes_name_is_there() {
    let root = repository();
    let scratch = Scratch::new().unwrap();
    // (the patches too, each found in the SDK's headers as many times as it says)
    let (jobs, inputs) = jobs(&root, &Set::ALL, &scratch.0).unwrap();
    for rel in &inputs {
        assert!(at(&root, rel).is_file(), "{rel}");
    }
    let outputs: BTreeSet<&str> = jobs.iter().map(|j| j.out.as_str()).collect();
    assert_eq!(outputs.len(), jobs.len(), "an output is made twice");
    for set in Set::ALL {
        assert!(jobs.iter().any(|j| j.set == set), "{} has no shader", set.name());
    }
    let patched = at(&scratch.0, "patched-gpu/frameinterpolation/ffx_frameinterpolation.h");
    assert_eq!(read_text(&patched).unwrap().matches("FfxBoolean LongshotHud(").count(), 1);
}

#[test]
fn a_patch_found_another_number_of_times_stops() {
    let s = Scratch::new().unwrap();
    write(&s.0, "sdk/a.h", "x = 0.5;\r\nx = 0.5;\n");
    let patch =
        |file: &str, count| Patch { file: file.into(), old: "x = 0.5;\n".into(), new: "x = t;\n".into(), count };
    let apply = |p: Patch| patch_headers(&s.0.join("sdk"), &s.0.join("out"), &[p]);
    let e = apply(patch("a.h", 1)).unwrap_err();
    assert!(e.contains("a.h: expected 1") && e.contains("found 2"), "{e}");
    assert!(apply(patch("b.h", 1)).unwrap_err().contains("b.h"));
    assert!(!s.0.join("out/a.h").exists());
    apply(patch("a.h", 2)).unwrap();
    assert_eq!(fs::read_to_string(s.0.join("out/a.h")).unwrap(), "x = t;\nx = t;\n");
    assert_eq!(fs::read_to_string(s.0.join("sdk/a.h")).unwrap(), "x = 0.5;\r\nx = 0.5;\n", "the SDK is left as it is");
}

#[test]
fn a_stamp_is_current_while_its_inputs_and_outputs_are() {
    let s = Scratch::new().unwrap();
    let root = &s.0;
    assert!(!current(root, "1"), "no STAMP");
    write(root, "in.comp", "a");
    let stamp = |digest: &str| format!("glslang 1\n{digest}  in.comp\nout  out.h\n");
    write(root, "gen/shaders/STAMP", &stamp(&sha256(&root.join("in.comp")).unwrap()));
    assert!(!current(root, "1"), "an output gone");
    write(root, "out.h", "whatever");
    assert!(current(root, "1"));
    assert!(!current(root, "2"), "made by another glslang");
    write(root, "in.comp", "b");
    assert!(!current(root, "1"), "an input changed");
    fs::remove_file(root.join("in.comp")).unwrap();
    assert!(!current(root, "1"), "an input gone");
}

#[test]
fn the_pinned_version_is_tools_locks_third_word() {
    let s = Scratch::new().unwrap();
    assert_eq!(pinned_version(&s.0), None);
    write(&s.0, "tools.lock", "# glslang\ntool headers v1 linux-x64 00 1\ntool glslang 16.6.0 windows-x64 00 1\n");
    assert_eq!(pinned_version(&s.0).as_deref(), Some("16.6.0"));
}

/// A tree with one builtin shader, and a stand-in glslang of `version` that writes the arguments it was given.
#[cfg(unix)]
fn made_up_tree(root: &Path, version: &str) -> PathBuf {
    use std::os::unix::fs::PermissionsExt as _;
    let family = "passes = \"p\"\noptions = []\nvariants = []\n";
    write(
        root,
        RECIPES,
        &format!(
            "host = []\nbuiltin = [{{ name = \"a_comp\", source = \"a.comp\", target = \"vulkan1.3\", defines = [\"X=1\"] }}]\n\
             [fsr3]\npatches = []\n[fsr3.upscaler]\n{family}[fsr3.interpolation]\n{family}[fsr3.optical_flow]\n{family}"
        ),
    );
    write(root, CODE, "");
    write(root, "gpu/vk/shaders/a.comp", "void main() {}\n");
    write(root, "game/mods/m/effects/e.glsl", "e");
    write(root, "game/mods/m/dist/e.glsl", "not looked at");
    let script = format!(
        "#!/bin/sh\n[ \"$1\" = --version ] && echo 'Glslang Version: 11:{version}' && exit\n\
         out=\nfor a; do [ \"$last\" = -o ] && out=$a; last=$a; done\necho \"$last\" | sed 's,.*/,,' > \"$out\"\n"
    );
    let glslang = root.join("glslang");
    fs::write(&glslang, script).unwrap();
    fs::set_permissions(&glslang, fs::Permissions::from_mode(0o755)).unwrap();
    // (a program another test starts meanwhile holds this file open for writing until it is that program: "Text file busy" up to
    // then. Once it ran, nothing can have it open for writing any more)
    for _ in 0..1000 {
        match std::process::Command::new(&glslang).arg("--version").output() {
            Err(e) if e.kind() == std::io::ErrorKind::ExecutableFileBusy => {
                std::thread::sleep(std::time::Duration::from_millis(5));
            }
            _ => break,
        }
    }
    glslang
}

#[cfg(unix)]
#[test]
fn a_full_run_writes_the_outputs_and_the_stamp_once_and_removes_what_no_set_makes() {
    let s = Scratch::new().unwrap();
    let root = &s.0;
    let glslang = made_up_tree(root, "9.9.9");
    write(root, "gpu/vk/shaders/old_spv.h", "x");
    write(root, "gen/shaders/mods/gone/e.glsl.spv", "x");
    assert_eq!(make(root, &glslang, &Set::ALL), Ok(2));
    let digest = sha256(&at(root, "gpu/vk/shaders/a.comp")).unwrap();
    assert_eq!(
        fs::read_to_string(at(root, "gpu/vk/shaders/a_comp_spv.h")).unwrap(),
        format!(
            "// a.comp sha256 {digest} (gen-shaders builtin: glslangValidator -V --target-env vulkan1.3 -DX=1 --vn \
             A_COMP_SPV)\na.comp\n"
        )
    );
    assert_eq!(fs::read_to_string(at(root, "gen/shaders/mods/m/effects/e.glsl.spv")).unwrap(), "e.glsl\n");
    let stamp = fs::read_to_string(at(root, "gen/shaders/STAMP")).unwrap();
    assert!(stamp.starts_with("glslang Glslang Version: 11:9.9.9\n"), "{stamp}");
    assert!(stamp.contains(&format!("{digest}  gpu/vk/shaders/a.comp\n")) && stamp.contains(RECIPES), "{stamp}");
    assert!(
        stamp.ends_with("out  gen/shaders/mods/m/effects/e.glsl.spv\nout  gpu/vk/shaders/a_comp_spv.h\n"),
        "{stamp}"
    );
    assert!(!at(root, "gpu/vk/shaders/old_spv.h").exists() && !at(root, "gen/shaders/mods/gone/e.glsl.spv").exists());
    assert_eq!(make(root, &glslang, &Set::ALL), Ok(0), "current");
    write(root, "gpu/vk/shaders/a.comp", "void main() { }\n");
    assert_eq!(make(root, &glslang, &Set::ALL), Ok(2), "an input changed");
    assert_eq!(check(root, &glslang, &Set::ALL, None), Ok(2));
}

#[cfg(unix)]
#[test]
fn only_a_glslang_of_the_pinned_version_is_taken() {
    let s = Scratch::new().unwrap();
    let root = &s.0;
    let glslang = made_up_tree(root, "9.9.9");
    let nothing = |_: &str| None;
    let named = Some(glslang.clone().into_os_string());
    write(root, "tools.lock", "tool glslang 9.9.9 linux-x64 00 1\n");
    assert_eq!(pinned_of(root, named.clone(), nothing), Some(glslang.clone()));
    assert_eq!(pinned_of(root, None, |n| (n == "glslang").then(|| glslang.clone())), Some(glslang.clone()));
    assert_eq!(pinned_of(root, None, nothing), None);
    let tree = at(root, "toolchain/glslang/bin/glslang");
    fs::create_dir_all(tree.parent().unwrap()).unwrap();
    fs::hard_link(&glslang, &tree).unwrap(); // (not a copy: that would be written, and busy, again)
    assert_eq!(pinned_of(root, None, nothing), Some(tree));
    assert_eq!(pinned_of(root, Some("none".into()), |_| Some(glslang.clone())), None);
    write(root, "tools.lock", "tool glslang 9.9.8 linux-x64 00 1\n");
    assert_eq!(pinned_of(root, named, |_| Some(glslang.clone())), None);
}
