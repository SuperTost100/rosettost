use std::fs;
use std::path::PathBuf;
use std::process::Command;

fn rosettost_bin() -> PathBuf {
    PathBuf::from(env!("CARGO_BIN_EXE_rosettost"))
}

fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .unwrap()
        .parent()
        .unwrap()
        .to_path_buf()
}

/// Constructs a real Windows ARM64 (AArch64, `IMAGE_FILE_MACHINE_ARM64 = 0xAA64`) PE32+ executable
/// containing native AArch64 machine code that computes `fib(10) == 55`, formats `arm64_fib10=55\n`,
/// and calls `KERNEL32.dll!GetStdHandle`, `WriteFile`, and `ExitProcess` through ARM64 IAT thunks.
fn build_real_windows_arm64_pe() -> Vec<u8> {
    const IMAGE_BASE: u64 = 0x0001_4000_0000;
    const TEXT_RVA: u32 = 0x1000;
    const RDATA_RVA: u32 = 0x2000;
    const SIZE_OF_IMAGE: u32 = 0x3000;

    // Layout inside .rdata (RVA 0x2000):
    // 0x2000: IAT (3 x 8 bytes + 8-byte null terminator = 32 bytes)
    //   0x2000: GetStdHandle
    //   0x2008: WriteFile
    //   0x2010: ExitProcess
    // 0x2020: ILT (mirror of IAT)
    // 0x2040: Import Directory (2 x 20 = 40 bytes)
    // 0x2080: "KERNEL32.dll\0"
    // 0x20A0: Hint/Name "GetStdHandle\0"
    // 0x20C0: Hint/Name "WriteFile\0"
    // 0x20E0: Hint/Name "ExitProcess\0"
    // 0x2100: "arm64_fib10=" (12 bytes)
    let mut rdata = vec![0u8; 0x200];
    let put_u32 = |buf: &mut [u8], off: usize, v: u32| {
        buf[off..off + 4].copy_from_slice(&v.to_le_bytes());
    };
    let put_u64 = |buf: &mut [u8], off: usize, v: u64| {
        buf[off..off + 8].copy_from_slice(&v.to_le_bytes());
    };

    // IAT & ILT point to Hint/Name entries
    put_u64(&mut rdata, 0x00, 0x20A0);
    put_u64(&mut rdata, 0x08, 0x20C0);
    put_u64(&mut rdata, 0x10, 0x20E0);
    put_u64(&mut rdata, 0x20, 0x20A0);
    put_u64(&mut rdata, 0x28, 0x20C0);
    put_u64(&mut rdata, 0x30, 0x20E0);

    // Import Descriptor
    put_u32(&mut rdata, 0x40, RDATA_RVA + 0x20); // OriginalFirstThunk (ILT)
    put_u32(&mut rdata, 0x40 + 12, RDATA_RVA + 0x80); // Name
    put_u32(&mut rdata, 0x40 + 16, RDATA_RVA); // FirstThunk (IAT)

    rdata[0x80..0x80 + 13].copy_from_slice(b"KERNEL32.dll\0");
    rdata[0xA2..0xA2 + 13].copy_from_slice(b"GetStdHandle\0");
    rdata[0xC2..0xC2 + 10].copy_from_slice(b"WriteFile\0");
    rdata[0xE2..0xE2 + 12].copy_from_slice(b"ExitProcess\0");
    rdata[0x100..0x100 + 12].copy_from_slice(b"arm64_fib10=");

    // Assemble real AArch64 instructions for .text (RVA 0x1000):
    // Helper encoders:
    let adrp = |rd: u32, imm_pages: i32| -> u32 {
        let imm = (imm_pages as u32) & 0x1F_FFFF;
        let immlo = imm & 3;
        let immhi = (imm >> 2) & 0x7_FFFF;
        0x9000_0000 | (immlo << 29) | (immhi << 5) | rd
    };
    let add_imm64 = |rd: u32, rn: u32, imm12: u32| -> u32 {
        0x9100_0000 | ((imm12 & 0xFFF) << 10) | (rn << 5) | rd
    };
    let sub_imm64 = |rd: u32, rn: u32, imm12: u32| -> u32 {
        0xD100_0000 | ((imm12 & 0xFFF) << 10) | (rn << 5) | rd
    };
    let ldr_uimm64 = |rt: u32, rn: u32, byte_off: u32| -> u32 {
        0xF940_0000 | (((byte_off / 8) & 0xFFF) << 10) | (rn << 5) | rt
    };
    let ldrb_uimm = |rt: u32, rn: u32, byte_off: u32| -> u32 {
        0x3940_0000 | ((byte_off & 0xFFF) << 10) | (rn << 5) | rt
    };
    let strb_uimm = |rt: u32, rn: u32, byte_off: u32| -> u32 {
        0x3900_0000 | ((byte_off & 0xFFF) << 10) | (rn << 5) | rt
    };
    let stp_pre64 = |rt1: u32, rt2: u32, rn: u32, imm_bytes: i32| -> u32 {
        let imm7 = ((imm_bytes / 8) as u32) & 0x7F;
        0xA980_0000 | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1
    };
    let ldp_post64 = |rt1: u32, rt2: u32, rn: u32, imm_bytes: i32| -> u32 {
        let imm7 = ((imm_bytes / 8) as u32) & 0x7F;
        0xA8C0_0000 | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1
    };
    let movz64 = |rd: u32, imm16: u32| -> u32 { 0xD280_0000 | ((imm16 & 0xFFFF) << 5) | rd };
    let movn64 = |rd: u32, imm16: u32| -> u32 { 0x9280_0000 | ((imm16 & 0xFFFF) << 5) | rd };
    let mov_reg64 = |rd: u32, rm: u32| -> u32 { 0xAA00_03E0 | (rm << 16) | rd }; // ORR Xd, XZR, Xm
    let add_reg64 =
        |rd: u32, rn: u32, rm: u32| -> u32 { 0x8B00_0000 | (rm << 16) | (rn << 5) | rd };
    let cmp_imm64 = |rn: u32, imm12: u32| -> u32 {
        0xF100_001F | ((imm12 & 0xFFF) << 10) | (rn << 5) // SUBS XZR, Xn, #imm12
    };
    let udiv64 = |rd: u32, rn: u32, rm: u32| -> u32 { 0x9AC0_0800 | (rm << 16) | (rn << 5) | rd };
    let msub64 = |rd: u32, rn: u32, rm: u32, ra: u32| -> u32 {
        0x9B00_8000 | (rm << 16) | (ra << 10) | (rn << 5) | rd
    };
    let b_cond = |cond: u32, delta_insns: i32| -> u32 {
        0x5400_0000 | (((delta_insns as u32) & 0x7_FFFF) << 5) | (cond & 0xF)
    };
    let bl = |delta_insns: i32| -> u32 { 0x9400_0000 | ((delta_insns as u32) & 0x3FF_FFFF) };
    let br = |rn: u32| -> u32 { 0xD61F_0000 | (rn << 5) };
    let ret = 0xD65F_03C0u32;

    let mut code: Vec<u32> = Vec::with_capacity(80);
    // Place IAT thunks at fixed offsets first? Put entry at 0x1000, fib at 0x10A0, thunks at 0x1100.
    // Build entry (starting at index 0, RVA 0x1000):
    // 0: sub sp, sp, #64
    code.push(sub_imm64(31, 31, 64));
    // 1: mov x0, #10
    code.push(movz64(0, 10));
    // 2: bl fib (target index 40, RVA 0x10A0 -> delta = +38)
    code.push(bl(38));
    // 3: mov x19, x0 (x19 = fib(10) = 55)
    code.push(mov_reg64(19, 0));
    // 4: adrp x20, +1 page (0x2000)
    code.push(adrp(20, 1));
    // 5: add x20, x20, #0x100 ("arm64_fib10=")
    code.push(add_imm64(20, 20, 0x100));
    // Copy 12 bytes from [x20] into [sp + 0..12]
    // 6: mov x21, #0
    code.push(movz64(21, 0));
    // loop at index 7:
    // 7: add x22, x20, x21
    code.push(add_reg64(22, 20, 21));
    // 8: ldrb w23, [x22, #0]
    code.push(ldrb_uimm(23, 22, 0));
    // 9: add x24, sp, #0  (use mov via add sp, #0)
    code.push(add_imm64(24, 31, 0));
    // 10: add x24, x24, x21
    code.push(add_reg64(24, 24, 21));
    // 11: strb w23, [x24, #0]
    code.push(strb_uimm(23, 24, 0));
    // 12: add x21, x21, #1
    code.push(add_imm64(21, 21, 1));
    // 13: cmp x21, #12
    code.push(cmp_imm64(21, 12));
    // 14: b.lt -7 (back to index 7)
    code.push(b_cond(11, -7));

    // Format two-digit decimal fib(10) = 55 into [sp + 12], [sp + 13], '\n' into [sp + 14]
    // 15: mov x21, #10
    code.push(movz64(21, 10));
    // 16: udiv x22, x19, x21  (tens = 5)
    code.push(udiv64(22, 19, 21));
    // 17: msub x23, x22, x21, x19 (ones = 5)
    code.push(msub64(23, 22, 21, 19));
    // 18: add x22, x22, #'0'
    code.push(add_imm64(22, 22, b'0' as u32));
    // 19: add x23, x23, #'0'
    code.push(add_imm64(23, 23, b'0' as u32));
    // 20: mov x24, #'\n'
    code.push(movz64(24, b'\n' as u32));
    // 21: strb w22, [sp, #12]
    code.push(strb_uimm(22, 31, 12));
    // 22: strb w23, [sp, #13]
    code.push(strb_uimm(23, 31, 13));
    // 23: strb w24, [sp, #14]
    code.push(strb_uimm(24, 31, 14));

    // Call GetStdHandle(-11) -> ~10 = -11
    // 24: movn x0, #10 (-11)
    code.push(movn64(0, 10));
    // 25: bl thunk_GetStdHandle (index 64, RVA 0x1100 -> delta = +39)
    code.push(bl(39));

    // Call WriteFile(x0=handle, x1=sp, x2=15, x3=sp+32, x4=0)
    // 26: add x1, sp, #0
    code.push(add_imm64(1, 31, 0));
    // 27: mov x2, #15
    code.push(movz64(2, 15));
    // 28: add x3, sp, #32
    code.push(add_imm64(3, 31, 32));
    // 29: mov x4, #0
    code.push(movz64(4, 0));
    // 30: bl thunk_WriteFile (index 68, RVA 0x1110 -> delta = +38)
    code.push(bl(38));

    // Call ExitProcess(0)
    // 31: mov x0, #0
    code.push(movz64(0, 0));
    // 32: bl thunk_ExitProcess (index 72, RVA 0x1120 -> delta = +40)
    code.push(bl(40));
    // 33: ret
    code.push(ret);

    // Pad up to index 40 (RVA 0x10A0) with NOPs
    while code.len() < 40 {
        code.push(0xD503_201F);
    }

    // Recursive fib(x0) at index 40 (RVA 0x10A0):
    // 40: cmp x0, #1
    code.push(cmp_imm64(0, 1));
    // 41: b.gt +2 (index 43)
    code.push(b_cond(12, 2));
    // 42: ret
    code.push(ret);
    // 43: stp x29, x30, [sp, #-32]!
    code.push(stp_pre64(29, 30, 31, -32));
    // 44: stp x19, x20, [sp, #16]  (signed offset mode: 0xA900_0000 | (2<<15) | (20<<10) | (31<<5) | 19)
    code.push(0xA900_0000 | (2 << 15) | (20 << 10) | (31 << 5) | 19);
    // 45: mov x19, x0
    code.push(mov_reg64(19, 0));
    // 46: sub x0, x19, #1
    code.push(sub_imm64(0, 19, 1));
    // 47: bl fib (index 40 -> delta = -7)
    code.push(bl(-7));
    // 48: mov x20, x0
    code.push(mov_reg64(20, 0));
    // 49: sub x0, x19, #2
    code.push(sub_imm64(0, 19, 2));
    // 50: bl fib (index 40 -> delta = -10)
    code.push(bl(-10));
    // 51: add x0, x20, x0
    code.push(add_reg64(0, 20, 0));
    // 52: ldp x19, x20, [sp, #16]
    code.push(0xA940_0000 | (2 << 15) | (20 << 10) | (31 << 5) | 19);
    // 53: ldp x29, x30, [sp], #32
    code.push(ldp_post64(29, 30, 31, 32));
    // 54: ret
    code.push(ret);

    // Pad to index 64 (RVA 0x1100) for IAT thunks
    while code.len() < 64 {
        code.push(0xD503_201F);
    }

    // Thunk 0: GetStdHandle (IAT 0x2000) at index 64
    code.push(adrp(16, 1));
    code.push(ldr_uimm64(16, 16, 0x00));
    code.push(br(16));
    code.push(0xD503_201F);

    // Thunk 1: WriteFile (IAT 0x2008) at index 68
    code.push(adrp(16, 1));
    code.push(ldr_uimm64(16, 16, 0x08));
    code.push(br(16));
    code.push(0xD503_201F);

    // Thunk 2: ExitProcess (IAT 0x2010) at index 72
    code.push(adrp(16, 1));
    code.push(ldr_uimm64(16, 16, 0x10));
    code.push(br(16));
    code.push(0xD503_201F);

    let mut text = vec![0u8; 0x200];
    for (i, w) in code.iter().enumerate() {
        text[i * 4..i * 4 + 4].copy_from_slice(&w.to_le_bytes());
    }

    // Build complete PE32+ file: headers (0x200) + .text (0x200) + .rdata (0x200)
    let mut pe = vec![0u8; 0x600];
    pe[0..2].copy_from_slice(b"MZ");
    pe[0x3C..0x40].copy_from_slice(&0x80u32.to_le_bytes());
    pe[0x80..0x84].copy_from_slice(b"PE\0\0");

    // COFF header at 0x84
    let coff = 0x84;
    pe[coff..coff + 2].copy_from_slice(&0xAA64u16.to_le_bytes()); // IMAGE_FILE_MACHINE_ARM64
    pe[coff + 2..coff + 4].copy_from_slice(&2u16.to_le_bytes()); // NumberOfSections
    pe[coff + 16..coff + 18].copy_from_slice(&240u16.to_le_bytes()); // SizeOfOptionalHeader (PE32+)
    pe[coff + 18..coff + 20].copy_from_slice(&0x0022u16.to_le_bytes()); // EXECUTABLE | LARGE_ADDRESS_AWARE

    // Optional header PE32+ at 0x98
    let opt = coff + 20;
    pe[opt..opt + 2].copy_from_slice(&0x020Bu16.to_le_bytes()); // PE32+
    pe[opt + 16..opt + 20].copy_from_slice(&TEXT_RVA.to_le_bytes()); // EntryPoint
    pe[opt + 24..opt + 32].copy_from_slice(&IMAGE_BASE.to_le_bytes()); // ImageBase
    pe[opt + 56..opt + 60].copy_from_slice(&SIZE_OF_IMAGE.to_le_bytes()); // SizeOfImage
    pe[opt + 60..opt + 64].copy_from_slice(&0x200u32.to_le_bytes()); // SizeOfHeaders
    pe[opt + 68..opt + 70].copy_from_slice(&3u16.to_le_bytes()); // Subsystem = Console
    pe[opt + 108..opt + 112].copy_from_slice(&16u32.to_le_bytes()); // NumberOfRvaAndSizes
    // DataDirectory[1] = Import Directory at opt + 112 + 8
    pe[opt + 120..opt + 124].copy_from_slice(&(RDATA_RVA + 0x40).to_le_bytes());
    pe[opt + 124..opt + 128].copy_from_slice(&40u32.to_le_bytes());

    // Section headers at opt + 240 = 0x188
    let sec0 = opt + 240;
    pe[sec0..sec0 + 5].copy_from_slice(b".text");
    pe[sec0 + 8..sec0 + 12].copy_from_slice(&0x200u32.to_le_bytes()); // VirtualSize
    pe[sec0 + 12..sec0 + 16].copy_from_slice(&TEXT_RVA.to_le_bytes()); // VirtualAddress
    pe[sec0 + 16..sec0 + 20].copy_from_slice(&0x200u32.to_le_bytes()); // SizeOfRawData
    pe[sec0 + 20..sec0 + 24].copy_from_slice(&0x200u32.to_le_bytes()); // PointerToRawData
    pe[sec0 + 36..sec0 + 40].copy_from_slice(&0x6000_0020u32.to_le_bytes()); // RX CODE

    let sec1 = sec0 + 40;
    pe[sec1..sec1 + 6].copy_from_slice(b".rdata");
    pe[sec1 + 8..sec1 + 12].copy_from_slice(&0x200u32.to_le_bytes());
    pe[sec1 + 12..sec1 + 16].copy_from_slice(&RDATA_RVA.to_le_bytes());
    pe[sec1 + 16..sec1 + 20].copy_from_slice(&0x200u32.to_le_bytes());
    pe[sec1 + 20..sec1 + 24].copy_from_slice(&0x400u32.to_le_bytes());
    pe[sec1 + 36..sec1 + 40].copy_from_slice(&0x4000_0040u32.to_le_bytes()); // R INIT_DATA

    pe[0x200..0x400].copy_from_slice(&text);
    pe[0x400..0x600].copy_from_slice(&rdata);
    pe
}

#[test]
fn end_to_end_windows_arm64_executes_natively() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_arm64_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("hello_arm64.exe");
    fs::write(&exe, build_real_windows_arm64_pe()).unwrap();

    let inspect = Command::new(rosettost_bin())
        .args(["inspect"])
        .arg(&exe)
        .output()
        .unwrap();
    assert!(
        inspect.status.success(),
        "inspect failed: {}",
        String::from_utf8_lossy(&inspect.stderr)
    );
    let inspect_out = String::from_utf8_lossy(&inspect.stdout);
    assert!(
        inspect_out.contains("ARM64 (AArch64) (supported)")
            && inspect_out.contains("Status: READY"),
        "unexpected inspect output:\n{inspect_out}"
    );

    let native_bin = tmp.join("hello_arm64_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&native_bin).output().unwrap();
    assert!(
        run.status.success(),
        "translated ARM64 binary exited {:?}: stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&run.stdout).trim(),
        "arm64_fib10=55"
    );

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn end_to_end_windows_x86_32bit_executes_natively() {
    if Command::new("i686-w64-mingw32-gcc")
        .arg("--version")
        .output()
        .is_err()
    {
        return;
    }

    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_x86_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let src = repo_root().join("tests/fixtures/hello_win32.c");
    let exe = tmp.join("hello_win32.exe");
    let cc = Command::new("i686-w64-mingw32-gcc")
        .args(["-O2", "-fno-builtin", "-nostdlib", "-e", "_entry@0"])
        .arg(&src)
        .args(["-lkernel32", "-ladvapi32", "-o"])
        .arg(&exe)
        .output()
        .unwrap();
    assert!(
        cc.status.success(),
        "i686-w64-mingw32-gcc failed: {}",
        String::from_utf8_lossy(&cc.stderr)
    );

    let inspect = Command::new(rosettost_bin())
        .args(["inspect"])
        .arg(&exe)
        .output()
        .unwrap();
    assert!(inspect.status.success());
    let inspect_out = String::from_utf8_lossy(&inspect.stdout);
    assert!(
        inspect_out.contains("x86 (32-bit) (supported)") && inspect_out.contains("Status: READY"),
        "unexpected inspect output:\n{inspect_out}"
    );

    let native_bin = tmp.join("hello_win32_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let reg_dir = tmp.join("reg_x86");
    let run = Command::new(&native_bin)
        .env("ROSETTOST_REG_DIR", &reg_dir)
        .output()
        .unwrap();
    assert!(
        run.status.success(),
        "translated x86 binary exited {:?}: stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&run.stdout).trim(),
        "win32_x86=x86_ok fib10=55 reg=321"
    );

    let _ = fs::remove_dir_all(&tmp);
}
