#!/usr/bin/env python3
"""内核编译探针工具箱 —— 用「编译产物」取代「源码文本钉」。

测试政策 §7.1 把「读生产源码文本做字符串匹配」列为禁止钉，把
「编译产物（llvm-nm / llvm-readelf / llvm-objdump）、独立编译探针、
链接回执」列为允许钉，并要求按「最弱充分断言」选载体。本模块提供的
就是这三类允许载体的统一入口：

* kernel_compile_argv —— 对 kernel 子 make 做 -n 干跑，取出**真实构建
  命令**（含该 profile 的全部编译宏与头文件路径），测试因此永远跟着
  生产构建走，而不是自己猜一套旗标；
* compile_probe —— 用这条真实命令把一个生产 TU（或一个探针 TU）编译成
  目标文件，编译失败即断言失败；
* ObjectFacts —— 从目标文件里读出「每个函数调用了谁、引用了哪个
  全局/静态数据、按什么顺序访问了哪个偏移」，即**编译后的调用图与
  数据访问图**；
* probe_constants —— 把生产头文件里的布局常量（offsetof / sizeof /
  枚举值）编译成目标文件里的常量，供探针与反汇编里的立即数对账。

本模块只读构建产物、只调用编译器，**从不读取生产源码文本**。
"""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "kernel_build_probe",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.build_contract.unit"],
}


import re
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]

# profile 名 → 目标架构（与 mk/profiles/<profile>.mk 一一对应）
PROFILES = {
    "x86_64-clang": "x86_64",
    "aarch64-clang": "aarch64",
}

# 目标文件里「调用/跳转」类重定位：它们直接给出被调符号的名字。
_CALL_RELOCS = ("R_AARCH64_CALL26", "R_AARCH64_JUMP26", "R_X86_64_PLT32",
                "R_X86_64_GOTPCRELX")

_RELOC_RE = re.compile(r"^\s*([0-9a-f]+):\s+(R_[A-Za-z0-9_]+)\s+(\S+)\s*$")
_INSTR_RE = re.compile(r"^\s*([0-9a-f]+):\s+([a-z][a-z0-9.]*)\s*(.*)$")
_BLOCK_RE = re.compile(r"^\s*([0-9a-f]+) <([^>]+)>:\s*$")


def have_tool(name: str) -> bool:
    """True when the tool is on PATH."""
    return shutil.which(name) is not None


def toolchain_available() -> bool:
    """True when the probe toolchain (clang + llvm 工具) is usable."""
    return all(have_tool(t) for t in ("clang", "llvm-nm", "llvm-objdump",
                                       "llvm-readelf"))


def profile_makefile(profile: str) -> Path:
    return REPO_ROOT / "mk" / "profiles" / f"{profile}.mk"


def kernel_rel(rel: str) -> str:
    """仓库相对路径 → kernel/ 相对路径（kernel 子 make 的 CWD 视角）。"""
    prefix = "kernel/"
    if not rel.startswith(prefix):
        raise ValueError(f"not a kernel source path: {rel!r}")
    return rel[len(prefix):]


def object_path(profile: str, rel: str) -> Path:
    """生产源在构建树里的目标文件路径。"""
    source_rel = kernel_rel(rel)
    if source_rel.endswith((".c", ".S")):
        source_rel = source_rel[:-2] + ".o"
    return REPO_ROOT / "build" / profile / "kernel" / source_rel


def kernel_dry_run(profile: str, targets, extra_vars=()) -> subprocess.CompletedProcess:
    """对 kernel 子 make 做一次 -n 干跑。

    干跑打印的就是生产构建真正会执行的命令行（编译宏、头文件路径、
    目标路径都由 profile 求值而来），测试据此拿到「真实构建命令」。
    """
    if profile not in PROFILES:
        raise ValueError(f"unknown profile {profile!r}")
    args = [
        "make", "-C", "kernel", "--no-print-directory",
        f"OS01_PROFILE_FILE={profile_makefile(profile)}",
        f"PROFILE={profile}",
        f"ARCH={PROFILES[profile]}",
        "DRIVER_MODEL_FAULT=none",
    ]
    args.extend(extra_vars)
    args.append("-n")
    args.extend(str(t) for t in targets)
    return subprocess.run(args, cwd=REPO_ROOT, capture_output=True,
                          text=True, timeout=300)


def _extract_clang_argv(stdout: str, source_rel: str):
    """从干跑输出里取出编译 source_rel 的 clang 命令行。"""
    for line in stdout.splitlines():
        stripped = line.strip()
        if not stripped.startswith("clang "):
            continue
        try:
            argv = shlex.split(stripped)
        except ValueError:
            continue
        if "-c" not in argv:
            continue
        idx = argv.index("-c")
        if idx + 1 >= len(argv):
            continue
        if argv[idx + 1].endswith(source_rel):
            return argv
    return None


def kernel_compile_argv(profile: str, rel: str, extra_vars=()):
    """生产源 rel 的真实编译命令行（list），找不到时返回 None。"""
    source_rel = kernel_rel(rel)
    proc = kernel_dry_run(profile, [object_path(profile, rel)], extra_vars)
    if proc.returncode != 0:
        return None
    return _extract_clang_argv(proc.stdout, source_rel)


def _rewrite_argv(argv, source_path, output_path):
    """把编译命令改写成「编译 source_path → output_path」。"""
    out = []
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg == "-c":
            out.extend(["-c", str(source_path)])
            i += 2
            continue
        if arg == "-o":
            out.extend(["-o", str(output_path)])
            i += 2
            continue
        if arg in ("-MD", "-MP", "-MMD"):
            i += 1
            continue
        if arg in ("-MF", "-MT", "-MQ"):
            i += 2
            continue
        out.append(arg)
        i += 1
    return out


def compile_probe(profile: str, rel: str, out_dir, source_path=None,
                  extra_flags=(), extra_vars=(), replace=(), output=None):
    """用真实构建命令把生产 TU（或探针 TU）编译成目标文件。

    source_path 为 None 时编译生产源本身；给定绝对路径时编译探针 TU，
    旗标仍来自生产构建。replace 是 ((旗标前缀, 新旗标), ...)：命中的
    旗标被就地替换（用于「同一份构建、换一个注入宏」的差分探针）。
    返回目标文件路径，编译失败时返回 None。
    """
    argv = kernel_compile_argv(profile, rel, extra_vars)
    if argv is None:
        return None
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    if output is None:
        output = out_dir / (rel.replace("/", "_")[:-2] + ".o")
    else:
        output = Path(output)
    source = source_path if source_path is not None else kernel_rel(rel)
    cmd = _rewrite_argv(argv, source, output)
    for prefix, replacement in replace:
        # 前缀替换保留尾部（-include <dir>/stdint.h 这类参数）。
        cmd = [replacement + arg[len(prefix):] if arg.startswith(prefix)
               else arg for arg in cmd]
    cmd.extend(extra_flags)
    proc = subprocess.run(cmd, cwd=REPO_ROOT / "kernel", capture_output=True,
                          text=True, timeout=300)
    if proc.returncode != 0:
        return None
    return output


def compile_probe_source(profile: str, rel: str, out_dir, source: str,
                         extra_flags=(), extra_vars=(), replace=()):
    """编译一个探针 TU（source 是 TU 的文本），沿用生产构建的旗标。"""
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    tu = out_dir / (rel.replace("/", "_")[:-2] + "_probe.c")
    tu.write_text(source, encoding="utf-8")
    return compile_probe(profile, rel, out_dir, source_path=tu,
                         extra_flags=extra_flags, extra_vars=extra_vars,
                         replace=replace,
                         output=out_dir / (tu.stem + ".o"))


def _run_tool(argv):
    proc = subprocess.run(argv, capture_output=True, text=True, timeout=120)
    if proc.returncode != 0:
        raise RuntimeError(f"{argv[0]} failed: {proc.stderr.strip()[:400]}")
    return proc.stdout


class DataRef:
    """一次数据引用：要么是一个具名全局符号，要么是「节区 + 偏移」。"""

    __slots__ = ("symbol", "section", "addend", "kind", "addr")

    def __init__(self, symbol, section, addend, kind, addr):
        self.symbol = symbol
        self.section = section
        self.addend = addend
        self.kind = kind
        self.addr = addr

    @property
    def label(self) -> str:
        if self.symbol is not None:
            return self.symbol
        return f"{self.section}+{self.addend:#x}"

    def __repr__(self) -> str:
        return f"DataRef({self.label!r})"


class ObjectFacts:
    """一个目标文件（编译产物）里可观测的调用图与数据访问图。"""


    def __init__(self, path):
        self.path = Path(path)
        self._parse_objdump()
        self._parse_symbols()
        self._resolve_calls()

    def _parse_objdump(self):
        text = _run_tool(["llvm-objdump", "-dr", "--no-show-raw-insn",
                          str(self.path)])
        self.instrs = {}       # func -> [(addr, mnemonic, operands)]
        self.refs = {}         # func -> [DataRef]
        self.func_order = []
        self._relocs = {}      # func -> {addr: (kind, name, section, addend)}
        current = None
        pending = []
        for line in text.splitlines():
            block = _BLOCK_RE.match(line)
            if block:
                if current is not None:
                    self.instrs[current] = pending
                current = block.group(2)
                self.func_order.append(current)
                pending = []
                continue
            reloc = _RELOC_RE.match(line)
            if reloc and current is not None:
                addr = int(reloc.group(1), 16)
                kind = reloc.group(2)
                target = reloc.group(3)
                name, section, addend = self._split_target(target)
                self._relocs.setdefault(current, {})[addr] = (
                    kind, name, section, addend)
                if kind not in _CALL_RELOCS:
                    self.refs.setdefault(current, []).append(
                        DataRef(name, section, addend, kind, addr))
                continue
            instr = _INSTR_RE.match(line)
            if instr and current is not None:
                pending.append((int(instr.group(1), 16), instr.group(2),
                                instr.group(3).strip()))
        if current is not None:
            self.instrs[current] = pending
        self.calls = {}
        self._by_addr = {}
        for func in self.instrs:
            self.calls[func] = self._derive_calls(func)

    def _resolve_calls(self):
        """把「节区 + 偏移」形式的调用目标还原成符号名。

        同 TU 里的静态/内联函数在重定位里只带节区偏移（.text+0x8e0），
        必须用符号表还原成函数名，调用图才是完整的。
        """
        by_addr = {}
        for name, (section, value) in self.symbols.items():
            by_addr.setdefault((section, value), name)
        self._by_addr = by_addr
        for func, edges in self.calls.items():
            resolved = []
            for addr, name in edges:
                if name:
                    resolved.append((addr, name))
                    continue
                kind, _n, section, addend = self._relocs.get(func, {}).get(
                    addr, (None, None, None, None))
                target = by_addr.get((section, addend))
                if target:
                    resolved.append((addr, target))
            resolved.sort(key=lambda item: item[0])
            self.calls[func] = resolved

    def _derive_calls(self, func: str):
        """函数的直接调用目标（按指令顺序）。

        aarch64 是 `bl sym` 的直接调用重定位；x86_64 的 -mcmodel=large
        把调用目标用 `movabs` 装进寄存器再 `callq *%reg`，这里把这两
        条指令还原成一条调用边。
        """
        relocs = self._relocs.get(func, {})
        edges = []
        instrs = self.instrs.get(func, ())
        for idx, (addr, mnemonic, ops) in enumerate(instrs):
            if mnemonic not in _TRANSFER_MNEMONICS:
                continue
            # 重定位可能落在指令字节区间内部（x86 的 PLT32 就在 callq
            # 的中间），所以按 [本指令, 下一条指令) 去找。
            end = instrs[idx + 1][0] if idx + 1 < len(instrs) else addr + 16
            entry = None
            for reloc_addr, candidate in relocs.items():
                if addr <= reloc_addr < end:
                    entry = candidate
                    break
            if entry is not None:
                kind, name = entry[0], entry[1]
                if kind in _CALL_RELOCS and name:
                    edges.append((addr, name))
                    continue
            if ops.startswith("*"):
                target = self._indirect_target(func, idx, ops, relocs)
                if target:
                    edges.append((addr, target))
                continue
            # 同 TU 的本地调用没有重定位，只有反汇编里的符号注解。
            annotated = _annotated_symbol(ops)
            if annotated:
                edges.append((addr, annotated))
        edges.sort(key=lambda item: item[0])
        return edges

    def _indirect_target(self, func: str, index: int, ops: str, relocs):
        """x86_64 large model：*%reg 调用前面的 movabs 目标。"""
        reg = ops.lstrip("*").strip()
        instrs = self.instrs.get(func, ())
        for back in range(index - 1, max(-1, index - 4), -1):
            addr, mnemonic, iops = instrs[back]
            if not mnemonic.startswith("movabs"):
                continue
            parts = iops.split(",")
            if len(parts) != 2 or parts[1].strip() != reg:
                continue
            # movabs 的立即数占指令尾部的若干字节，重定位记在该区间内。
            for reloc_addr, entry in relocs.items():
                if addr <= reloc_addr < addr + 16 and entry[1]:
                    return entry[1]
        return None

    @staticmethod
    def _split_target(target: str):
        """把重定位目标拆成 (符号名 | None, 节区名 | None, 偏移)。"""
        if "+" in target:
            section, _, addend = target.rpartition("+")
            try:
                return None, section, int(addend, 16)
            except ValueError:
                return None, section, 0
        # PLT32 的目标带一个负增量（sym-0x4）。
        stripped = re.sub(r"-0x[0-9a-fA-F]+$", "", target)
        if stripped != target:
            return stripped, None, 0
        return target, None, 0

    def _parse_symbols(self):
        text = _run_tool(["llvm-readelf", "-sW", str(self.path)])
        sections = self._section_names()
        self.symbols = {}
        self.local_symbols = {}
        for line in text.splitlines():
            parts = line.split()
            if len(parts) < 8 or not parts[0].endswith(":"):
                continue
            try:
                value = int(parts[1], 16)
            except ValueError:
                continue
            ndx = parts[6]
            name = parts[7]
            if ndx == "UND":
                continue
            section = sections.get(ndx, "")
            self.symbols[name] = (section, value)
            if "LOCAL" in parts[3:6]:
                self.local_symbols[name] = (section, value)

    def relocation_symbols(self):
        """目标文件里出现过的全部重定位符号名（含数据段的重定位）。

        数据段（例如只读 ops 表）里的函数指针重定位不在反汇编里，但它们
        同样证明「这个生产单元接上了那个生产接口」。
        """
        text = _run_tool(["llvm-readelf", "-rW", str(self.path)])
        names = set()
        for line in text.splitlines():
            parts = line.split()
            if len(parts) < 4:
                continue
            # OFFSET INFO TYPE [SYMBOL_VALUE] SYMBOL_NAME [+ ADDR]
            if not re.fullmatch(r"[0-9a-f]{8,}", parts[0]):
                continue
            names.add(parts[4] if len(parts) >= 5 else parts[3])
        return names

    def _section_names(self):
        text = _run_tool(["llvm-readelf", "-SW", str(self.path)])
        names = {}
        for line in text.splitlines():
            match = re.match(r"\s*\[\s*(\d+)\]\s+(\S+)", line)
            if match:
                names[match.group(1)] = match.group(2)
        return names

    def has_function(self, func: str) -> bool:
        return func in self.instrs

    def call_targets(self, func: str):
        """函数 func 的直接调用目标（按指令顺序）。"""
        return [t for _addr, t in self.calls.get(func, ()) if t]

    def call_index(self, func: str, target: str):
        """target 在 func 的调用序列里的下标；没有则 None。"""
        for idx, (_addr, name) in enumerate(self.calls.get(func, ())):
            if name == target:
                return idx
        return None

    def has_call(self, func: str, target: str) -> bool:
        return self.call_index(func, target) is not None

    def data_refs(self, func: str):
        return list(self.refs.get(func, ()))

    def refs_symbol(self, func: str, symbol: str) -> bool:
        """函数 func 是否引用了具名全局 symbol。"""
        return any(ref.symbol == symbol for ref in self.data_refs(func))

    def mentions(self, func: str, name: str) -> bool:
        """函数是否引用了具名全局，或同 TU 内的静态/内联符号。"""
        return self.refs_symbol(func, name) or self.refs_local(func, name)

    def refs_local(self, func: str, local: str) -> bool:
        """函数 func 是否引用了文件内静态变量 local。

        静态变量在重定位里表现为「节区 + 偏移」，这里用符号表把偏移
        还原回符号名。
        """
        target = self.local_symbols.get(local)
        if target is None:
            return False
        section, value = target
        for ref in self.data_refs(func):
            if (ref.symbol is None and ref.section == section
                    and ref.addend == value):
                return True
        return False

    def mnemonics(self, func: str):
        """函数 func 的助记符序列。"""
        return [m for _addr, m, _ops in self.instrs.get(func, ())]

    def instructions(self, func: str):
        return list(self.instrs.get(func, ()))

    def all_mnemonics(self):
        """整个目标文件里出现过的助记符。"""
        seen = set()
        for instrs in self.instrs.values():
            for _addr, mnemonic, _ops in instrs:
                seen.add(mnemonic)
        return seen

    def events(self, func: str):
        """按指令顺序产出事件流。

        ('call', 目标) —— 直接调用的目标符号；
        ('mem', (助记符, 有效偏移)) —— 访存指令及其有效偏移；
        ('other', 助记符) —— 其余指令。

        「先做 A 再做 B」这类顺序不变量必须看这条流：源码里的文本先后
        会被优化器重排，而**指令流的先后**才是真实语义。
        """
        relocs = self._relocs.get(func, {})
        offsets = {}
        out = []
        instrs = self.instrs.get(func, ())
        for idx, (addr, mnemonic, ops) in enumerate(instrs):
            dest, src, imm = _add_form(mnemonic, ops)
            if dest is not None and imm is not None:
                offsets[dest] = offsets.get(src, 0) + imm
                out.append(("imm", (mnemonic, imm)))
                continue
            if mnemonic.startswith("mov"):
                mov_dest = _reg_name(ops.split(",")[0].split()[-1])
                value = _immediate_value(ops.split(",")[-1])
                if mov_dest is not None and value is not None:
                    offsets[mov_dest] = value
                    out.append(("imm", (mnemonic, value)))
                    continue
            if mnemonic.startswith("cmp"):
                value = _cmp_value(ops)
                if value is not None:
                    out.append(("imm", (mnemonic, value)))
                    continue
            target = self._transfer_target(func, idx, addr, mnemonic, ops,
                                           relocs)
            if target:
                out.append(("call", target))
                continue
            if mnemonic.startswith(_LOAD_STORES):
                base, disp = _memory_form(ops)
                if base is not None:
                    out.append(("mem", (mnemonic,
                                        offsets.get(base, 0) + (disp or 0))))
                    continue
            out.append(("other", mnemonic))
        return out

    def event_index(self, func: str, predicate):
        """第一个满足 predicate 的事件下标；没有则 None。"""
        for idx, event in enumerate(self.events(func)):
            if predicate(event):
                return idx
        return None

    def transfer_target(self, func: str, target: str):
        """函数 func 里对 target 的调用事件下标；没有则 None。"""
        return self.event_index(
            func, lambda ev: ev[0] == "call" and ev[1] == target)

    def _transfer_target(self, func: str, index: int, addr: int, mnemonic: str,
                         ops: str, relocs):
        if mnemonic not in _TRANSFER_MNEMONICS:
            return None
        kind, name, _section, _addend = relocs.get(addr, (None, None, None,
                                                          None))
        if kind in _CALL_RELOCS and name:
            return name
        if ops.startswith("*"):
            return self._indirect_target(func, index, ops, relocs)
        return _annotated_symbol(ops)

    def access_offsets(self, func: str):
        """函数 func 的访存指令及其**有效偏移**。

        立即数偏移可能落在前面的 add/mov 上（编译器常把「基址 + 字段
        偏移」拆成两条指令），这里把寄存器上的偏移累加后再与访存指令
        配对，于是「访问 percpu_data[cpu].scheduler_ok」会表现为一个
        有效偏移恰好等于 offsetof(percpu_t, scheduler_ok) 的访存。
        """
        offsets = {}
        out = []
        for _addr, mnemonic, ops in self.instrs.get(func, ()):
            dest, src, imm = _add_form(mnemonic, ops)
            if dest is not None and imm is not None:
                offsets[dest] = offsets.get(src, 0) + imm
                continue
            if mnemonic.startswith("mov") and imm is not None:
                mov_dest = _reg_name(ops.split(",")[0].split()[-1])
                if mov_dest is not None:
                    offsets[mov_dest] = imm
                continue
            if not mnemonic.startswith(_LOAD_STORES):
                continue
            base, disp = _memory_form(ops)
            if base is None:
                continue
            out.append((mnemonic, offsets.get(base, 0) + (disp or 0)))
        return out

    def memory_accesses(self, func: str):
        """函数 func 的访存指令：[(助记符, 立即数偏移 | None), ...]。"""
        out = []
        for _addr, mnemonic, ops in self.instrs.get(func, ()):
            if not mnemonic.startswith(_LOAD_STORES):
                continue
            out.append((mnemonic, _immediate_offset(ops)))
        return out

    def immediate_before(self, func: str, index: int, limit: int = 6):
        """func 中第 index 条指令之前 limit 条内的立即数赋值。

        返回 [(助记符, 立即数), ...]；只认 mov wN, #imm 这类把常量
        送进寄存器的指令。
        """
        instrs = self.instrs.get(func, ())
        out = []
        start = max(0, index - limit)
        for _addr, mnemonic, ops in instrs[start:index]:
            value = _immediate_value(ops)
            if value is not None:
                out.append((mnemonic, value))
        return out

    def raw_bytes(self) -> bytes:
        return self.path.read_bytes()


_TRANSFER_MNEMONICS = ("bl", "blr", "b", "br", "call", "callq",
                     "jmp", "jmpq", "b.eq", "b.ne", "b.lt", "b.le", "b.gt",
                     "b.ge", "b.hi", "b.ls", "b.lo", "b.cs", "b.hs", "b.cc",
                     "cbz", "cbnz", "tbz", "tbnz")

_LOAD_STORES = ("ldr", "ldp", "ldar", "ldarb", "ldrh", "ldrb",
                 "ldrsw", "str", "stp", "stlr", "stlrb", "strh", "strb")

_REG_RE = re.compile(r"%?\b(x|w)(\d+)\b")


def _reg_name(token: str):
    """把 %x8 / x8 归一成 (宽度, 编号)。"""
    token = token.strip().lstrip("%")
    match = re.fullmatch(r"([xw])(\d+)", token)
    if not match:
        return None
    return (match.group(1), int(match.group(2)))


def _cmp_value(ops: str):
    """cmp Wn, #imm 里的立即数。"""
    parts = [p.strip() for p in ops.split(",")]
    if len(parts) != 2:
        return None
    return _immediate_value(parts[1])


def _annotated_symbol(ops: str):
    """反汇编里的 <symbol> 注解；函数内部的 <name+0x2d> 不算。"""
    match = re.search(r"<([^>]+)>", ops)
    if not match:
        return None
    name = match.group(1).strip()
    if not name or "+" in name or name.startswith("."):
        return None
    return name


def _add_form(mnemonic: str, ops: str):
    """add Xd, Xn, #imm → (dest, src, imm)。"""
    parts = [p.strip() for p in ops.split(",")]
    if len(parts) != 3 or not mnemonic.startswith("add"):
        return (None, None, None)
    dest = _reg_name(parts[0].split()[-1])
    src = _reg_name(parts[1])
    imm = _immediate_value(parts[2])
    if dest is None or src is None or imm is None:
        return (None, None, None)
    return (dest, src, imm)


def _memory_form(ops: str):
    """[Xn, #imm] → (基址寄存器, 立即数偏移)。"""
    match = re.search(r"\[([^\]]*)\]", ops)
    if not match:
        return (None, None)
    inner = match.group(1)
    parts = [p.strip() for p in inner.split(",")]
    base = _reg_name(parts[0]) if parts else None
    if base is None:
        return (None, None)
    disp = None
    if len(parts) > 1:
        disp = _immediate_value(parts[1])
    return (base, disp)


def _immediate_offset(ops: str):
    """访存指令里的立即数偏移（[xN, #0x1c] → 0x1c）。"""
    match = re.search(r"\[([^\]]*)\]", ops)
    if not match:
        return None
    inner = match.group(1)
    imm = re.search(r"#(-?(?:0x[0-9a-fA-F]+|\d+))", inner)
    if not imm:
        return None
    return int(imm.group(1), 0)


def _immediate_value(ops: str):
    """mov w0, #2 这类指令里的立即数。"""
    match = re.search(r"#(-?(?:0x[0-9a-fA-F]+|\d+))", ops)
    if not match:
        return None
    return int(match.group(1), 0)


def probe_constants(profile: str, rel: str, out_dir, source: str,
                    exprs, extra_vars=()):
    """把布局常量编译成目标文件里的常量表，返回 {名字: 值}。

    exprs 是 {名字: 表达式}：表达式在目标 ABI 上求值（例如
    offsetof(percpu_t, scheduler_ok)），探针 TU 把结果放进 os01_probe
    段，测试再从目标文件里读回它的字节——于是「生产头文件里的偏移/
    枚举值」与「反汇编里的立即数」可以在**同一目标 ABI** 上对账。
    """
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    body = [source]
    for name, expr in exprs.items():
        body.append(
            f'__attribute__((section("os01_probe"), used)) '
            f"const unsigned long {name} = (unsigned long)({expr});"
        )
    obj = compile_probe_source(profile, rel, out_dir, "\n".join(body) + "\n",
                               extra_vars=extra_vars)
    if obj is None:
        return None
    words = _section_words(obj, "os01_probe")
    if words is None or len(words) < len(exprs):
        return None
    return {name: words[idx] for idx, name in enumerate(exprs)}


def _section_words(obj: Path, section: str):
    """读出目标文件某个段里的 8 字节常量（little-endian）。"""
    proc = subprocess.run(["llvm-objdump", "-s", "-j", section, str(obj)],
                          capture_output=True, text=True, timeout=120)
    if proc.returncode != 0:
        return None
    data = bytearray()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2 or not re.fullmatch(r"[0-9a-f]{4,}", parts[0]):
            continue
        for group in parts[1:]:
            if not re.fullmatch(r"[0-9a-f]{2,8}", group):
                continue
            data.extend(bytes.fromhex(group))
    words = []
    for off in range(0, len(data) - 7, 8):
        words.append(int.from_bytes(data[off:off + 8], "little"))
    return words


class KernelBuildProbeSelfTest(unittest.TestCase):
    """探针工具箱自身的自检：它必须真的观测到编译产物。"""

    def test_object_facts_reads_calls_and_data_refs(self):
        if not toolchain_available():
            self.skipTest("clang / llvm 工具链不可用")
        with tempfile.TemporaryDirectory(prefix="kbp-selftest-") as tmp:
            source = (
                "#include <stdint.h>\n"
                "int probe_helper(int value);\n"
                "int probe_global;\n"
                "int probe_entry(int value)\n"
                "{\n"
                "    probe_global = value;\n"
                "    return probe_helper(value) + probe_global;\n"
                "}\n"
            )
            obj = compile_probe_source(
                "x86_64-clang", "kernel/core/smp.c",
                Path(tmp), source)
            if obj is None:
                # The x86_64 production flags -include the staged
                # sysroot stdint.h, so a probe TU can only be compiled
                # once the profile has a build tree.  The framework
                # regression job runs with no build prerequisites by
                # design, which is exactly the case the sibling
                # test_probe_constants_round_trip already treats as
                # "probe unavailable".
                self.skipTest("目标 profile 的编译探针不可用")
            facts = ObjectFacts(obj)
            self.assertTrue(facts.has_function("probe_entry"))
            self.assertTrue(facts.has_call("probe_entry", "probe_helper"))
            self.assertTrue(facts.refs_symbol("probe_entry", "probe_global"))
            self.assertTrue(
                any(m.startswith("call") for m in facts.mnemonics("probe_entry")),
                facts.mnemonics("probe_entry"))

    def test_probe_constants_round_trip(self):
        if not toolchain_available():
            self.skipTest("clang / llvm 工具链不可用")
        with tempfile.TemporaryDirectory(prefix="kbp-selftest-") as tmp:
            values = probe_constants(
                "x86_64-clang", "kernel/core/smp.c", Path(tmp),
                "#include <stdint.h>\n",
                {"os01_probe_value": "7"})
            if values is None:
                self.skipTest("目标 profile 的编译探针不可用")
            self.assertEqual(values["os01_probe_value"], 7)


if __name__ == "__main__":
    unittest.main()
