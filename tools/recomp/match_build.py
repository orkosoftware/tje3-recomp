"""Find where each function and global of the US program sits in another build of the game.

Usage (emu-venv): python -I match_build.py <us default.xbe> <other.xbe> <out_dir>

Every US function (analysis/function_map.tsv) becomes a byte pattern with its address
fields left open (absolute addresses and call/jump distances move between builds), and is
looked for in the other program near where the functions before it were found. Matched
pairs of open fields then give the other build's address for each global and call target.

Writes into out_dir:
  function_map.tsv   the other build's functions, in the layout of analysis/function_map.tsv
  address_map.tsv    us address -> other address, for functions and globals
  unmatched.tsv      US functions with no counterpart found
"""
import bisect
import collections
import os
import re
import struct
import sys

import capstone

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
from xbe_image import XbeImage  # noqa: E402

LO, HI = 0x10000, 0x400000          # anything in here is taken for an address


def pattern(md, code, addr):
    """(regex bytes, [(offset, kind)]) for a function's bytes; kind 'abs' or 'rel'."""
    fields, pos = [], 0
    for ins in md.disasm(code, addr):
        o, b = ins.address - addr, ins.bytes
        if ins.imm_size == 4:
            v = struct.unpack_from("<I", b, ins.imm_offset)[0]
            if b[0] in (0xE8, 0xE9) or (b[0] == 0x0F and 0x80 <= b[1] <= 0x8F):
                fields.append((o + ins.imm_offset, "rel"))
            elif LO <= v < HI:
                fields.append((o + ins.imm_offset, "abs"))
        if ins.disp_size == 4:
            v = struct.unpack_from("<I", b, ins.disp_offset)[0]
            if LO <= v < HI:
                fields.append((o + ins.disp_offset, "abs"))
        pos = o + ins.size
    # Bytes the decoder stopped before (jump tables after the code): dwords that look like addresses.
    o = (pos + 3) & ~3 if pos < len(code) else len(code)
    while o + 4 <= len(code):
        if LO <= struct.unpack_from("<I", code, o)[0] < HI:
            fields.append((o, "abs"))
        o += 4
    fields = sorted(set(fields))
    out, at, clean = [], 0, []
    for o, kind in fields:
        if o < at or o + 4 > len(code):
            continue
        out.append(re.escape(code[at:o]))
        out.append(b"(....)")
        clean.append((o, kind))
        at = o + 4
    out.append(re.escape(code[at:]))
    fixed = len(code) - 4 * len(clean)
    return re.compile(b"".join(out), re.DOTALL), clean, fixed


class BuildMap:
    """Where the US program's functions and globals are in another build."""

    def __init__(self, us_path, other_path):
        us, other = XbeImage(us_path), XbeImage(other_path)
        self.us, self.other = us, other
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        md.detail = True
        rows = [l.split("\t") for l in open(os.path.join(ROOT, "analysis", "function_map.tsv"), encoding="utf-8").read().splitlines()[1:]]
        funcs = sorted((int(r[0], 16), int(r[1]), r) for r in rows)
        # The lifter finds more functions than the map lists (callees, table entries): those too, each
        # running to the next function, less the padding between them.
        lifted_h = os.path.join(ROOT, "build", "recomp_all", "lifted.h")
        if os.path.exists(lifted_h):
            known = {a for a, _, _ in funcs}
            every = sorted(known | {int(x, 16) for x in re.findall(r"void f_([0-9a-f]{8})", open(lifted_h).read())})
            ends = {va + vs for _, va, vs, _, _ in us.sections}
            for i, a in enumerate(every):
                if a in known:
                    continue
                sec = next((x for x in us.sections if x[1] <= a < x[1] + x[2]), None)
                if not sec:
                    continue
                end = min(every[i + 1] if i + 1 < len(every) else sec[1] + sec[2], sec[1] + sec[2], a + 0x4000)
                code = us.read(a, end - a).rstrip(b"\xcc\x90\x00")
                if code:
                    funcs.append((a, len(code), [f"{a:08x}", str(len(code)), sec[0], "GAME", "lifted", f"sub_{a:08x}"]))
            funcs.sort()
        self.funcs = funcs
        osec = {s[0]: s for s in other.sections}
        self.matched, self.unmatched = {}, []      # us addr -> (other addr, size)
        votes = collections.defaultdict(collections.Counter)      # us address -> other address -> times seen
        calls = collections.defaultdict(collections.Counter)      # the same, from call and jump targets only
        for name, va, vsize, raw, rsize in us.sections:
            if name not in osec:
                continue
            _, ova, ovsize, oraw, orsize = osec[name]
            blob = other.data[oraw:oraw + orsize]
            delta = 0                              # other offset - us offset within the section, so far
            for addr, size, row in funcs:
                if not (va <= addr < va + vsize) or size <= 0:
                    continue
                code = us.read(addr, size)
                rx, fields, fixed = pattern(md, code, addr)
                want = addr - va + delta
                m = rx.match(blob, want) if 0 <= want <= len(blob) - size else None
                if not m and fixed >= 12:
                    best = None
                    for lo, hi in ((max(0, want - 0x800), want + 0x8000), (0, len(blob))):
                        hits = [h for h in rx.finditer(blob, lo, min(hi, len(blob)))]
                        if hits:
                            best = min(hits, key=lambda h: abs(h.start() - want))
                            if len(hits) > 1 and hi - lo > 0x9000:
                                best = None        # several candidates far from home: not safe
                            break
                    m = best
                    if m:
                        delta = m.start() - (addr - va)
                if not m:
                    self.unmatched.append((addr, size, row))
                    continue
                oaddr = ova + m.start()
                self.matched[addr] = (oaddr, size)
                for (o, kind), g in zip(fields, m.groups()):
                    u = struct.unpack_from("<I", code, o)[0]
                    v = struct.unpack("<I", g)[0]
                    if kind == "rel":
                        u, v = (addr + o + 4 + u) & 0xFFFFFFFF, (oaddr + o + 4 + v) & 0xFFFFFFFF
                        calls[u][v] += 1
                    votes[u][v] += 1
        self.votes = votes
        # Short look-alike functions can match in the wrong place: where callers point elsewhere, callers win.
        for u in list(self.matched):
            if u in calls:
                v = calls[u].most_common(1)[0][0]
                if v != self.matched[u][0]:
                    self.matched[u] = (v, self.matched[u][1])
        claimed = collections.defaultdict(list)
        for u, (v, _) in self.matched.items():
            claimed[v].append(u)
        for v, us_list in claimed.items():
            if len(us_list) > 1:                   # one place, several claimants: keep the one callers back
                keep = [u for u in us_list if calls[u].get(v)] or us_list[:1]
                for u in us_list:
                    if u != keep[0]:
                        size = self.matched.pop(u)[1]
                        self.unmatched.append((u, size, next(r for a, s_, r in funcs if a == u)))
        self.unmatched.sort()
        self.calls = calls
        self.amap, self.conflicts = {}, 0
        for u, c in votes.items():
            (v, n), = (calls[u] if u in calls else c).most_common(1)
            if len(c) > 1:
                self.conflicts += 1
            self.amap[u] = v
        self.disagree = sum(1 for u, (v, _) in self.matched.items() if u in self.amap and self.amap[u] != v)
        # A number that merely looks like a code address "maps" to itself; real code there has moved with its neighbours.
        code = [(va, va + vs) for n, va, vs, _, _ in us.sections if n == ".text"]
        starts = sorted(self.matched)
        for u in list(self.amap):
            if self.amap[u] == u and u not in calls and any(lo <= u < hi for lo, hi in code):
                i = bisect.bisect_right(starts, u) - 1
                if i >= 0 and self.matched[starts[i]][0] != starts[i]:
                    del self.amap[u]
        for u, (v, _) in self.matched.items():
            self.amap[u] = v
        taken = {v for v, _ in self.matched.values()}
        for a, s_, r in self.unmatched:            # an unmatched function can't sit where a matched one is
            if self.amap.get(a) in taken:
                del self.amap[a]
        self._starts = sorted(self.matched)
        self._known = sorted(self.amap)
        # Library sections of the same size moved as a block.
        self.blocks = [(va, vsize, osec[name][1] - va) for name, va, vsize, raw, rsize in us.sections
                       if name in osec and name not in (".text", ".rdata", ".data") and osec[name][2] == vsize]

    def tokens(self, img, addr, size):
        """A function as [(address, shape, [address-like operand values])], shape being the instruction with addresses left out."""
        out = []
        for ins in self._md.disasm(img.read(addr, size), addr):
            b, vals = ins.bytes, []
            text = ins.op_str
            if ins.imm_size == 4 and (b[0] in (0xE8, 0xE9) or (b[0] == 0x0F and 0x80 <= b[1] <= 0x8F)):
                vals.append(int(text, 16))
                text = "T"
            else:
                for m in re.finditer(r"0x([0-9a-f]{5,8})", text):
                    if LO <= int(m.group(1), 16) < HI:
                        vals.append(int(m.group(1), 16))
                text = re.sub(r"0x[0-9a-f]{5,8}", lambda m: "A" if LO <= int(m.group(0), 16) < HI else m.group(0), text)
            out.append((ins.address, ins.mnemonic + " " + text, vals))
        return out

    def fuzzy(self, other_starts, floor=0.55):
        """Second pass: pair the US functions that changed with the other build's functions that nothing
        claimed, between the same neighbours, by how alike their instructions are. Fills self.changed:
        us start -> (other start, likeness), and the instruction-by-instruction address pairs."""
        import difflib
        self._md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self._md.detail = True
        text = self.other.section(".text")
        ostarts = sorted(a for a in other_starts if text[1] <= a < text[1] + text[2])
        taken = {v for v, _ in self.matched.values()}
        us_starts = sorted(self.matched)
        self.changed, self.ins_map, self.ret_map, pairs = {}, {}, {}, []
        lined_up = [a for a in ostarts if a % 16 == 0]

        def osize(a):                              # to the next function; a lined-up one runs to the next lined-up start
            lst = lined_up if a % 16 == 0 else ostarts
            i = bisect.bisect_right(lst, a)
            return (lst[i] if i < len(lst) else text[1] + text[2]) - a
        ocache = {}
        for addr, size, row in self.unmatched:
            i = bisect.bisect_left(us_starts, addr)
            lo = self.matched[us_starts[i - 1]][0] if i > 0 else text[1]
            hi = self.matched[us_starts[i]][0] if i < len(us_starts) else text[1] + text[2]
            if not (text[1] <= lo < hi):
                continue
            cands = [a for a in ostarts[bisect.bisect_right(ostarts, lo):bisect.bisect_left(ostarts, hi)] if a not in taken]
            if addr % 16 == 0:
                cands = [a for a in cands if a % 16 == 0]      # the compiler lines functions up; a start that isn't is a stray
            if addr in self.amap and self.amap[addr] not in taken:
                cands = [self.amap[addr]]                # its callers already say where it is
            ut = self.tokens(self.us, addr, size)
            if not ut or not cands:
                continue
            best = None
            for cnd in cands:
                if cnd not in ocache:
                    ocache[cnd] = self.tokens(self.other, cnd, min(osize(cnd), 0x8000))
                ot = ocache[cnd]
                sm = difflib.SequenceMatcher(None, [t[1] for t in ut], [t[1] for t in ot], autojunk=False)
                r = sm.ratio()
                if best is None or r > best[0]:
                    best = (r, cnd, sm, ot)
            if best[0] < floor or (len(ut) < 6 and best[0] < 0.99):
                continue
            r, cnd, sm, ot = best
            taken.add(cnd)
            self.changed[addr] = (cnd, r)
            for blk in sm.get_matching_blocks():
                for k in range(blk.size):
                    u, o = ut[blk.a + k], ot[blk.b + k]
                    self.ins_map[u[0]] = o[0]
                    if u[1].endswith(" T") or len(u[2]) != len(o[2]):
                        continue
                    for x, y in zip(u[2], o[2]):
                        self.amap.setdefault(x, y)
            self.amap[addr] = cnd
            pairs.append((ut, ot))
        # Return addresses: where both versions make the same calls in the same order, the instruction
        # after each call corresponds, however much changed in between.
        for ut, ot in pairs:
            uc = [(t[0] + 5, self.resolve(t[2][0])[0]) for t in ut if t[1] == "call T"]
            oc = [(t[0] + 5, t[2][0]) for t in ot if t[1] == "call T"]
            sm = difflib.SequenceMatcher(None, [c[1] for c in uc], [c[1] for c in oc], autojunk=False)
            for blk in sm.get_matching_blocks():
                for k in range(blk.size):
                    if uc[blk.a + k][1] is not None:
                        self.ret_map[uc[blk.a + k][0]] = oc[blk.b + k][0]
        self._known = sorted(self.amap)
        return self.changed

    def resolve(self, addr):
        """(other address, how) for a US address; how is 'seen', 'inside', 'block', 'between' or None."""
        if addr in getattr(self, "ret_map", {}):
            return self.ret_map[addr], "after the same call"
        if addr in self.amap:
            return self.amap[addr], "seen"
        i = bisect.bisect_right(self._starts, addr) - 1
        if i >= 0:
            start = self._starts[i]
            oaddr, size = self.matched[start]
            if addr < start + size:
                return oaddr + addr - start, "inside"     # same bytes, so the same offset
        if addr in getattr(self, "ins_map", {}):
            return self.ins_map[addr], "changed"          # the same instruction in a function that changed
        for va, vsize, delta in self.blocks:
            if va <= addr < va + vsize:
                return addr + delta, "block"
        # A global between two known ones that moved by the same amount.
        i = bisect.bisect_left(self._known, addr)
        if 0 < i < len(self._known):
            lo, hi = self._known[i - 1], self._known[i]
            if self.amap[lo] - lo == self.amap[hi] - hi and hi - lo <= 0x4000:
                return addr + self.amap[lo] - lo, "between"
        return None, None


def main():
    bm = BuildMap(sys.argv[1], sys.argv[2])
    out_dir = sys.argv[3]
    os.makedirs(out_dir, exist_ok=True)
    amap, votes, funcs, unmatched = bm.amap, bm.votes, bm.funcs, bm.unmatched
    found_late = [(a, s, r) for a, s, r in unmatched if a in amap]
    with open(os.path.join(out_dir, "function_map.tsv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("address\tsize\tsection\tlabel\tevidence\tname\n")
        for addr, size, row in funcs:
            if addr in amap:
                f.write("\t".join([f"{amap[addr]:08x}"] + row[1:]) + "\n")
    with open(os.path.join(out_dir, "address_map.tsv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("us\tother\tseen\n")
        for u in sorted(amap):
            f.write(f"{u:08x}\t{amap[u]:08x}\t{sum(votes[u].values())}\n")
    with open(os.path.join(out_dir, "unmatched.tsv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("us\tsize\tlabel\tname\tother_start_known\n")
        for a, s, r in unmatched:
            f.write(f"{a:08x}\t{s}\t{r[3]}\t{r[5] if len(r) > 5 else ''}\t{amap.get(a, 0):08x}\n")
    by = collections.Counter(r[3] for a, s, r in unmatched)
    print(f"functions: {len(funcs)}, matched byte for byte (addresses aside): {len(bm.matched)}, not matched: {len(unmatched)} "
          f"({len(found_late)} of those have a known start from callers)")
    print("not matched by kind:", dict(by))
    print(f"addresses mapped: {len(amap)}, with conflicting evidence: {bm.conflicts}, function starts disagreeing: {bm.disagree}")


if __name__ == "__main__":
    main()
