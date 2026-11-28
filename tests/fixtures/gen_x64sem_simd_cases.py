"""Generates tests/fixtures/x64sem_simd_cases.h: one CASE line per instruction form.

Run from the repository root:
    python3 tests/fixtures/gen_x64sem_simd_cases.py tests/fixtures/x64sem_simd_cases.h
"""
import sys

cases = []  # (asm body, flag mask)
FULL = 0x8C5  # CF PF ZF SF OF


def c(body, mask=FULL):
    cases.append((body, mask))


def bin3(op, w256=True, legacy=True, vex=True, imm=None):
    i = f"${imm}, " if imm is not None else ""
    if legacy:
        c(f"{op} {i}%%xmm1, %%xmm0")
        c(f"{op} {i}(%1), %%xmm0")
    if vex:
        c(f"v{op} {i}%%xmm2, %%xmm1, %%xmm0")
        c(f"v{op} {i}(%1), %%xmm1, %%xmm0")
        if w256:
            c(f"v{op} {i}%%ymm2, %%ymm1, %%ymm0")
            c(f"v{op} {i}(%1), %%ymm1, %%ymm0")


def un2(op, w256=True, legacy=True, vex=True, imm=None, src256="ymm"):
    i = f"${imm}, " if imm is not None else ""
    if legacy:
        c(f"{op} {i}%%xmm1, %%xmm0")
        c(f"{op} {i}(%1), %%xmm0")
    if vex:
        c(f"v{op} {i}%%xmm1, %%xmm0")
        c(f"v{op} {i}(%1), %%xmm0")
        if w256:
            c(f"v{op} {i}%%{src256}1, %%ymm0")
            c(f"v{op} {i}(%1), %%ymm0")


int_ops = """paddb paddw paddd paddq psubb psubw psubd psubq paddsb paddsw paddusb paddusw psubsb
psubsw psubusb psubusw pmullw pmulhw pmulhuw pmulld pmulhrsw pavgb pavgw pand pandn por pxor
pcmpeqb pcmpeqw pcmpeqd pcmpeqq pcmpgtb pcmpgtw pcmpgtd pcmpgtq pminub pminuw pminud pminsb
pminsw pminsd pmaxub pmaxuw pmaxud pmaxsb pmaxsw pmaxsd psignb psignw psignd pmuludq pmuldq
pmaddwd pmaddubsw psadbw phaddw phaddd phaddsw phsubw phsubd phsubsw pshufb punpcklbw punpcklwd
punpckldq punpcklqdq punpckhbw punpckhwd punpckhdq punpckhqdq packsswb packssdw packuswb
packusdw""".split()
for op in int_ops:
    bin3(op)
fp_ops = """addps addpd subps subpd mulps mulpd divps divpd minps minpd maxps maxpd andps andpd andnps
andnpd orps orpd xorps xorpd addsubps addsubpd haddps haddpd hsubps hsubpd unpcklps unpcklpd
unpckhps unpckhpd""".split()
for op in fp_ops:
    bin3(op)
for op in "addss addsd subss subsd mulss mulsd divss divsd minss minsd maxss maxsd sqrtss sqrtsd cvtss2sd cvtsd2ss".split():
    bin3(op, w256=False)
bin3("palignr", imm=5)
bin3("palignr", imm=19)
bin3("shufps", imm="0x1b")
bin3("shufpd", imm=5)
bin3("blendps", imm="0x5a")
bin3("blendpd", imm=6)
bin3("pblendw", imm="0xa5")
bin3("dpps", imm="0xf3")
bin3("dpps", imm="0x71")
bin3("dppd", imm="0x31", w256=False)
bin3("mpsadbw", imm=5)
bin3("mpsadbw", imm="0x2e")
bin3("insertps", imm="0x9c", w256=False)
bin3("insertps", imm="0x61", w256=False)
for k in range(8):
    bin3("cmpps", imm=k)
    bin3("cmppd", imm=k)
    bin3("cmpss", imm=k, w256=False, legacy=False)
    bin3("cmpsd", imm=k, w256=False, legacy=False)
for k in [8, 9, 10, 11, 12, 13, 14, 15, 17, 29]:
    bin3("cmpps", imm=k, legacy=False)
    bin3("cmpsd", imm=k, legacy=False, w256=False)
for k in [0, 1, 2, 3, 4, 9]:
    bin3("roundss", imm=k, legacy=False, w256=False)
    bin3("roundsd", imm=k, legacy=False, w256=False)
for k in ["0x00", "0x11", "0x01", "0x10"]:
    bin3("pclmulqdq", imm=k, w256=False)
for op in ["aesenc", "aesenclast", "aesdec", "aesdeclast"]:
    bin3(op, w256=False)
for k in range(4):
    bin3("sha1rnds4", imm=k, vex=False)
for op in ["sha1nexte", "sha1msg1", "sha1msg2", "sha256msg1", "sha256msg2"]:
    bin3(op, vex=False)
c("sha256rnds2 %%xmm0, %%xmm2, %%xmm1")
c("sha256rnds2 %%xmm0, (%1), %%xmm1")
bin3("pblendd", imm="0x5a", legacy=False)
c("vperm2i128 $0x31, %%ymm2, %%ymm1, %%ymm0")
c("vperm2i128 $0x28, (%1), %%ymm1, %%ymm0")
c("vperm2f128 $0x83, %%ymm2, %%ymm1, %%ymm0")
c("vperm2f128 $0x12, (%1), %%ymm1, %%ymm0")
c("vinserti128 $1, %%xmm2, %%ymm1, %%ymm0")
c("vinserti128 $0, (%1), %%ymm1, %%ymm0")
c("vinsertf128 $1, (%1), %%ymm1, %%ymm0")
c("vpermd %%ymm2, %%ymm1, %%ymm0")
c("vpermd (%1), %%ymm1, %%ymm0")
c("vpermps %%ymm2, %%ymm1, %%ymm0")
for op in ["psllvd", "psllvq", "psrlvd", "psrlvq", "psravd", "permilps", "permilpd"]:
    bin3(op, legacy=False)
# The variable shifts with small counts too.
c("vpsrld $27, %%ymm2, %%ymm2\n vpsllvd %%ymm2, %%ymm1, %%ymm0")
c("vpsrlq $58, %%ymm2, %%ymm2\n vpsrlvq %%ymm2, %%ymm1, %%ymm0")
c("vpsrld $27, %%ymm2, %%ymm2\n vpsravd %%ymm2, %%ymm1, %%ymm0")

for op in ["pabsb", "pabsw", "pabsd", "sqrtps", "sqrtpd", "cvtdq2ps", "cvtps2dq", "cvttps2dq", "movsldup", "movshdup", "movddup"]:
    un2(op)
for k in [0, 1, 2, 3, 4, 8, 13]:
    un2("roundps", imm=k)
    un2("roundpd", imm=k)
for k in ["0x1b", "0xe4", "0x4e"]:
    un2("pshufd", imm=k)
    un2("pshuflw", imm=k)
    un2("pshufhw", imm=k)
for op in ["cvtps2pd", "cvtdq2pd"]:
    c(f"{op} %%xmm1, %%xmm0")
    c(f"{op} (%1), %%xmm0")
    c(f"v{op} %%xmm1, %%xmm0")
    c(f"v{op} %%xmm1, %%ymm0")
    c(f"v{op} (%1), %%ymm0")
for op in ["cvtpd2ps", "cvtpd2dq", "cvttpd2dq"]:
    c(f"{op} %%xmm1, %%xmm0")
    c(f"{op} (%1), %%xmm0")
    c(f"v{op} %%xmm1, %%xmm0")
    c(f"v{op} %%ymm1, %%xmm0")
    c(f"v{op}x (%1), %%xmm0")
    c(f"v{op}y (%1), %%xmm0")
for k in [3, 17]:
    c(f"vpslldq ${k}, %%xmm1, %%xmm0")
    c(f"vpslldq ${k}, %%ymm1, %%ymm0")
    c(f"vpsrldq ${k}, %%ymm1, %%ymm0")
un2("phminposuw", w256=False)
for op in ["pmovsxbw", "pmovsxbd", "pmovsxbq", "pmovsxwd", "pmovsxwq", "pmovsxdq", "pmovzxbw", "pmovzxbd", "pmovzxbq", "pmovzxwd", "pmovzxwq", "pmovzxdq"]:
    un2(op, src256="xmm")
for op in ["broadcastss", "pbroadcastb", "pbroadcastw", "pbroadcastd", "pbroadcastq"]:
    c(f"v{op} %%xmm1, %%xmm0")
    c(f"v{op} %%xmm1, %%ymm0")
    c(f"v{op} (%1), %%ymm0")
c("vbroadcastss (%1), %%xmm0")
c("vbroadcastsd %%xmm1, %%ymm0")
c("vbroadcastsd (%1), %%ymm0")
c("vbroadcasti128 (%1), %%ymm0")
c("vbroadcastf128 (%1), %%ymm0")
c("vextracti128 $1, %%ymm1, %%xmm0")
c("vextracti128 $0, %%ymm1, %%xmm0")
c("vextractf128 $1, %%ymm1, (%1)")
c("vpermq $0x1b, %%ymm1, %%ymm0")
c("vpermq $0x4e, (%1), %%ymm0")
c("vpermpd $0x93, %%ymm1, %%ymm0")
for k in ["0x1b", "0x5"]:
    un2("permilps", imm=k, legacy=False)
    un2("permilpd", imm=k, legacy=False)
un2("aesimc", w256=False)
un2("aeskeygenassist", imm="0x1b", w256=False)
un2("aeskeygenassist", imm="0x80", w256=False)
c("vcvtph2ps %%xmm1, %%xmm0")
c("vcvtph2ps %%xmm1, %%ymm0")
c("vcvtph2ps (%1), %%ymm0")
for k in [0, 1, 2, 3, 4]:
    c(f"vcvtps2ph ${k}, %%xmm1, %%xmm0")
    c(f"vcvtps2ph ${k}, %%ymm1, %%xmm0")
c("vcvtps2ph $0, %%ymm1, (%1)")

# Shifts by immediate and by a vector count.
for op in ["psllw", "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad"]:
    for k in [3, 17, 40]:
        c(f"{op} ${k}, %%xmm0")
        c(f"v{op} ${k}, %%ymm1, %%ymm0")
    c(f"{op} %%xmm1, %%xmm0")
    c(f"mov $13, %%r11d\n movd %%r11d, %%xmm3\n {op} %%xmm3, %%xmm0")
    c(f"mov $13, %%r11d\n vmovd %%r11d, %%xmm3\n v{op} %%xmm3, %%ymm1, %%ymm0")
    c(f"v{op} (%1), %%xmm1, %%xmm0")

# Moves.
for op in ["movaps", "movups", "movapd", "movupd", "movdqa", "movdqu"]:
    c(f"v{op} %%xmm1, %%xmm0")
    c(f"v{op} %%ymm1, %%ymm0")
    c(f"v{op} (%1), %%xmm0")
    c(f"v{op} (%1), %%ymm0")
    c(f"v{op} %%ymm1, 32(%1)")
    c(f"v{op} %%xmm1, 32(%1)")
c("vmovntps %%ymm1, (%1)")
c("vmovntpd %%xmm1, (%1)")
c("vmovntdq %%ymm1, (%1)")
c("vmovntdqa (%1), %%ymm0")
c("movntdqa (%1), %%xmm0")
c("vlddqu 3(%1), %%ymm0")
c("lddqu 3(%1), %%xmm0")
c("vmovq %%xmm1, %%xmm0")
c("vmovq (%1), %%xmm0")
c("vmovq %%xmm1, (%1)")
c("vmovq %%xmm1, %%rax")
c("vmovq %%rcx, %%xmm0")
c("vmovd %%xmm1, %%eax")
c("vmovd %%ecx, %%xmm0")
c("vmovd (%1), %%xmm0")
c("vmovd %%xmm1, (%1)")
for op in ["movss", "movsd"]:
    c(f"v{op} (%1), %%xmm0")
    c(f"v{op} %%xmm2, %%xmm1, %%xmm0")
    c(f"v{op} %%xmm1, (%1)")
for op in ["movlps", "movhps", "movlpd", "movhpd"]:
    c(f"v{op} (%1), %%xmm1, %%xmm0")
    c(f"v{op} %%xmm1, (%1)")
c("vmovhlps %%xmm2, %%xmm1, %%xmm0")
c("vmovlhps %%xmm2, %%xmm1, %%xmm0")
c("vmovddup %%ymm1, %%ymm0")

# Extracts and inserts.
for k in [0, 5, 13]:
    c(f"pextrb ${k}, %%xmm1, %%eax")
    c(f"vpextrb ${k}, %%xmm1, (%1)")
for k in [1, 6]:
    c(f"vpextrw ${k}, %%xmm1, %%eax")
    c(f"pextrw ${k}, %%xmm1, (%1)")
for k in [0, 3]:
    c(f"pextrd ${k}, %%xmm1, %%eax")
    c(f"vpextrd ${k}, %%xmm1, (%1)")
    c(f"extractps ${k}, %%xmm1, %%eax")
    c(f"vextractps ${k}, %%xmm1, (%1)")
for k in [0, 1]:
    c(f"pextrq ${k}, %%xmm1, %%rax")
    c(f"vpextrq ${k}, %%xmm1, (%1)")
c("pinsrd $2, %%ecx, %%xmm0")
c("pinsrd $1, (%1), %%xmm0")
c("pinsrq $1, %%rcx, %%xmm0")
c("pinsrq $0, (%1), %%xmm0")
c("vpinsrb $9, %%ecx, %%xmm1, %%xmm0")
c("vpinsrb $2, (%1), %%xmm1, %%xmm0")
c("vpinsrw $5, %%ecx, %%xmm1, %%xmm0")
c("vpinsrd $3, (%1), %%xmm1, %%xmm0")
c("vpinsrq $1, %%rcx, %%xmm1, %%xmm0")
for op in ["movmskps", "movmskpd"]:
    c(f"{op} %%xmm1, %%eax")
    c(f"v{op} %%xmm1, %%eax")
    c(f"v{op} %%ymm1, %%eax")
c("vpmovmskb %%xmm1, %%eax")
c("vpmovmskb %%ymm1, %%eax")

# Flag-setting vector instructions.
c("ptest %%xmm1, %%xmm0")
c("ptest (%1), %%xmm0")
c("ptest %%xmm0, %%xmm0")
c("vptest %%ymm1, %%ymm0")
c("vptest %%ymm0, %%ymm0")
c("vpxor %%xmm0, %%xmm0, %%xmm0\n vptest %%ymm1, %%ymm0")
for op in ["testps", "testpd"]:
    c(f"v{op} %%xmm1, %%xmm0")
    c(f"v{op} %%ymm1, %%ymm0")
    c(f"v{op} (%1), %%ymm0")
for op in ["comiss", "ucomiss", "comisd", "ucomisd"]:
    c(f"v{op} %%xmm1, %%xmm0")
    c(f"v{op} %%xmm0, %%xmm0")
    c(f"v{op} (%1), %%xmm0")

# Conversions with general registers.
c("vcvtsi2ss %%ecx, %%xmm1, %%xmm0")
c("vcvtsi2ss %%rcx, %%xmm1, %%xmm0")
c("vcvtsi2sd %%ecx, %%xmm1, %%xmm0")
c("vcvtsi2sdq (%1), %%xmm1, %%xmm0")
for op in ["vcvtss2si", "vcvttss2si", "vcvtsd2si", "vcvttsd2si"]:
    c(f"{op} %%xmm1, %%eax")
    c(f"{op} %%xmm1, %%rax")

# Blends with a mask register.
for op in ["blendvps", "blendvpd", "pblendvb"]:
    c(f"{op} %%xmm0, %%xmm2, %%xmm1")
    c(f"{op} %%xmm0, (%1), %%xmm1")
    c(f"v{op} %%xmm3, %%xmm2, %%xmm1, %%xmm0")
    c(f"v{op} %%ymm3, %%ymm2, %%ymm1, %%ymm0")
    c(f"v{op} %%ymm3, (%1), %%ymm1, %%ymm0")

# Masked loads and stores, which must not touch masked-off elements.
for op in ["vmaskmovps", "vmaskmovpd", "vpmaskmovd", "vpmaskmovq"]:
    c(f"{op} (%1), %%xmm1, %%xmm0")
    c(f"{op} (%1), %%ymm1, %%ymm0")
    c(f"{op} %%ymm2, %%ymm1, (%1)")
    c(f"{op} %%xmm2, %%xmm1, 32(%1)")
c("push %%rdi\n lea 16(%1), %%rdi\n maskmovdqu %%xmm2, %%xmm1\n pop %%rdi")
c("push %%rdi\n lea 8(%1), %%rdi\n vmaskmovdqu %%xmm2, %%xmm1\n pop %%rdi")

# Gathers; the indices are shifted down to stay inside the buffer.
for op, dst, idx, sh in [
    ("vgatherdps", "ymm", "ymm", "vpsrld $28"), ("vgatherdps", "xmm", "xmm", "vpsrld $28"),
    ("vgatherdpd", "ymm", "xmm", "vpsrld $28"), ("vgatherqps", "xmm", "ymm", "vpsrlq $60"),
    ("vgatherqps", "xmm", "xmm", "vpsrlq $60"), ("vgatherqpd", "ymm", "ymm", "vpsrlq $60"),
    ("vpgatherdd", "ymm", "ymm", "vpsrld $28"), ("vpgatherdq", "ymm", "xmm", "vpsrld $28"),
    ("vpgatherqd", "xmm", "ymm", "vpsrlq $60"), ("vpgatherqq", "xmm", "xmm", "vpsrlq $60"),
]:
    c(f"{sh}, %%{idx}1, %%{idx}1\n {op} %%{dst}2, 8(%1,%%{idx}1,4), %%{dst}0")
    c(f"{sh}, %%{idx}1, %%{idx}1\n {op} %%{dst}2, (%1,%%{idx}1,8), %%{dst}0")

# String compares.
for imm in ["0x00", "0x04", "0x08", "0x0c", "0x14", "0x18", "0x1a", "0x3a", "0x44", "0x01", "0x0d", "0x12", "0x70", "0x4c", "0x09"]:
    c(f"pcmpistri ${imm}, %%xmm1, %%xmm0")
    c(f"pcmpestri ${imm}, %%xmm1, %%xmm0")
    c(f"pcmpistrm ${imm}, (%1), %%xmm0")
    c(f"pcmpestrm ${imm}, %%xmm1, %%xmm0")
c("vpcmpistri $0x0c, %%xmm1, %%xmm0")
c("vpcmpestrm $0x40, (%1), %%xmm0")
c("vpcmpistrm $0x4a, %%xmm1, %%xmm2")
c("rex64 pcmpestri $0x08, %%xmm1, %%xmm0")

# FMA in every order and type.
for kind in ["fmadd", "fmsub", "fnmadd", "fnmsub", "fmaddsub", "fmsubadd"]:
    for order in ["132", "213", "231"]:
        types = ["ps", "pd"] if kind in ("fmaddsub", "fmsubadd") else ["ps", "pd", "ss", "sd"]
        for t in types:
            c(f"v{kind}{order}{t} %%xmm2, %%xmm1, %%xmm0")
            if t in ("ps", "pd"):
                c(f"v{kind}{order}{t} %%ymm2, %%ymm1, %%ymm0")
                c(f"v{kind}{order}{t} (%1), %%ymm1, %%ymm0")
            else:
                c(f"v{kind}{order}{t} (%1), %%xmm1, %%xmm0")

c("vzeroupper")
c("vzeroall")
# Only the control bits: the sticky exception flags depend on what ran before.
c("vstmxcsr (%1)\n andl $0xffc0, (%1)")
c("vldmxcsr 64(%1)\n vaddps %%ymm2, %%ymm1, %%ymm0\n vcvtps2dq %%ymm1, %%ymm3\n vldmxcsr 68(%1)")

# Scalar bit manipulation. Masks drop the flags the manuals leave undefined.
SZCO = 0x8C1  # SF ZF CF OF
for w, a, b, d in [("q", "rcx", "rdx", "rax"), ("l", "ecx", "edx", "eax")]:
    c(f"andn %%{a}, %%{b}, %%{d}", SZCO)
    c(f"bextr %%{b}, %%{a}, %%{d}", 0x841)
    c(f"mov $0x0a07, %%edx\n bextr %%{b}, %%{a}, %%{d}", 0x841)
    c(f"mov $0x3c1b, %%edx\n bextr %%{b}, %%{a}, %%{d}", 0x841)
    for op in ["blsi", "blsmsk", "blsr"]:
        c(f"{op} %%{a}, %%{d}", SZCO)
        c(f"{op} (%1), %%{d}", SZCO)
    c(f"xor %%{a}, %%{a}\n blsr %%{a}, %%{d}", SZCO)
    c(f"xor %%{a}, %%{a}\n blsmsk %%{a}, %%{d}", SZCO)
    c(f"bzhi %%{b}, %%{a}, %%{d}", SZCO)
    c(f"mov $13, %%edx\n bzhi %%{b}, %%{a}, %%{d}", SZCO)
    c(f"mov $70, %%edx\n bzhi %%{b}, %%{a}, %%{d}", SZCO)
    c(f"mulx %%{a}, %%{b}, %%{d}")
    c(f"mulx (%1), %%{d}, %%{a}")
    c(f"mulx %%{a}, %%{d}, %%{d}")
    c(f"pdep %%{b}, %%{a}, %%{d}")
    c(f"pext %%{b}, %%{a}, %%{d}")
    c(f"pext (%1), %%{a}, %%{d}")
    for k in [0, 7, 31]:
        c(f"rorx ${k}, %%{a}, %%{d}")
    for op in ["sarx", "shlx", "shrx"]:
        c(f"{op} %%{b}, %%{a}, %%{d}")
        c(f"mov $5, %%edx\n {op} %%{b}, (%1), %%{d}")
    for pre in ["clc", "stc"]:
        c(f"{pre}\n adcx %%{a}, %%{d}")
        c(f"{pre}\n adcx (%1), %%{d}")
    c(f"mov $0x7f, %%r11b\n add $1, %%r11b\n adox %%{a}, %%{d}")
    c(f"adox (%1), %%{d}")
    c(f"movbe (%1), %%{d}")
    c(f"movbe %%{a}, (%1)")
    c(f"popcnt %%{a}, %%{d}")
    c(f"lzcnt %%{a}, %%{d}", 0x41)
    c(f"tzcnt %%{a}, %%{d}", 0x41)
    c(f"xor %%{a}, %%{a}\n tzcnt %%{a}, %%{d}", 0x41)
c("movbe (%1), %%ax")
c("movbe %%cx, (%1)")
c("crc32b %%cl, %%eax")
c("crc32w %%cx, %%eax")
c("crc32l %%ecx, %%eax")
c("crc32q %%rcx, %%rax")
c("crc32b (%1), %%rax")
c("crc32q (%1), %%rax")
c("stc\n lahf")
c("mov $0xd5, %%ah\n sahf")
c("mov $0x00, %%ah\n sahf")

# x87. Each case first sets the Windows control word (53-bit precision, round to nearest) or a
# rounding variant, so the native run on Linux rounds like a Windows thread. Results go to
# memory; status words are masked to the condition codes, since the exception flags are not
# modelled. The transcendental instructions are not bit-exact (they use the C library) and
# are not listed.
def cw(v):
    return f"pushq ${v}\n fldcw (%%rsp)\n lea 8(%%rsp), %%rsp\n "


W = cw("0x27f")
for rc in ["0x27f", "0x67f", "0xa7f", "0xe7f"]:
    p = cw(rc)
    c(f"{p}fldl (%1)\n fistpl 16(%1)")
    c(f"{p}fldl (%1)\n fistps 16(%1)")
    c(f"{p}fldl (%1)\n fistpll 16(%1)")
    c(f"{p}fldl 8(%1)\n fistl 16(%1)\n fstpl 24(%1)")
    c(f"{p}fldl (%1)\n frndint\n fstpl 16(%1)")
    c(f"{p}fldl (%1)\n faddl 8(%1)\n fstpl 16(%1)")
    c(f"{p}fldl (%1)\n fdivl 8(%1)\n fstps 16(%1)")
    c(f"{p}flds (%1)\n fmuls 4(%1)\n fstpl 16(%1)")
    c(f"{p}fnstcw 16(%1)")
c(f"{W}fldl (%1)\n fisttpl 16(%1)")
c(f"{W}fldl (%1)\n fisttpll 16(%1)")
c(f"{W}fldl (%1)\n fisttps 16(%1)")
c(f"{W}filds (%1)\n fildl 4(%1)\n fildll 8(%1)\n fstpl 16(%1)\n fstpl 24(%1)\n fstpl 32(%1)")
c(f"{W}fldl (%1)\n fstpt 16(%1)\n fldt 16(%1)\n fstpl 32(%1)")
c(f"{W}flds (%1)\n fstpt 16(%1)")
c(f"{W}fldl (%1)\n fsts 16(%1)\n fstl 24(%1)\n fstpl 32(%1)")
for op in ["fadd", "fsub", "fsubr", "fmul", "fdiv", "fdivr"]:
    c(f"{W}fldl (%1)\n {op}l 8(%1)\n fstpl 16(%1)")
    c(f"{W}fldl (%1)\n {op}s 8(%1)\n fstpl 16(%1)")
    c(f"{W}fldl (%1)\n fldl 8(%1)\n {op} %%st(1), %%st\n fstpl 16(%1)\n fstpl 24(%1)")
    c(f"{W}fldl (%1)\n fldl 8(%1)\n {op} %%st, %%st(1)\n fstpl 16(%1)\n fstpl 24(%1)")
    c(f"{W}fldl (%1)\n fldl 8(%1)\n {op}p %%st, %%st(1)\n fstpl 16(%1)")
    c(f"{W}fldl (%1)\n fi{op[1:]}l 8(%1)\n fstpl 16(%1)")
    c(f"{W}fldl (%1)\n fi{op[1:]}s 8(%1)\n fstpl 16(%1)")
c(f"{W}fldl (%1)\n fldl 8(%1)\n fxch\n fstpl 16(%1)\n fstpl 24(%1)")
c(f"{W}fldl (%1)\n fldl 8(%1)\n fldl 16(%1)\n fxch %%st(2)\n fstpl 32(%1)\n fstpl 40(%1)\n fstpl 48(%1)")
for op in ["fchs", "fabs", "fsqrt"]:
    c(f"{W}fldl (%1)\n {op}\n fstpl 16(%1)")
c(f"{W}fldl 8(%1)\n fldl (%1)\n fscale\n fstpl 16(%1)\n fstpl 24(%1)")
# fprem1 reduces huge exponent gaps in steps (C2 set); software loops until C2 clears.
c(f"{W}fldl 8(%1)\n fldl (%1)\n 1: fprem1\n fnstsw %%ax\n test $4, %%ah\n jnz 1b\n xor %%eax, %%eax\n fstpl 16(%1)\n fstpl 24(%1)", 0)
for k in ["fld1", "fldz", "fldpi", "fldl2e", "fldln2", "fldl2t", "fldlg2"]:
    c(f"{W}{k}\n fstpl 16(%1)")
for op in ["fcom", "fucom"]:
    c(f"{W}fldl 8(%1)\n fldl (%1)\n {op} %%st(1)\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)\n fstpl 24(%1)")
    c(f"{W}fldl 8(%1)\n fldl (%1)\n {op}p %%st(1)\n fnstsw %%ax\n and $0x7f00, %%eax\n fstpl 16(%1)")
    c(f"{W}fldl 8(%1)\n fldl (%1)\n {op}pp\n fnstsw %%ax\n and $0x7f00, %%eax")
c(f"{W}fldl (%1)\n fcoml 8(%1)\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)")
c(f"{W}fldl (%1)\n ficoml 8(%1)\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)")
c(f"{W}fldl (%1)\n ftst\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)")
c(f"{W}fldl (%1)\n fxam\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)")
c(f"{W}flds (%1)\n fxam\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)")
for op in ["fcomi", "fucomi"]:
    c(f"{W}fldl 8(%1)\n fldl (%1)\n {op} %%st(1), %%st\n fstpl 16(%1)\n fstpl 24(%1)")
    c(f"{W}fldl 8(%1)\n fldl (%1)\n {op}p %%st(1), %%st\n fstpl 16(%1)")
for cc in ["b", "e", "be", "u", "nb", "ne", "nbe", "nu"]:
    c(f"{W}fldl 8(%1)\n fldl (%1)\n fucomi %%st(1), %%st\n fcmov{cc} %%st(1), %%st\n fstpl 16(%1)\n fstpl 24(%1)")
c(f"{W}fldl (%1)\n fldl 8(%1)\n fnstsw %%ax\n and $0x3800, %%eax\n fstpl 16(%1)\n fstpl 24(%1)")

# Integer division with 8- and 16-bit operands, kept away from #DE. The flags are undefined.
c("movzbl %%al, %%eax\n or $1, %%cl\n div %%cl", 0)
c("cbw\n and $0x3f, %%cl\n or $2, %%cl\n idiv %%cl", 0)
c("xor %%edx, %%edx\n or $1, %%cx\n div %%cx", 0)
c("and $0x3fff, %%cx\n or $2, %%cx\n cwd\n idiv %%cx", 0)
c("movzbl %%al, %%eax\n orb $1, (%1)\n divb (%1)", 0)
c("and $0x7fff, %%dx\n orw $0x8000, (%1)\n divw (%1)", 0)
# rcl/rcr through every width and count class; OF is only defined for a count of 1.
for w, r in [("b", "al"), ("w", "ax"), ("l", "eax"), ("q", "rax")]:
    for pre in ["clc", "stc"]:
        for k in ["1", "5", "%%cl"]:
            mask = FULL if k == "1" else 0x1
            c(f"{pre}\n rcl{w} ${k}, %%{r}".replace("$%%cl", "%%cl"), mask)
            c(f"{pre}\n rcr{w} ${k}, %%{r}".replace("$%%cl", "%%cl"), mask)
c("stc\n rcrq $1, (%1)")
c("mov $17, %%cl\n stc\n rclw %%cl, %%ax", 0x1)
c("mov $9, %%cl\n clc\n rcrb %%cl, %%al", 0x1)
# cmpxchg8b, equal and not equal.
# rbx is not loaded by the harness, so the cases set it (and restore the caller's).
B = "push %%rbx\n mov %%rcx, %%rbx\n not %%rbx\n "
c(f"{B}mov (%1), %%eax\n mov 4(%1), %%edx\n cmpxchg8b (%1)\n pop %%rbx", 0x40)
c(f"{B}cmpxchg8b (%1)\n pop %%rbx", 0x40)
c(f"{B}mov (%1), %%eax\n mov 4(%1), %%edx\n lock cmpxchg8b (%1)\n pop %%rbx", 0x40)
# State images: save, clobber and restore, so only architectural state is compared.
c("fxsave 512(%1)\n vpxor %%ymm1, %%ymm1, %%ymm1\n vpxor %%ymm2, %%ymm2, %%ymm2\n fxrstor 512(%1)")
c("vpxor %%xmm4, %%xmm4, %%xmm4\n vmovdqu %%ymm4, 512(%1)\n vmovdqu %%ymm4, 544(%1)\n"
  " mov $7, %%eax\n xor %%edx, %%edx\n xsave (%1)\n vpxor %%ymm1, %%ymm1, %%ymm1\n"
  " vpxor %%ymm2, %%ymm2, %%ymm2\n xrstor (%1)\n vmovdqu %%ymm4, (%1)\n vmovdqu %%ymm4, 32(%1)")
c("vpxor %%xmm4, %%xmm4, %%xmm4\n vmovdqu %%ymm4, 512(%1)\n vmovdqu %%ymm4, 544(%1)\n"
  " mov $2, %%eax\n xor %%edx, %%edx\n xsave (%1)\n vpxor %%ymm1, %%ymm1, %%ymm1\n"
  " mov $6, %%eax\n xrstor (%1)\n vmovdqu %%ymm4, (%1)\n vmovdqu %%ymm4, 32(%1)")

# Review fixes. rcp/rsqrt are approximations, but subnormal inputs (treated as zero) and
# subnormal rcp results (flushed to zero) are exact.
for bits in ["0x007fffff", "0x807fffff", "0x00000001"]:
    c(f"mov ${bits}, %%r11d\n movd %%r11d, %%xmm0\n rcpss %%xmm0, %%xmm1\n rsqrtss %%xmm0, %%xmm2\n vrcpps %%xmm0, %%xmm3")
for bits in ["0x7f7fffff", "0xff7fffff"]:
    c(f"mov ${bits}, %%r11d\n movd %%r11d, %%xmm0\n rcpss %%xmm0, %%xmm1\n vrcpps %%xmm0, %%xmm3")
# fprem1 leaves the low quotient bits in C0, C3 and C1 (exponents close enough for one step).
for a, b in [("5", "2"), ("7", "2"), ("-11", "4"), ("100", "3")]:
    c(f"{W}pushq ${b}\n fildl (%%rsp)\n movq ${a}, (%%rsp)\n fildl (%%rsp)\n lea 8(%%rsp), %%rsp\n fprem1\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)\n fstpl 24(%1)", 0)
# fnstenv/fldenv: the 14-byte form must not write past its 14 bytes. The instruction and
# operand pointers (which the CPU fills in) and the status word are cleared before comparing.
c(f"{W}data16 fnstenv 16(%1)\n movq $0, 22(%1)\n movw $0, 18(%1)")
c(f"{W}fnstenv 16(%1)\n movq $0, 28(%1)\n movq $0, 36(%1)\n movl $0, 20(%1)")
c(f"{W}fnstenv 16(%1)\n {cw("0xe7f")}fldenv 16(%1)\n fnstcw 8(%1)\n movq $0, 28(%1)\n movq $0, 36(%1)\n movl $0, 20(%1)")
c(f"{W}data16 fnstenv 16(%1)\n {cw("0xe7f")}data16 fldenv 16(%1)\n fnstcw 8(%1)\n movq $0, 22(%1)\n movw $0, 18(%1)")
# Explicit ST(0) operands.
c(f"{W}fldl 8(%1)\n fldl (%1)\n fcom %%st(0)\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)\n fstpl 24(%1)")
c(f"{W}fldl 8(%1)\n fldl (%1)\n fucomp %%st(0)\n fnstsw %%ax\n and $0x4700, %%eax\n fstpl 16(%1)")
c(f"{W}fldl (%1)\n fldl 8(%1)\n fxch %%st(0)\n fstpl 16(%1)\n fstpl 24(%1)")
# 32- and 64-bit division, kept away from #DE.
c("xor %%edx, %%edx\n or $1, %%ecx\n div %%ecx", 0)
c("cdq\n and $0x3fffffff, %%ecx\n or $2, %%ecx\n idiv %%ecx", 0)
c("xor %%edx, %%edx\n or $1, %%rcx\n div %%rcx", 0)
c("cqo\n shr $2, %%rcx\n or $2, %%rcx\n idiv %%rcx", 0)
c("shr $1, %%rdx\n mov (%1), %%rcx\n bts $63, %%rcx\n div %%rcx", 0)
# rdssp is a NOP without CET shadow stacks.
c("rdsspq %%rax")

out = []
out.append("/* Generated case list for x64sem_simd.c: one instruction form per line. */")
for i, (body, mask) in enumerate(cases):
    name = body.replace("%%", "%").replace("\n", ";").replace('"', "")
    esc = body.replace(chr(10), "\\n")
    # SHA-NI is the one extension common CI CPUs (Skylake, Cascade Lake) lack.
    needs_sha = 1 if body.startswith("sha") else 0
    out.append(f'CASE({i}, "{name}", 0x{mask:x}, {needs_sha}, "{esc}")')
open(sys.argv[1], "w").write("\n".join(out) + "\n")
print(len(cases), "cases")
