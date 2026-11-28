#!/usr/bin/env python3
"""Generates crates/rosettost-codegen/src/idn/tables.c, the data behind the IdnToAscii and
IdnToUnicode lowerings (idn_glue.rs).

Usage:
    curl -O https://www.unicode.org/Public/idna/15.0.0/IdnaMappingTable.txt
    python3 -I gen_idna_tables.py IdnaMappingTable.txt > ../src/idn/tables.c

The UTS #46 mapping comes from IdnaMappingTable.txt. The normalization data (canonical
combining classes, canonical decompositions, primary composites) and the general categories come
from Python's unicodedata module, whose Unicode version must match the mapping table's: the script
refuses to run otherwise. Python 3.12 ships Unicode 15.0.0.

Tables emitted (flat uint32_t arrays, in decimal):
  g_idn_map      pairs {first code point, info}: sorted runs covering U+0000..U+10FFFF. info
                 holds the run type in bits 0-3 (T_* below, mirrored as RT_IDN_T_* in
                 idn_glue.rs), a "disallowed under STD3 rules" bit in bit 4 and a payload in bits
                 8-31: a signed delta (T_DELTA, T_ALT), or a pool index in bits 14-31 and a
                 mapping length in bits 8-13 (T_POOL, T_DEVIATION).
  g_idn_pool     code points of the pooled mappings.
  g_idn_ccc      pairs {first, last << 8 | ccc}: canonical combining classes other than 0.
  g_idn_decomp   triples {code point, first, second | composes << 31}: one-level canonical
                 decompositions sorted by code point (second is 0 for singletons); composes is
                 set for primary composites. Hangul syllables are algorithmic and left out.
  g_idn_bidi     pairs {first, last << 8 | class}: the Bidi_Class values the bidi rule needs,
                 numbered as in BIDI_CLASSES (L, the default, is left out; 11 is any other).

To keep the data small, only code points that can still be in a string after the UTS #46 mapping
get normalization and bidi data: code points the mapping replaces or rejects never reach NFC.
"""

import sys
import unicodedata

T_VALID, T_MARK, T_IGNORED, T_DISALLOWED, T_UNASSIGNED, T_STD3_VALID = 0, 1, 2, 3, 4, 5
T_DEVIATION, T_DELTA, T_ALT, T_POOL = 6, 7, 8, 9
MAX_CP = 0x110000


def parse_table(path):
    version = None
    status = [None] * MAX_CP
    mapping = [None] * MAX_CP
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("# Version:"):
                version = line.split(":", 1)[1].strip()
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [x.strip() for x in line.split(";")]
            rng = fields[0].split("..")
            lo = int(rng[0], 16)
            hi = int(rng[-1], 16)
            st = fields[1]
            # Windows implements IDNA2008, so the characters UTS #46 keeps only for IDNA2003
            # compatibility (NV8: symbols such as emoji, XV8) are refused (inferred).
            if st == "valid" and len(fields) > 3 and fields[3] in ("NV8", "XV8"):
                st = "disallowed"
            m = None
            if st in ("mapped", "deviation", "disallowed_STD3_mapped"):
                m = tuple(int(x, 16) for x in fields[2].split()) if len(fields) > 2 else ()
            for cp in range(lo, hi + 1):
                status[cp] = st
                mapping[cp] = m
    if any(s is None for s in status):
        sys.exit("the mapping table does not cover every code point")
    return version, status, mapping


def classify(status, mapping):
    """Per code point: (type, std3 bit, mapping tuple or None)."""
    out = [None] * MAX_CP
    for cp in range(MAX_CP):
        st = status[cp]
        if st == "valid":
            cat = unicodedata.category(chr(cp))
            out[cp] = (T_MARK if cat.startswith("M") else T_VALID, 0, None)
        elif st == "ignored":
            out[cp] = (T_IGNORED, 0, None)
        elif st == "disallowed":
            unassigned = unicodedata.category(chr(cp)) == "Cn" and not is_noncharacter(cp)
            out[cp] = (T_UNASSIGNED if unassigned else T_DISALLOWED, 0, None)
        elif st == "disallowed_STD3_valid":
            out[cp] = (T_STD3_VALID, 0, None)
        elif st == "deviation":
            out[cp] = (T_DEVIATION, 0, mapping[cp])
        elif st in ("mapped", "disallowed_STD3_mapped"):
            out[cp] = ("map", 1 if st == "disallowed_STD3_mapped" else 0, mapping[cp])
        else:
            sys.exit(f"unknown status {st} at U+{cp:04X}")
    return out


def is_noncharacter(cp):
    return (0xFDD0 <= cp <= 0xFDEF) or (cp & 0xFFFE) == 0xFFFE


def build_map(cls):
    """Runs of g_idn_map, and the pool."""
    runs = []  # (start, info)
    pool = []
    cp = 0
    while cp < MAX_CP:
        t, std3, m = cls[cp]
        if t in (T_VALID, T_MARK, T_IGNORED, T_DISALLOWED, T_UNASSIGNED, T_STD3_VALID):
            end = cp + 1
            while end < MAX_CP and cls[end][0] == t:
                end += 1
            runs.append((cp, t))
            cp = end
            continue
        if t == T_DEVIATION:
            runs.append((cp, T_DEVIATION | pool_ref(pool, m)))
            cp += 1
            continue
        # A mapped code point.
        if len(m) == 1:
            delta = m[0] - cp
            # Consecutive code points mapped with the same delta.
            end = cp + 1
            while end < MAX_CP and same_delta(cls[end], std3, end, delta):
                end += 1
            # Alternating case pairs: cp, cp+2, ... mapped with the delta, cp+1, cp+3, ... valid.
            alt_end = cp
            while (
                alt_end + 1 < MAX_CP
                and same_delta(cls[alt_end], std3, alt_end, delta)
                and cls[alt_end + 1][0] == T_VALID
            ):
                alt_end += 2
            if end - cp == 1 and alt_end - cp >= 4:
                runs.append((cp, T_ALT | std3 << 4 | enc_delta(delta)))
                cp = alt_end
            elif end - cp >= 3 or not single_follows(cls, cp + 1, std3):
                runs.append((cp, T_DELTA | std3 << 4 | enc_delta(delta)))
                cp = end
            else:
                # Irregular single mappings (CJK compatibility ideographs) cost less in the pool.
                start, idx = cp, len(pool)
                while single_follows(cls, cp, std3) and (cp == start or not starts_run(cls, cp)):
                    pool.append(cls[cp][2][0])
                    cp += 1
                runs.append((start, T_POOL | std3 << 4 | (idx << 14 | 1 << 8)))
            continue
        # Multi-character (or empty) mappings of the same length, laid out one after another.
        n = len(m)
        start = cp
        idx = len(pool)
        while cp < MAX_CP and cls[cp][0] == "map" and cls[cp][1] == std3 and len(cls[cp][2]) == n and n != 1:
            pool.extend(cls[cp][2])
            cp += 1
        if idx >= 1 << 17 or n >= 1 << 6:
            sys.exit("pool reference out of range")
        runs.append((start, T_POOL | std3 << 4 | (idx << 14 | n << 8)))
    return runs, pool


def single_follows(cls, cp, std3):
    return cp < MAX_CP and cls[cp][0] == "map" and cls[cp][1] == std3 and len(cls[cp][2]) == 1


def starts_run(cls, cp):
    """Whether a delta run of three or more, or an alternating run, starts at cp."""
    delta = cls[cp][2][0] - cp
    std3 = cls[cp][1]
    if all(cp + k < MAX_CP and same_delta(cls[cp + k], std3, cp + k, delta) for k in (1, 2)):
        return True
    return all(
        cp + k + 1 < MAX_CP
        and same_delta(cls[cp + k], std3, cp + k, delta)
        and cls[cp + k + 1][0] == T_VALID
        for k in (0, 2)
    )


def pool_ref(pool, m):
    idx = len(pool)
    pool.extend(m)
    return idx << 14 | len(m) << 8


def same_delta(c, std3, cp, delta):
    return c[0] == "map" and c[1] == std3 and len(c[2]) == 1 and c[2][0] - cp == delta


def enc_delta(delta):
    if not -(1 << 23) <= delta < (1 << 23):
        sys.exit("delta out of range")
    return (delta & 0xFFFFFF) << 8


def reachable(cls):
    """Code points that can be in a string after the mapping, closed under decomposition."""
    s = set()
    for cp in range(MAX_CP):
        t, _, m = cls[cp]
        if t in (T_VALID, T_MARK, T_STD3_VALID, T_UNASSIGNED):
            s.add(cp)
        elif m:
            s.update(m)
    todo = list(s)
    while todo:
        cp = todo.pop()
        for d in canon_decomp(cp):
            if d not in s:
                s.add(d)
                todo.append(d)
    return s


def canon_decomp(cp):
    d = unicodedata.decomposition(chr(cp))
    if not d or d.startswith("<"):
        return ()
    return tuple(int(x, 16) for x in d.split())


def build_ccc_runs(reach):
    runs = []
    prev = None
    for cp in sorted(reach):
        ccc = unicodedata.combining(chr(cp))
        if prev is not None and prev[2] == ccc:
            prev[1] = cp
            continue
        prev = [cp, cp, ccc]
        runs.append(prev)
    return [r for r in runs if r[2]]


BIDI_CLASSES = {"L": 0, "R": 1, "AL": 2, "AN": 3, "EN": 4, "ES": 5, "CS": 6, "ET": 7, "ON": 8, "BN": 9, "NSM": 10}


def build_bidi_runs(reach, cls):
    """{first, last, class} runs of the Bidi_Class values the bidi rule (RFC 5893) tells apart,
    other than L. Every class it does not name is 11. Unassigned code points count as L."""
    runs = []
    prev = None
    for cp in sorted(reach):
        if cls[cp][0] == T_UNASSIGNED:
            continue
        bc = BIDI_CLASSES.get(unicodedata.bidirectional(chr(cp)), 11)
        if prev is not None and prev[2] == bc:
            prev[1] = cp
            continue
        prev = [cp, cp, bc]
        runs.append(prev)
    return [r for r in runs if r[2]]


def is_hangul(cp):
    return 0xAC00 <= cp <= 0xD7A3


def build_decomp(reach):
    """{code point, first, second | composes << 31}: the decompositions NFC can need. A pair
    is kept when the composite can appear or when both of its parts can (so that it composes)."""
    out = []
    for cp in range(MAX_CP):
        if is_hangul(cp):
            continue
        d = canon_decomp(cp)
        if not d:
            continue
        pair = len(d) == 2
        if cp not in reach and not (pair and d[0] in reach and d[1] in reach):
            continue
        # A primary composite: a pair that NFC recomposes (composition exclusions do not).
        composes = pair and unicodedata.normalize("NFC", chr(cp)) == chr(cp)
        out.append((cp, d[0], (d[1] if pair else 0) | composes << 31))
    return out


def emit_flat(name, rows, per_line):
    """A flat uint32_t array: `rows` are tuples of numbers, written in decimal."""
    items = [",".join(str(x) for x in r) + "," for r in rows]
    print(f"static const uint32_t {name}[] = {{")
    for i in range(0, len(items), per_line):
        print("".join(items[i : i + per_line]))
    print("};")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    version, status, mapping = parse_table(sys.argv[1])
    if version != unicodedata.unidata_version:
        sys.exit(f"IdnaMappingTable.txt is {version}, unicodedata is {unicodedata.unidata_version}")
    cls = classify(status, mapping)
    runs, pool = build_map(cls)
    reach = reachable(cls)
    ccc = [(a, b << 8 | c) for a, b, c in build_ccc_runs(reach)]
    decomp = build_decomp(reach)
    bidi = [(a, b << 8 | c) for a, b, c in build_bidi_runs(reach, cls)]

    print("/* Generated by crates/rosettost-codegen/tools/gen_idna_tables.py from the Unicode")
    print(f"   IdnaMappingTable.txt {version} and Python's unicodedata {version}. Do not edit. */")
    print(f"#define RT_IDN_MAP_N {len(runs)}u")
    emit_flat("g_idn_map", runs, 12)
    emit_flat("g_idn_pool", [(c,) for c in pool] or [(0,)], 24)
    print(f"#define RT_IDN_CCC_N {len(ccc)}u")
    emit_flat("g_idn_ccc", ccc, 12)
    print(f"#define RT_IDN_DECOMP_N {len(decomp)}u")
    emit_flat("g_idn_decomp", decomp, 8)
    print(f"#define RT_IDN_BIDI_N {len(bidi)}u")
    emit_flat("g_idn_bidi", bidi, 12)


if __name__ == "__main__":
    main()
