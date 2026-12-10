//! End-to-end test for the resource, common dialog and shell lowerings: icons and cursors from
//! RT_GROUP_ICON / RT_GROUP_CURSOR (BMP and PNG images), bitmaps, string tables, the common
//! dialogs answered through the ROSETTOST_TEST_* variables, special folders, drag and drop,
//! imm32, uxtheme and dwmapi. The test writes the image files the fixture's .rc embeds, builds
//! `tests/fixtures/gui_resources_win64.c` with MinGW, translates it with `--host-binary` and runs
//! it headless.

mod common;

use std::collections::HashMap;
use std::fs;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::process::Command;

fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .unwrap()
        .parent()
        .unwrap()
        .to_path_buf()
}

fn le16(v: &mut Vec<u8>, x: u16) {
    v.extend_from_slice(&x.to_le_bytes());
}
fn le32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_le_bytes());
}

/// A BITMAPINFOHEADER icon image: `bgra(x, y)` gives the color (top-down y) and `and(x, y)`
/// the AND mask bit. Heights are doubled, rows are bottom-up.
fn dib_image(
    w: u32,
    h: u32,
    bpp: u16,
    bgra: &dyn Fn(u32, u32) -> [u8; 4],
    and: &dyn Fn(u32, u32) -> bool,
) -> Vec<u8> {
    let mut v = Vec::new();
    le32(&mut v, 40);
    le32(&mut v, w);
    le32(&mut v, h * 2);
    le16(&mut v, 1);
    le16(&mut v, bpp);
    le32(&mut v, 0);
    le32(&mut v, 0);
    le32(&mut v, 0);
    le32(&mut v, 0);
    le32(&mut v, 0);
    le32(&mut v, 0);
    if bpp == 1 {
        v.extend_from_slice(&[0, 0, 0, 0, 255, 255, 255, 0]);
    }
    let stride = ((w * bpp as u32).div_ceil(32) * 4) as usize;
    for y in (0..h).rev() {
        let mut row = vec![0u8; stride];
        for x in 0..w {
            let p = bgra(x, y);
            match bpp {
                32 => row[(x * 4) as usize..(x * 4 + 4) as usize].copy_from_slice(&p),
                24 => row[(x * 3) as usize..(x * 3 + 3) as usize].copy_from_slice(&p[..3]),
                _ => {
                    if p[0] != 0 {
                        row[(x / 8) as usize] |= 0x80 >> (x % 8);
                    }
                }
            }
        }
        v.extend_from_slice(&row);
    }
    let and_stride = (w.div_ceil(32) * 4) as usize;
    for y in (0..h).rev() {
        let mut row = vec![0u8; and_stride];
        for x in 0..w {
            if and(x, y) {
                row[(x / 8) as usize] |= 0x80 >> (x % 8);
            }
        }
        v.extend_from_slice(&row);
    }
    v
}

/// An .ico (`kind` 1) or .cur (`kind` 2) file. Each image is (width, height, bpp or hot spot
/// x, y for cursors, data).
fn ico_file(kind: u16, images: &[(u32, u32, u16, u16, Vec<u8>)]) -> Vec<u8> {
    let mut v = Vec::new();
    le16(&mut v, 0);
    le16(&mut v, kind);
    le16(&mut v, images.len() as u16);
    let mut off = 6 + 16 * images.len() as u32;
    for (w, h, a, b, data) in images {
        v.push(if *w >= 256 { 0 } else { *w as u8 });
        v.push(if *h >= 256 { 0 } else { *h as u8 });
        v.push(0);
        v.push(0);
        if kind == 1 {
            le16(&mut v, 1);
            le16(&mut v, *a);
        } else {
            le16(&mut v, *a);
            le16(&mut v, *b);
        }
        le32(&mut v, data.len() as u32);
        le32(&mut v, off);
        off += data.len() as u32;
    }
    for (_, _, _, _, data) in images {
        v.extend_from_slice(data);
    }
    v
}

fn crc32(data: &[u8]) -> u32 {
    let mut c = 0xFFFF_FFFFu32;
    for &b in data {
        c ^= b as u32;
        for _ in 0..8 {
            c = if c & 1 != 0 {
                0xEDB8_8320 ^ (c >> 1)
            } else {
                c >> 1
            };
        }
    }
    !c
}

/// An RGBA PNG with stored (uncompressed) deflate blocks.
fn png_rgba(w: u32, h: u32, px: &dyn Fn(u32, u32) -> [u8; 4]) -> Vec<u8> {
    let mut raw = Vec::new();
    for y in 0..h {
        raw.push(0);
        for x in 0..w {
            raw.extend_from_slice(&px(x, y));
        }
    }
    let mut z = vec![0x78, 0x01];
    let chunks: Vec<&[u8]> = raw.chunks(65535).collect();
    for (i, ch) in chunks.iter().enumerate() {
        z.push(u8::from(i + 1 == chunks.len()));
        z.extend_from_slice(&(ch.len() as u16).to_le_bytes());
        z.extend_from_slice(&(!(ch.len() as u16)).to_le_bytes());
        z.extend_from_slice(ch);
    }
    let (mut a, mut b) = (1u32, 0u32);
    for &x in &raw {
        a = (a + x as u32) % 65521;
        b = (b + a) % 65521;
    }
    z.extend_from_slice(&((b << 16) | a).to_be_bytes());
    let mut v = b"\x89PNG\r\n\x1a\n".to_vec();
    let mut chunk = |kind: &[u8], data: &[u8]| {
        v.extend_from_slice(&(data.len() as u32).to_be_bytes());
        let mut c = kind.to_vec();
        c.extend_from_slice(data);
        v.extend_from_slice(&c);
        v.extend_from_slice(&crc32(&c).to_be_bytes());
    };
    let mut ihdr = Vec::new();
    ihdr.extend_from_slice(&w.to_be_bytes());
    ihdr.extend_from_slice(&h.to_be_bytes());
    ihdr.extend_from_slice(&[8, 6, 0, 0, 0]);
    chunk(b"IHDR", &ihdr);
    chunk(b"IDAT", &z);
    chunk(b"IEND", &[]);
    v
}

/// A 4 x 2, 8 bpp .bmp: top row indexes 0 1 2 3, bottom row 3 2 1 0, with the colors
/// RGB(10,20,30), red, green and blue.
fn pal8_bmp() -> Vec<u8> {
    let mut d = Vec::new();
    le32(&mut d, 40);
    le32(&mut d, 4);
    le32(&mut d, 2);
    le16(&mut d, 1);
    le16(&mut d, 8);
    le32(&mut d, 0);
    le32(&mut d, 8);
    le32(&mut d, 0);
    le32(&mut d, 0);
    le32(&mut d, 4);
    le32(&mut d, 0);
    d.extend_from_slice(&[30, 20, 10, 0, 0, 0, 255, 0, 0, 255, 0, 0, 255, 0, 0, 0]);
    d.extend_from_slice(&[3, 2, 1, 0]); // bottom row first
    d.extend_from_slice(&[0, 1, 2, 3]);
    let mut f = b"BM".to_vec();
    le32(&mut f, 14 + d.len() as u32);
    le32(&mut f, 0);
    le32(&mut f, 14 + 40 + 16);
    f.extend_from_slice(&d);
    f
}

fn write_images(dir: &Path) {
    let solid = |c: [u8; 4]| move |_: u32, _: u32| c;
    let opaque = |_: u32, _: u32| false;
    let sizes = ico_file(
        1,
        &[
            (
                16,
                16,
                32,
                0,
                dib_image(16, 16, 32, &solid([0, 0, 255, 255]), &opaque),
            ),
            (
                32,
                32,
                32,
                0,
                dib_image(
                    32,
                    32,
                    32,
                    &|x, _| [0, 255, 0, if x < 16 { 255 } else { 128 }],
                    &opaque,
                ),
            ),
            (
                48,
                48,
                32,
                0,
                dib_image(48, 48, 32, &solid([255, 0, 0, 255]), &opaque),
            ),
        ],
    );
    fs::write(dir.join("sizes.ico"), &sizes).unwrap();
    fs::write(dir.join("sizes_file.ico"), &sizes).unwrap();
    // left half transparent (mask 1, black), right top yellow, right bottom inverts (mask 1, white)
    let mask = dib_image(
        32,
        32,
        24,
        &|x, y| match (x < 16, y < 16) {
            (true, _) => [0, 0, 0, 0],
            (false, true) => [0, 255, 255, 0],
            (false, false) => [255, 255, 255, 0],
        },
        &|x, y| x < 16 || y >= 16,
    );
    fs::write(dir.join("mask.ico"), ico_file(1, &[(32, 32, 24, 0, mask)])).unwrap();
    let png = png_rgba(64, 64, &|_, y| {
        if y < 32 {
            [255, 0, 255, 255]
        } else {
            [0, 0, 0, 0]
        }
    });
    fs::write(dir.join("png.ico"), ico_file(1, &[(64, 64, 32, 0, png)])).unwrap();
    let cur = dib_image(32, 32, 1, &solid([0, 0, 0, 0]), &|x, _| x >= 8);
    fs::write(dir.join("hot.cur"), ico_file(2, &[(32, 32, 5, 7, cur)])).unwrap();
    let bmp = pal8_bmp();
    fs::write(dir.join("pal8.bmp"), &bmp).unwrap();
    fs::write(dir.join("pal8_file.bmp"), &bmp).unwrap();
}

fn win_path(p: &Path) -> String {
    format!("C:{}", p.to_str().unwrap().replace('/', "\\"))
}

fn rd16(b: &[u8], at: usize) -> usize {
    u16::from_le_bytes([b[at], b[at + 1]]) as usize
}
fn rd32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(b[at..at + 4].try_into().unwrap())
}

/// Two damaged copies of a PE file: in the first the RT_GROUP_ICON directory offset points far
/// outside the image, in the second the first icon group's data does.
fn damaged_icon_copies(exe: &[u8]) -> (Vec<u8>, Vec<u8>) {
    let pe = rd32(exe, 0x3C) as usize;
    let opt = pe + 24;
    let dirs = opt + if rd16(exe, opt) == 0x20B { 112 } else { 96 };
    let rsrc = rd32(exe, dirs + 16);
    let sect = opt + rd16(exe, pe + 20);
    let file_off = |rva: u32| {
        (0..rd16(exe, pe + 6))
            .map(|i| sect + 40 * i)
            .find_map(|s| {
                let (va, raw, len) = (rd32(exe, s + 12), rd32(exe, s + 20), rd32(exe, s + 16));
                (rva >= va && rva < va + len).then(|| (raw + rva - va) as usize)
            })
            .expect("RVA outside the sections")
    };
    let root = file_off(rsrc);
    let entry = |dir: usize, want: Option<u32>| {
        let n = rd16(exe, dir + 12) + rd16(exe, dir + 14);
        (0..n)
            .map(|i| dir + 16 + 8 * i)
            .find(|&e| want.is_none_or(|w| rd32(exe, e) == w))
            .expect("resource entry")
    };
    let sub = |e: usize| root + (rd32(exe, e + 4) & 0x7FFF_FFFF) as usize;
    let group_type = entry(root, Some(14));
    let mut bad_dir = exe.to_vec();
    bad_dir[group_type + 4..group_type + 8].copy_from_slice(&0xFFFF_FF00u32.to_le_bytes());
    let lang = entry(sub(entry(sub(group_type), None)), None);
    let data = sub(lang);
    let mut bad_data = exe.to_vec();
    bad_data[data..data + 4].copy_from_slice(&0xFFFF_FF00u32.to_le_bytes());
    (bad_dir, bad_data)
}

#[test]
fn resources_dialogs_and_shell_folders() {
    if !common::require_tool("x86_64-w64-mingw32-gcc")
        || !common::require_tool("x86_64-w64-mingw32-windres")
    {
        return;
    }
    let raw = std::env::temp_dir().join(format!("rosettost_gui_res_{}", std::process::id()));
    let _ = fs::remove_dir_all(&raw);
    fs::create_dir_all(&raw).unwrap();
    let dir = fs::canonicalize(&raw).unwrap();
    write_images(&dir);
    let docs = dir.join("docs");
    fs::create_dir_all(&docs).unwrap();
    // A home folder of the test's own, so the special folders don't depend on the machine.
    // Music and Movies are left out to check that missing folders are reported.
    let home = dir.join("home");
    for sub in [
        "Documents",
        "Desktop",
        "Pictures",
        "Library/Application Support",
    ] {
        fs::create_dir_all(home.join(sub)).unwrap();
    }
    fs::write(docs.join("report.txt"), "report").unwrap();
    fs::write(docs.join("notes.md"), "notes").unwrap();

    let fixture = repo_root().join("tests/fixtures/gui_resources_win64");
    let res = dir.join("res.o");
    let st = Command::new("x86_64-w64-mingw32-windres")
        .arg("--include-dir")
        .arg(&dir)
        .arg(fixture.with_extension("rc"))
        .args(["-O", "coff", "-o"])
        .arg(&res)
        .status()
        .unwrap();
    assert!(st.success(), "windres failed");
    // uxtheme's dark-mode exports exist by ordinal only.
    let uxtheme_ord = dir.join("libuxtheme_ord.a");
    let st = Command::new("x86_64-w64-mingw32-dlltool")
        .arg("-d")
        .arg(repo_root().join("tests/fixtures/gui_uxtheme_ordinals.def"))
        .arg("-l")
        .arg(&uxtheme_ord)
        .status()
        .unwrap();
    assert!(st.success(), "dlltool failed");
    // A DLL the program loads, so ExtractIconEx meets a loaded module with a file's name.
    let implib = dir.join("libmath_helper.a");
    let st = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-shared", "-nostdlib", "-e", "DllMain"])
        .arg(format!("-Wl,--out-implib,{}", implib.display()))
        .arg(repo_root().join("tests/fixtures/math_helper_dll_win64.c"))
        .args(["-lkernel32", "-o"])
        .arg(dir.join("math_helper.dll"))
        .status()
        .unwrap();
    assert!(st.success(), "failed to compile the DLL");
    let exe = dir.join("gui_resources_win64.exe");
    let st = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-nostdlib", "-e", "entry", "-mwindows"])
        .arg(fixture.with_extension("c"))
        .arg(&res)
        .arg(&implib)
        .arg("-o")
        .arg(&exe)
        .arg(&uxtheme_ord)
        .args([
            "-luser32",
            "-lgdi32",
            "-lcomdlg32",
            "-lshell32",
            "-limm32",
            "-luxtheme",
            "-ldwmapi",
            "-lwininet",
            "-lole32",
            "-lcomctl32",
            "-lkernel32",
        ])
        .status()
        .unwrap();
    assert!(st.success(), "failed to compile the fixture");
    let bin = dir.join("gui_resources");
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    // ExtractIconEx reads these copies from disk without loading them.
    fs::copy(&exe, dir.join("icons_copy.exe")).unwrap();
    for i in 0..20 {
        fs::copy(&exe, dir.join(format!("icons_copy_{i}.exe"))).unwrap();
    }
    fs::create_dir_all(dir.join("other")).unwrap();
    fs::copy(&exe, dir.join("other/math_helper.dll")).unwrap();
    let (bad_dir, bad_data) = damaged_icon_copies(&fs::read(&exe).unwrap());
    fs::write(dir.join("icons_bad_dir.exe"), bad_dir).unwrap();
    fs::write(dir.join("icons_bad_data.exe"), bad_data).unwrap();
    let report = docs.join("report.txt");
    let notes = docs.join("notes.md");
    // A local HTTP responder for the fixture's WinINet checks.
    let http = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let http_url = format!("http://{}/", http.local_addr().unwrap());
    std::thread::spawn(move || {
        for mut s in http.incoming().flatten() {
            let mut req = [0u8; 4096];
            let _ = s.read(&mut req);
            let _ = s.write_all(
                b"HTTP/1.1 200 OK\r\nServer: rt-test\r\nSet-Cookie: a=b\r\nContent-Length: 2\r\nConnection: close\r\n\r\nhi",
            );
        }
    });
    let mut run = Command::new(&bin);
    if cfg!(target_os = "macos") {
        // An inherited setting would skip the PNG and WinINet checks the Mac can run.
        run.env_remove("ROSETTOST_TEST_NO_PNG");
        run.env_remove("ROSETTOST_TEST_NO_INET");
    } else {
        run.env("ROSETTOST_TEST_NO_PNG", "1");
        run.env("ROSETTOST_TEST_NO_INET", "1");
    }
    let out = run
        .current_dir(&dir)
        .env("HOME", &home)
        .env("ROSETTOST_HEADLESS_GUI", "1")
        .env(
            "ROSETTOST_TEST_OPEN_FILE",
            format!("{}|{}", report.display(), notes.display()),
        )
        .env("ROSETTOST_TEST_SAVE_FILE", docs.join("new report"))
        .env("ROSETTOST_TEST_CHOOSE_COLOR", "336699")
        .env("ROSETTOST_TEST_CHOOSE_FONT", "Menlo,13,bold")
        .env("ROSETTOST_TEST_PICK_FOLDER", &docs)
        .env("ROSETTOST_TEST_DROP_FILES", &report)
        .env("RT_FIXTURE_HTTP_URL", &http_url)
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        !stdout.contains("FAIL") && stdout.contains("gui_res=ok") && out.status.success(),
        "fixture reported failures (exit {:?}):\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    let kv: HashMap<&str, &str> = stdout.lines().filter_map(|l| l.split_once('=')).collect();
    assert_eq!(kv["open"], win_path(&report));
    assert_eq!(kv["multi_dir"], win_path(&docs));
    assert_eq!(kv["save"], win_path(&docs.join("new report.txt")));
    assert_eq!(kv["browse"], win_path(&docs));
    assert_eq!(kv["dropped"], win_path(&report));

    // The special folders are the Mac's own, under the home folder.
    for (csidl, sub) in [
        (0x05, "Documents"),
        (0x1a, "Library/Application Support"),
        (0x1c, "Library/Application Support"),
        (0x10, "Desktop"),
        (0x28, ""),
        (0x27, "Pictures"),
        (0x0d, "Music"),
        (0x0e, "Movies"),
    ] {
        let p = if sub.is_empty() {
            home.clone()
        } else {
            home.join(sub)
        };
        let want = if p.is_dir() {
            win_path(&p)
        } else {
            "missing".to_string()
        };
        assert_eq!(
            kv[format!("folder_{csidl}").as_str()],
            want,
            "CSIDL {csidl:#x}"
        );
    }
    let _ = fs::remove_dir_all(&dir);
}
