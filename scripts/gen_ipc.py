#!/usr/bin/env python3
"""Protocol-agnostic declarative .ipc IDL compiler for OS01.

Parses a minimal .ipc schema, verifies LP64 natural alignment with zero
implicit padding and wire-size bounds, and emits split C11 headers and sources:
  - <prefix>_proto_wire_gen.h
  - <prefix>_proto_client_gen.h
  - <prefix>_proto_server_gen.h
  - <prefix>_proto_common_gen.c
  - <prefix>_proto_client_gen.c
  - <prefix>_proto_server_gen.c
"""

from __future__ import annotations

import argparse
import dataclasses
import difflib
import pathlib
import re
import sys
from typing import Dict, List, Optional, Tuple


SCALAR_TYPES: Dict[str, Tuple[str, int, int, bool]] = {
    # idl_name: (c_type, size, align, is_signed)
    "u8": ("uint8_t", 1, 1, False),
    "u16": ("uint16_t", 2, 2, False),
    "u32": ("uint32_t", 4, 4, False),
    "u64": ("uint64_t", 8, 8, False),
    "i8": ("int8_t", 1, 1, True),
    "i16": ("int16_t", 2, 2, True),
    "i32": ("int32_t", 4, 4, True),
    "i64": ("int64_t", 8, 8, True),
}


@dataclasses.dataclass
class Token:
    kind: str
    value: str
    line: int


@dataclasses.dataclass
class ProtocolSpec:
    name: str
    prefix: str
    magic: int
    v1_version: int
    v2_version: int
    v1_max_body: int
    v2_max_body: int
    error_enum: str


@dataclasses.dataclass
class EnumDecl:
    name: str
    base_type: str
    is_flags: bool
    items: List[Tuple[str, str, int]]  # (name, expr_str, value)


@dataclasses.dataclass
class FieldConstraint:
    min_val: Optional[int] = None
    max_val: Optional[int] = None
    mask_expr: Optional[str] = None
    mask_val: Optional[int] = None
    nonempty: bool = False
    empty: bool = False


@dataclasses.dataclass
class FieldDecl:
    name: str
    kind: str  # "scalar", "enum", "cstr"
    type_name: str  # u32 / enum_name / cstr
    array_len_expr: Optional[str] = None
    array_len: int = 0
    is_zero: bool = False
    constraint: FieldConstraint = dataclasses.field(default_factory=FieldConstraint)
    offset: int = 0
    size: int = 0
    align: int = 1


@dataclasses.dataclass
class TailDecl:
    elem_type: str  # scalar or struct name
    name: str
    len_field: str
    elem_size: int = 0
    elem_c_type: str = ""


@dataclasses.dataclass
class StructDecl:
    name: str
    fields: List[FieldDecl]
    size: int = 0
    align: int = 1


@dataclasses.dataclass
class MessageDecl:
    direction: str  # "req" or "evt"
    opcode: int
    name: str
    struct_name: Optional[str]
    obj_scope: str = "root"  # root, surface, any
    phase: str = "ready"  # handshake, ready, any
    transport: str = "any"  # unix, tcp, any
    min_ver: int = 1
    cap: Optional[str] = None
    fd: int = 0
    fields: List[FieldDecl] = dataclasses.field(default_factory=list)
    tail: Optional[TailDecl] = None
    payload_ref: Optional[str] = None
    where_overrides: Dict[str, FieldConstraint] = dataclasses.field(default_factory=dict)
    fixed_size: int = 0
    fixed_align: int = 1


@dataclasses.dataclass
class IpcAst:
    protocol: ProtocolSpec
    consts: List[Tuple[str, str, int]]
    enums: List[EnumDecl]
    structs: List[StructDecl]
    messages: List[MessageDecl]
    const_map: Dict[str, int] = dataclasses.field(default_factory=dict)
    enum_map: Dict[str, EnumDecl] = dataclasses.field(default_factory=dict)
    struct_map: Dict[str, StructDecl] = dataclasses.field(default_factory=dict)


class ParseError(Exception):
    pass


TOKEN_RE = re.compile(
    r"""
    (?P<WS>[ \t\r\n]+)
  | (?P<LCOMMENT>//[^\n]*)
  | (?P<BCOMMENT>/\*.*?\*/)
  | (?P<RANGE>\.\.)
  | (?P<SHL><<)
  | (?P<STR>"[^"\n]*")
  | (?P<HEX>0[xX][0-9a-fA-F]+)
  | (?P<DEC>[0-9]+)
  | (?P<IDENT>[A-Za-z_][A-Za-z0-9_]*)
  | (?P<SYM>[{}\[\]();,:=\|*+-])
    """,
    re.VERBOSE | re.DOTALL,
)


def tokenize(text: str) -> List[Token]:
    tokens: List[Token] = []
    pos = 0
    line = 1
    n = len(text)
    while pos < n:
        m = TOKEN_RE.match(text, pos)
        if not m:
            snippet = text[pos : pos + 20].replace("\n", "\\n")
            raise ParseError(f"line {line}: unexpected token near '{snippet}'")
        kind = m.lastgroup
        val = m.group(0)
        if kind not in ("WS", "LCOMMENT", "BCOMMENT"):
            tokens.append(Token(kind, val, line))
        line += val.count("\n")
        pos = m.end()
    tokens.append(Token("EOF", "", line))
    return tokens


class Parser:
    def __init__(self, tokens: List[Token]):
        self.tokens = tokens
        self.idx = 0
        self.const_map: Dict[str, int] = {}

    def peek(self, offset: int = 0) -> Token:
        pos = min(self.idx + offset, len(self.tokens) - 1)
        return self.tokens[pos]

    def next(self) -> Token:
        tok = self.peek()
        self.idx += 1
        return tok

    def expect(self, kind: str, value: Optional[str] = None) -> Token:
        tok = self.next()
        if tok.kind != kind or (value is not None and tok.value != value):
            want = f"{kind}({value})" if value is not None else kind
            raise ParseError(f"line {tok.line}: expected {want}, got {tok.kind}({tok.value!r})")
        return tok

    def match(self, kind: str, value: Optional[str] = None) -> bool:
        tok = self.peek()
        if tok.kind == kind and (value is None or tok.value == value):
            self.idx += 1
            return True
        return False

    def parse_expr(self) -> Tuple[str, int]:
        """Parse integer constant expression with |, +, -, *, <<, parens."""
        return self._parse_bitor()

    def _parse_bitor(self) -> Tuple[str, int]:
        expr, val = self._parse_shift()
        while self.match("SYM", "|"):
            rexpr, rval = self._parse_shift()
            expr = f"({expr} | {rexpr})"
            val = val | rval
        return expr, val

    def _parse_shift(self) -> Tuple[str, int]:
        expr, val = self._parse_add()
        while self.match("SHL", "<<"):
            rexpr, rval = self._parse_add()
            expr = f"({expr} << {rexpr})"
            val = val << rval
        return expr, val

    def _parse_add(self) -> Tuple[str, int]:
        expr, val = self._parse_mul()
        while True:
            if self.match("SYM", "+"):
                rexpr, rval = self._parse_mul()
                expr = f"({expr} + {rexpr})"
                val = val + rval
            elif self.match("SYM", "-"):
                rexpr, rval = self._parse_mul()
                expr = f"({expr} - {rexpr})"
                val = val - rval
            else:
                break
        return expr, val

    def _parse_mul(self) -> Tuple[str, int]:
        expr, val = self._parse_atom()
        while self.match("SYM", "*"):
            rexpr, rval = self._parse_atom()
            expr = f"({expr} * {rexpr})"
            val = val * rval
        return expr, val

    def _parse_atom(self) -> Tuple[str, int]:
        tok = self.next()
        if tok.kind == "HEX":
            return f"{tok.value}u", int(tok.value, 16)
        if tok.kind == "DEC":
            return f"{tok.value}u", int(tok.value, 10)
        if tok.kind == "IDENT":
            if tok.value not in self.const_map:
                raise ParseError(f"line {tok.line}: unknown constant '{tok.value}'")
            return tok.value, self.const_map[tok.value]
        if tok.kind == "SYM" and tok.value == "(":
            expr, val = self.parse_expr()
            self.expect("SYM", ")")
            return f"({expr})", val
        if tok.kind == "SYM" and tok.value == "-":
            expr, val = self._parse_atom()
            return f"(-{expr})", -val
        raise ParseError(f"line {tok.line}: unexpected token in expression: {tok.value!r}")

    def parse(self) -> IpcAst:
        protocol: Optional[ProtocolSpec] = None
        consts: List[Tuple[str, str, int]] = []
        enums: List[EnumDecl] = []
        structs: List[StructDecl] = []
        messages: List[MessageDecl] = []

        while self.peek().kind != "EOF":
            tok = self.peek()
            if tok.kind != "IDENT":
                raise ParseError(f"line {tok.line}: expected top-level keyword, got {tok.value!r}")
            kw = tok.value
            if kw == "protocol":
                if protocol is not None:
                    raise ParseError(f"line {tok.line}: duplicate protocol block")
                protocol = self._parse_protocol()
            elif kw == "const":
                name, expr, val = self._parse_const()
                consts.append((name, expr, val))
                self.const_map[name] = val
            elif kw in ("enum", "flags"):
                decl = self._parse_enum(is_flags=(kw == "flags"))
                enums.append(decl)
                for item_name, _, item_val in decl.items:
                    self.const_map[item_name] = item_val
            elif kw == "struct":
                structs.append(self._parse_struct())
            elif kw in ("req", "evt"):
                messages.append(self._parse_message())
            else:
                raise ParseError(f"line {tok.line}: unknown top-level keyword '{kw}'")

        if protocol is None:
            raise ParseError("missing required 'protocol' block")
        ast = IpcAst(
            protocol=protocol,
            consts=consts,
            enums=enums,
            structs=structs,
            messages=messages,
            const_map=dict(self.const_map),
        )
        return ast

    def _parse_protocol(self) -> ProtocolSpec:
        self.expect("IDENT", "protocol")
        name = self.expect("IDENT").value
        self.expect("SYM", "{")
        kv: Dict[str, object] = {}
        while not self.match("SYM", "}"):
            key = self.expect("IDENT").value
            self.expect("SYM", "=")
            if self.peek().kind == "STR":
                val: object = self.next().value[1:-1]
            elif key == "error_enum":
                val = self.expect("IDENT").value
            else:
                _, val = self.parse_expr()
            self.expect("SYM", ";")
            kv[key] = val
        required = ("prefix", "magic", "v1_version", "v2_version", "v1_max_body", "v2_max_body", "error_enum")
        for r in required:
            if r not in kv:
                raise ParseError(f"protocol '{name}' missing required property '{r}'")
        return ProtocolSpec(
            name=name,
            prefix=str(kv["prefix"]),
            magic=int(kv["magic"]),
            v1_version=int(kv["v1_version"]),
            v2_version=int(kv["v2_version"]),
            v1_max_body=int(kv["v1_max_body"]),
            v2_max_body=int(kv["v2_max_body"]),
            error_enum=str(kv["error_enum"]),
        )

    def _parse_const(self) -> Tuple[str, str, int]:
        self.expect("IDENT", "const")
        name = self.expect("IDENT").value
        self.expect("SYM", "=")
        expr, val = self.parse_expr()
        self.expect("SYM", ";")
        return name, expr, val

    def _parse_enum(self, is_flags: bool) -> EnumDecl:
        self.next()
        name = self.expect("IDENT").value
        self.expect("SYM", ":")
        base_type = self.expect("IDENT").value
        if base_type not in SCALAR_TYPES:
            raise ParseError(f"enum '{name}': invalid base type '{base_type}'")
        self.expect("SYM", "{")
        items: List[Tuple[str, str, int]] = []
        while not self.match("SYM", "}"):
            item_name = self.expect("IDENT").value
            self.expect("SYM", "=")
            expr, val = self.parse_expr()
            items.append((item_name, expr, val))
            self.match("SYM", ",")
        return EnumDecl(name=name, base_type=base_type, is_flags=is_flags, items=items)

    def _parse_struct(self) -> StructDecl:
        self.expect("IDENT", "struct")
        name = self.expect("IDENT").value
        self.expect("SYM", "{")
        fields: List[FieldDecl] = []
        while not self.match("SYM", "}"):
            fields.append(self._parse_field())
        return StructDecl(name=name, fields=fields)

    def _parse_constraints(self) -> FieldConstraint:
        c = FieldConstraint()
        if not self.match("SYM", "["):
            return c
        while True:
            key = self.expect("IDENT").value
            if key == "nonempty":
                c.nonempty = True
            elif key == "empty":
                c.empty = True
            elif key == "min":
                self.expect("SYM", "=")
                _, c.min_val = self.parse_expr()
            elif key == "max":
                self.expect("SYM", "=")
                _, c.max_val = self.parse_expr()
            elif key == "range":
                self.expect("SYM", "=")
                _, lo = self.parse_expr()
                self.expect("RANGE", "..")
                _, hi = self.parse_expr()
                c.min_val = lo
                c.max_val = hi
            elif key == "mask":
                self.expect("SYM", "=")
                c.mask_expr, c.mask_val = self.parse_expr()
            else:
                raise ParseError(f"unknown field constraint '{key}'")
            if self.match("SYM", ","):
                continue
            self.expect("SYM", "]")
            break
        return c

    def _parse_field(self) -> FieldDecl:
        is_zero = self.match("IDENT", "zero")
        tok = self.next()
        if tok.kind != "IDENT":
            raise ParseError(f"line {tok.line}: expected field type, got {tok.value!r}")
        if tok.value == "enum":
            enum_name = self.expect("IDENT").value
            fname = self.expect("IDENT").value
            constraint = self._parse_constraints()
            self.expect("SYM", ";")
            return FieldDecl(name=fname, kind="enum", type_name=enum_name, is_zero=is_zero, constraint=constraint)
        if tok.value == "cstr":
            self.expect("SYM", "[")
            len_expr, len_val = self.parse_expr()
            self.expect("SYM", "]")
            fname = self.expect("IDENT").value
            constraint = self._parse_constraints()
            self.expect("SYM", ";")
            return FieldDecl(
                name=fname,
                kind="cstr",
                type_name="cstr",
                array_len_expr=len_expr,
                array_len=len_val,
                is_zero=is_zero,
                constraint=constraint,
            )
        if tok.value in SCALAR_TYPES:
            fname = self.expect("IDENT").value
            constraint = self._parse_constraints()
            self.expect("SYM", ";")
            return FieldDecl(name=fname, kind="scalar", type_name=tok.value, is_zero=is_zero, constraint=constraint)
        raise ParseError(f"line {tok.line}: unknown field type '{tok.value}'")

    def _parse_message(self) -> MessageDecl:
        direction = self.next().value
        _, opcode = self.parse_expr()
        name = self.expect("IDENT").value
        msg = MessageDecl(direction=direction, opcode=opcode, name=name, struct_name=None)

        if self.match("SYM", "["):
            while True:
                key = self.expect("IDENT").value
                self.expect("SYM", "=")
                if key == "obj":
                    msg.obj_scope = self.expect("IDENT").value
                elif key == "phase":
                    msg.phase = self.expect("IDENT").value
                elif key == "transport":
                    msg.transport = self.expect("IDENT").value
                elif key == "min_ver":
                    _, msg.min_ver = self.parse_expr()
                elif key == "cap":
                    msg.cap = self.expect("IDENT").value
                elif key == "fd":
                    _, msg.fd = self.parse_expr()
                elif key == "struct":
                    msg.struct_name = self.expect("IDENT").value
                else:
                    raise ParseError(f"message '{name}': unknown attribute '{key}'")
                if self.match("SYM", ","):
                    continue
                self.expect("SYM", "]")
                break

        if self.match("SYM", ";"):
            return msg

        if self.match("IDENT", "payload"):
            msg.payload_ref = self.expect("IDENT").value
            if self.match("IDENT", "where"):
                self.expect("SYM", "{")
                while not self.match("SYM", "}"):
                    fname = self.expect("IDENT").value
                    fc = self._parse_constraints()
                    self.expect("SYM", ";")
                    msg.where_overrides[fname] = fc
            self.expect("SYM", ";")
            return msg

        self.expect("SYM", "{")
        while not self.match("SYM", "}"):
            if self.match("IDENT", "tail"):
                if msg.tail is not None:
                    raise ParseError(f"message '{name}': only one tail field is allowed")
                elem_type = self.expect("IDENT").value
                tname = self.expect("IDENT").value
                self.expect("SYM", "[")
                len_field = self.expect("IDENT").value
                self.expect("SYM", "]")
                self.expect("SYM", ";")
                msg.tail = TailDecl(elem_type=elem_type, name=tname, len_field=len_field)
            else:
                if msg.tail is not None:
                    raise ParseError(f"message '{name}': tail field must be the last field")
                msg.fields.append(self._parse_field())
        return msg


def compute_layout(owner: str, fields: List[FieldDecl], enum_map: Dict[str, EnumDecl]) -> Tuple[int, int]:
    offset = 0
    max_align = 1
    for f in fields:
        if f.kind == "scalar":
            _, size, align, _ = SCALAR_TYPES[f.type_name]
        elif f.kind == "enum":
            if f.type_name not in enum_map:
                raise ParseError(f"{owner}.{f.name}: unknown enum '{f.type_name}'")
            _, size, align, _ = SCALAR_TYPES[enum_map[f.type_name].base_type]
        elif f.kind == "cstr":
            if f.array_len <= 0:
                raise ParseError(f"{owner}.{f.name}: cstr length must be > 0")
            size, align = f.array_len, 1
        else:
            raise ParseError(f"{owner}.{f.name}: unsupported field kind '{f.kind}'")

        if offset % align != 0:
            raise ParseError(
                f"{owner}.{f.name}: implicit padding detected at offset {offset} (requires {align}-byte alignment)"
            )
        f.offset = offset
        f.size = size
        f.align = align
        offset += size
        if align > max_align:
            max_align = align

    if offset % max_align != 0:
        raise ParseError(
            f"{owner}: implicit tail padding detected (size {offset} not a multiple of struct alignment {max_align})"
        )
    return offset, max_align


def validate_and_resolve(ast: IpcAst) -> None:
    ast.enum_map = {e.name: e for e in ast.enums}
    if ast.protocol.error_enum not in ast.enum_map:
        raise ParseError(f"protocol error_enum '{ast.protocol.error_enum}' is not declared")

    for s in ast.structs:
        if s.name in ast.struct_map:
            raise ParseError(f"duplicate struct '{s.name}'")
        s.size, s.align = compute_layout(s.name, s.fields, ast.enum_map)
        ast.struct_map[s.name] = s

    seen_opcodes: Dict[int, str] = {}
    msg_by_struct: Dict[str, MessageDecl] = {}
    p = ast.protocol.prefix

    for m in ast.messages:
        if m.opcode in seen_opcodes:
            raise ParseError(f"duplicate opcode 0x{m.opcode:04x} ({seen_opcodes[m.opcode]} vs {m.name})")
        seen_opcodes[m.opcode] = m.name

        if m.obj_scope not in ("root", "surface", "any"):
            raise ParseError(f"{m.name}: invalid obj scope '{m.obj_scope}'")
        if m.phase not in ("handshake", "ready", "any"):
            raise ParseError(f"{m.name}: invalid phase '{m.phase}'")
        if m.transport not in ("unix", "tcp", "any"):
            raise ParseError(f"{m.name}: invalid transport '{m.transport}'")
        if m.min_ver not in (ast.protocol.v1_version, ast.protocol.v2_version):
            raise ParseError(f"{m.name}: invalid min_ver {m.min_ver}")
        if m.fd not in (0, 1):
            raise ParseError(f"{m.name}: fd must be 0 or 1")
        if m.fd == 1 and m.transport != "unix":
            raise ParseError(f"{m.name}: fd=1 is only allowed with transport=unix")
        if m.cap is not None and m.cap not in ast.const_map:
            raise ParseError(f"{m.name}: unknown capability constant '{m.cap}'")

        if m.payload_ref is None and m.fields:
            if m.struct_name is None:
                m.struct_name = f"{p}_{m.direction}_{m.name}"
            m.fixed_size, m.fixed_align = compute_layout(m.struct_name, m.fields, ast.enum_map)
            msg_by_struct[m.struct_name] = m

    for m in ast.messages:
        if m.payload_ref is not None:
            if m.payload_ref not in msg_by_struct:
                raise ParseError(f"{m.name}: payload reference '{m.payload_ref}' not found")
            ref = msg_by_struct[m.payload_ref]
            if ref.tail is not None:
                raise ParseError(f"{m.name}: cannot reference payload '{m.payload_ref}' that has a tail")
            m.struct_name = ref.struct_name
            m.fixed_size = ref.fixed_size
            m.fixed_align = ref.fixed_align
            # Deep copy fields and apply where overrides
            copied: List[FieldDecl] = []
            for f in ref.fields:
                nf = dataclasses.replace(f, constraint=dataclasses.replace(f.constraint))
                if nf.name in m.where_overrides:
                    nf.constraint = m.where_overrides[nf.name]
                copied.append(nf)
            for ov_name in m.where_overrides:
                if not any(f.name == ov_name for f in copied):
                    raise ParseError(f"{m.name}: where override references unknown field '{ov_name}'")
            m.fields = copied

        max_body = ast.protocol.v2_max_body if m.min_ver >= ast.protocol.v2_version else ast.protocol.v1_max_body
        if m.fixed_size > max_body:
            raise ParseError(f"{m.name}: fixed size {m.fixed_size} exceeds max_body {max_body}")

        if m.tail is not None:
            lf = next((f for f in m.fields if f.name == m.tail.len_field), None)
            if lf is None:
                raise ParseError(f"{m.name}: tail length field '{m.tail.len_field}' not found")
            if lf.kind != "scalar" or SCALAR_TYPES[lf.type_name][3]:
                raise ParseError(f"{m.name}: tail length field '{lf.name}' must be an unsigned scalar")
            if lf.constraint.max_val is None:
                raise ParseError(f"{m.name}: tail length field '{lf.name}' must declare an upper bound [max=...] or [range=...]")
            if m.tail.elem_type in SCALAR_TYPES:
                c_type, elem_size, _, _ = SCALAR_TYPES[m.tail.elem_type]
                m.tail.elem_c_type = c_type
                m.tail.elem_size = elem_size
            elif m.tail.elem_type in ast.struct_map:
                m.tail.elem_c_type = f"{m.tail.elem_type}_t"
                m.tail.elem_size = ast.struct_map[m.tail.elem_type].size
            else:
                raise ParseError(f"{m.name}: unknown tail element type '{m.tail.elem_type}'")
            worst = m.fixed_size + lf.constraint.max_val * m.tail.elem_size
            if worst > max_body:
                raise ParseError(
                    f"{m.name}: fixed({m.fixed_size}) + max({lf.constraint.max_val}) * {m.tail.elem_size} = {worst} exceeds max_body ({max_body})"
                )


def c_field_decl(f: FieldDecl, enum_map: Dict[str, EnumDecl]) -> str:
    if f.kind == "scalar":
        return f"{SCALAR_TYPES[f.type_name][0]} {f.name};"
    if f.kind == "enum":
        base = enum_map[f.type_name].base_type
        return f"{SCALAR_TYPES[base][0]} {f.name};"
    if f.kind == "cstr":
        return f"char {f.name}[{f.array_len_expr}];"
    raise AssertionError(f.kind)


def enum_opcode_name(prefix: str, m: MessageDecl) -> str:
    return f"{prefix.upper()}_{m.direction.upper()}_{m.name.upper()}"


def emit_field_validation(var: str, f: FieldDecl, enum_map: Dict[str, EnumDecl], indent: str) -> List[str]:
    lines: List[str] = []
    if f.is_zero:
        lines.append(f"{indent}if ({var}->{f.name} != 0u) {{ return -1; }}")
        return lines
    if f.kind == "cstr":
        lines.append(f"{indent}if (memchr({var}->{f.name}, '\\0', sizeof({var}->{f.name})) == NULL) {{ return -1; }}")
        if f.constraint.nonempty:
            lines.append(f"{indent}if ({var}->{f.name}[0] == '\\0') {{ return -1; }}")
        if f.constraint.empty:
            lines.append(f"{indent}if ({var}->{f.name}[0] != '\\0') {{ return -1; }}")
        return lines
    if f.kind == "enum":
        ed = enum_map[f.type_name]
        conds = " && ".join(f"{var}->{f.name} != (uint32_t){iname}" for iname, _, _ in ed.items)
        lines.append(f"{indent}if ({conds}) {{ return -1; }}")
    c = f.constraint
    is_signed = (f.kind == "scalar" and SCALAR_TYPES[f.type_name][3])
    suffix = "" if is_signed else "u"
    if c.min_val is not None:
        if not (not is_signed and c.min_val == 0):
            lines.append(f"{indent}if ({var}->{f.name} < {c.min_val}{suffix}) {{ return -1; }}")
    if c.max_val is not None:
        lines.append(f"{indent}if ({var}->{f.name} > {c.max_val}{suffix}) {{ return -1; }}")
    if c.mask_expr is not None:
        lines.append(f"{indent}if (({var}->{f.name} & ~({c.mask_expr})) != 0u) {{ return -1; }}")
    return lines


def gen_banner(input_rel: str) -> str:
    return f"/* AUTO-GENERATED by scripts/gen_ipc.py from {input_rel} — DO NOT EDIT */\n"


def generate_wire_header(ast: IpcAst, input_rel: str) -> str:
    p = ast.protocol.prefix
    P = p.upper()
    guard = f"OS01_{P}_PROTO_WIRE_GEN_H"
    out: List[str] = [
        gen_banner(input_rel),
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "#ifdef __cplusplus",
        'extern "C" {',
        "#endif",
        "",
        "/* Protocol framing constants */",
        f"#define {P}_PROTO_MAGIC          0x{ast.protocol.magic:08X}u",
        f"#define {P}_PROTO_VERSION        {ast.protocol.v1_version}u",
        f"#define {P}_PROTO_VERSION_V2     {ast.protocol.v2_version}u",
        f"#define {P}_MAX_PAYLOAD_BYTES    {ast.protocol.v1_max_body}u",
        f"#define {P}_V2_MAX_PAYLOAD_BYTES {ast.protocol.v2_max_body}u",
        "",
    ]
    for name, expr, _ in ast.consts:
        out.append(f"#define {name} {expr}")
    if ast.consts:
        out.append("")

    for ed in ast.enums:
        if ed.is_flags:
            out.append(f"/* Flags: {ed.name} */")
            for iname, expr, _ in ed.items:
                out.append(f"#define {iname} {expr}")
            out.append("")
        else:
            out.append(f"typedef enum {ed.name} {{")
            for idx, (iname, expr, _) in enumerate(ed.items):
                comma = "," if idx + 1 < len(ed.items) else ""
                out.append(f"    {iname} = {expr}{comma}")
            out.append(f"}} {ed.name}_t;")
            out.append("")

    out.append(f"typedef enum {p}_msg_type {{")
    for idx, m in enumerate(ast.messages):
        comma = "," if idx + 1 < len(ast.messages) else ""
        out.append(f"    {enum_opcode_name(p, m)} = 0x{m.opcode:04X}u{comma}")
    out.append(f"}} {p}_msg_type_t;")
    out.append("")

    out.extend([
        f"typedef struct {p}_msg_hdr {{",
        "    uint32_t magic;",
        "    uint16_t version;",
        "    uint16_t type;",
        "    uint32_t length;",
        "    uint32_t object_id;",
        f"}} {p}_msg_hdr_t;",
        "",
    ])

    for s in ast.structs:
        out.append(f"typedef struct {s.name} {{")
        for f in s.fields:
            out.append(f"    {c_field_decl(f, ast.enum_map)}")
        out.append(f"}} {s.name}_t;")
        out.append("")

    emitted_structs = set()
    for m in ast.messages:
        if m.struct_name is None or m.struct_name in emitted_structs:
            continue
        emitted_structs.add(m.struct_name)
        out.append(f"typedef struct {m.struct_name} {{")
        for f in m.fields:
            out.append(f"    {c_field_decl(f, ast.enum_map)}")
        out.append(f"}} {m.struct_name}_t;")
        out.append("")

    for m in ast.messages:
        if m.tail is None:
            continue
        out.append(f"typedef struct {m.struct_name}_view {{")
        out.append(f"    {m.struct_name}_t hdr;")
        out.append(f"    const {m.tail.elem_c_type} *{m.tail.name};")
        out.append(f"}} {m.struct_name}_view_t;")
        out.append("")

    out.append("#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L")
    out.append(f'_Static_assert(sizeof({p}_msg_hdr_t) == 16, "{p}_msg_hdr_t ABI");')
    for s in ast.structs:
        out.append(f'_Static_assert(sizeof({s.name}_t) == {s.size}, "{s.name}_t ABI");')
        for f in s.fields:
            out.append(f'_Static_assert(offsetof({s.name}_t, {f.name}) == {f.offset}, "{s.name}_t.{f.name} ABI");')
    checked_structs = set()
    for m in ast.messages:
        if m.struct_name is not None and m.struct_name not in checked_structs:
            checked_structs.add(m.struct_name)
            out.append(f'_Static_assert(sizeof({m.struct_name}_t) == {m.fixed_size}, "{m.struct_name}_t ABI");')
            for f in m.fields:
                out.append(
                    f'_Static_assert(offsetof({m.struct_name}_t, {f.name}) == {f.offset}, "{m.struct_name}_t.{f.name} ABI");'
                )
        if m.tail is not None:
            lf = next(f for f in m.fields if f.name == m.tail.len_field)
            cap_macro = f"{P}_V2_MAX_PAYLOAD_BYTES" if m.min_ver >= ast.protocol.v2_version else f"{P}_MAX_PAYLOAD_BYTES"
            out.append(
                f"_Static_assert(sizeof({m.struct_name}_t) + (size_t){lf.constraint.max_val}u * sizeof({m.tail.elem_c_type}) <= {cap_macro},"
                f' "{m.name} max body fits within {cap_macro}");'
            )
    out.append("#endif")
    out.append("")

    out.extend([
        f"typedef enum {p}_proto_transport {{",
        f"    {P}_PROTO_TRANSPORT_UNIX = 0u,",
        f"    {P}_PROTO_TRANSPORT_TCP  = 1u",
        f"}} {p}_proto_transport_t;",
        "",
        f"typedef enum {p}_proto_direction {{",
        f"    {P}_PROTO_DIR_REQ = 0u,",
        f"    {P}_PROTO_DIR_EVT = 1u",
        f"}} {p}_proto_direction_t;",
        "",
        f"typedef enum {p}_proto_obj_scope {{",
        f"    {P}_PROTO_OBJ_ROOT    = 0u,",
        f"    {P}_PROTO_OBJ_SURFACE = 1u,",
        f"    {P}_PROTO_OBJ_ANY     = 2u",
        f"}} {p}_proto_obj_scope_t;",
        "",
        f"typedef enum {p}_proto_phase {{",
        f"    {P}_PROTO_PHASE_HANDSHAKE = 0u,",
        f"    {P}_PROTO_PHASE_READY     = 1u,",
        f"    {P}_PROTO_PHASE_ANY       = 2u",
        f"}} {p}_proto_phase_t;",
        "",
        f"#define {P}_PROTO_TMASK_UNIX (1u << 0)",
        f"#define {P}_PROTO_TMASK_TCP  (1u << 1)",
        f"#define {P}_PROTO_TMASK_ANY  ({P}_PROTO_TMASK_UNIX | {P}_PROTO_TMASK_TCP)",
        "",
        f"typedef struct {p}_proto_channel_ctx {{",
        "    uint32_t transport;",
        "    uint32_t negotiated_version;",
        "    uint32_t negotiated_caps;",
        "    uint32_t max_payload;",
        "    uint8_t  greeted;",
        f"}} {p}_proto_channel_ctx_t;",
        "",
        f"typedef struct {p}_proto_msg_meta {{",
        "    uint16_t type;",
        "    const char *name;",
        "    uint8_t direction;",
        "    uint8_t obj_scope;",
        "    uint8_t phase;",
        "    uint8_t transport_mask;",
        "    uint8_t min_version;",
        "    uint8_t expects_fd;",
        "    uint8_t has_tail;",
        "    uint32_t required_cap;",
        "    uint32_t fixed_size;",
        "    uint32_t tail_elem_size;",
        "    uint32_t tail_max_count;",
        f"}} {p}_proto_msg_meta_t;",
        "",
        f"const {p}_proto_msg_meta_t *{p}_proto_find_msg_meta(uint16_t type);",
        f"const {p}_proto_msg_meta_t *{p}_proto_msg_meta_table(size_t *out_count);",
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
        f"#endif /* {guard} */",
        "",
    ])
    return "\n".join(out)


def encode_sig(prefix: str, m: MessageDecl) -> str:
    fn = f"{prefix}_proto_encode_{m.direction}_{m.name}"
    if m.struct_name is None:
        return (
            f"int {fn}(uint8_t *dst, size_t dst_cap, uint16_t version, "
            f"uint32_t object_id, size_t *out_len)"
        )
    if m.tail is None:
        return (
            f"int {fn}(uint8_t *dst, size_t dst_cap, uint16_t version, "
            f"uint32_t object_id, const {m.struct_name}_t *msg, size_t *out_len)"
        )
    return (
        f"int {fn}(uint8_t *dst, size_t dst_cap, uint16_t version, "
        f"uint32_t object_id, const {m.struct_name}_t *msg, "
        f"const {m.tail.elem_c_type} *{m.tail.name}, size_t *out_len)"
    )


def decode_sig(prefix: str, m: MessageDecl) -> str:
    fn = f"{prefix}_proto_decode_{m.direction}_{m.name}"
    if m.struct_name is None:
        return f"int {fn}(const uint8_t *payload, uint32_t payload_len)"
    if m.tail is None:
        return f"int {fn}(const uint8_t *payload, uint32_t payload_len, {m.struct_name}_t *out)"
    return f"int {fn}(const uint8_t *payload, uint32_t payload_len, {m.struct_name}_view_t *out)"


def generate_client_header(ast: IpcAst, input_rel: str, inc_prefix: str) -> str:
    p = ast.protocol.prefix
    P = p.upper()
    guard = f"OS01_{P}_PROTO_CLIENT_GEN_H"
    out: List[str] = [
        gen_banner(input_rel),
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        f'#include "{inc_prefix}{p}_proto_wire_gen.h"',
        "",
        "#ifdef __cplusplus",
        'extern "C" {',
        "#endif",
        "",
        "/* Client -> Server request encoders */",
    ]
    for m in ast.messages:
        if m.direction == "req":
            out.append(encode_sig(p, m) + ";")
    out.append("")
    out.append("/* Server -> Client event decoders */")
    for m in ast.messages:
        if m.direction == "evt":
            out.append(decode_sig(p, m) + ";")
    out.append("")
    out.append(f"typedef struct {p}_proto_evt_ops {{")
    for m in ast.messages:
        if m.direction != "evt":
            continue
        if m.struct_name is None:
            out.append(f"    int (*on_{m.name})(void *user_ctx, const {p}_msg_hdr_t *hdr);")
        elif m.tail is None:
            out.append(f"    int (*on_{m.name})(void *user_ctx, const {p}_msg_hdr_t *hdr, const {m.struct_name}_t *ev);")
        else:
            out.append(
                f"    int (*on_{m.name})(void *user_ctx, const {p}_msg_hdr_t *hdr, const {m.struct_name}_view_t *ev);"
            )
    out.append(f"}} {p}_proto_evt_ops_t;")
    out.append("")
    out.extend([
        f"int {p}_proto_dispatch_evt(const {p}_proto_channel_ctx_t *chan,",
        f"                           const {p}_msg_hdr_t *hdr,",
        "                           const uint8_t *payload,",
        f"                           const {p}_proto_evt_ops_t *ops,",
        "                           void *user_ctx);",
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
        f"#endif /* {guard} */",
        "",
    ])
    return "\n".join(out)


def generate_server_header(ast: IpcAst, input_rel: str, inc_prefix: str) -> str:
    p = ast.protocol.prefix
    P = p.upper()
    guard = f"OS01_{P}_PROTO_SERVER_GEN_H"
    out: List[str] = [
        gen_banner(input_rel),
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        f'#include "{inc_prefix}{p}_proto_wire_gen.h"',
        "",
        "#ifdef __cplusplus",
        'extern "C" {',
        "#endif",
        "",
        "/* Client -> Server request decoders */",
    ]
    for m in ast.messages:
        if m.direction == "req":
            out.append(decode_sig(p, m) + ";")
    out.append("")
    out.append("/* Server -> Client event encoders */")
    for m in ast.messages:
        if m.direction == "evt":
            out.append(encode_sig(p, m) + ";")
    out.append("")
    out.extend([
        f"typedef struct {p}_proto_dispatch_err {{",
        f"    {ast.protocol.error_enum}_t code;",
        "    uint32_t object_id;",
        "    uint16_t req_type;",
        "    uint32_t detail;",
        "    uint8_t  fatal_drop;",
        f"}} {p}_proto_dispatch_err_t;",
        "",
        f"typedef struct {p}_proto_req_ops {{",
    ])
    for m in ast.messages:
        if m.direction != "req":
            continue
        fd_arg = ", int attached_fd" if m.fd == 1 else ""
        if m.struct_name is None:
            out.append(f"    int (*on_{m.name})(void *user_ctx, const {p}_msg_hdr_t *hdr{fd_arg});")
        elif m.tail is None:
            out.append(
                f"    int (*on_{m.name})(void *user_ctx, const {p}_msg_hdr_t *hdr, const {m.struct_name}_t *req{fd_arg});"
            )
        else:
            out.append(
                f"    int (*on_{m.name})(void *user_ctx, const {p}_msg_hdr_t *hdr, const {m.struct_name}_view_t *req{fd_arg});"
            )
    out.append(f"}} {p}_proto_req_ops_t;")
    out.append("")
    out.extend([
        f"int {p}_proto_dispatch_req(const {p}_proto_channel_ctx_t *chan,",
        f"                           const {p}_msg_hdr_t *hdr,",
        "                           const uint8_t *payload,",
        "                           int attached_fd,",
        f"                           const {p}_proto_req_ops_t *ops,",
        "                           void *user_ctx,",
        f"                           {p}_proto_dispatch_err_t *out_err);",
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
        f"#endif /* {guard} */",
        "",
    ])
    return "\n".join(out)


def generate_common_source(ast: IpcAst, input_rel: str, inc_prefix: str) -> str:
    p = ast.protocol.prefix
    P = p.upper()
    out: List[str] = [
        gen_banner(input_rel),
        f'#include "{inc_prefix}{p}_proto_wire_gen.h"',
        "",
        f"static const {p}_proto_msg_meta_t s_{p}_proto_meta[] = {{",
    ]
    for m in ast.messages:
        dir_macro = f"{P}_PROTO_DIR_REQ" if m.direction == "req" else f"{P}_PROTO_DIR_EVT"
        obj_macro = f"{P}_PROTO_OBJ_{m.obj_scope.upper()}"
        phase_macro = f"{P}_PROTO_PHASE_{m.phase.upper()}"
        tmask_macro = f"{P}_PROTO_TMASK_{m.transport.upper()}"
        cap_expr = m.cap if m.cap is not None else "0u"
        has_tail = 1 if m.tail is not None else 0
        tail_esize = m.tail.elem_size if m.tail is not None else 0
        tail_max = 0
        if m.tail is not None:
            lf = next(f for f in m.fields if f.name == m.tail.len_field)
            tail_max = lf.constraint.max_val or 0
        out.append(
            f"    {{ {enum_opcode_name(p, m)}, \"{m.name}\", {dir_macro}, {obj_macro}, "
            f"{phase_macro}, {tmask_macro}, {m.min_ver}u, {m.fd}u, {has_tail}u, "
            f"{cap_expr}, {m.fixed_size}u, {tail_esize}u, {tail_max}u }},"
        )
    out.extend([
        "};",
        "",
        f"const {p}_proto_msg_meta_t *{p}_proto_find_msg_meta(uint16_t type) {{",
        f"    size_t count = sizeof(s_{p}_proto_meta) / sizeof(s_{p}_proto_meta[0]);",
        "    for (size_t i = 0; i < count; i++) {",
        f"        if (s_{p}_proto_meta[i].type == type) {{",
        f"            return &s_{p}_proto_meta[i];",
        "        }",
        "    }",
        "    return NULL;",
        "}",
        "",
        f"const {p}_proto_msg_meta_t *{p}_proto_msg_meta_table(size_t *out_count) {{",
        "    if (out_count) {",
        f"        *out_count = sizeof(s_{p}_proto_meta) / sizeof(s_{p}_proto_meta[0]);",
        "    }",
        f"    return s_{p}_proto_meta;",
        "}",
        "",
    ])
    return "\n".join(out)


def emit_tail_struct_checks(ast: IpcAst, m: MessageDecl, indent: str) -> List[str]:
    if m.tail is None or m.tail.elem_type not in ast.struct_map:
        return []
    st = ast.struct_map[m.tail.elem_type]
    checks: List[str] = []
    for f in st.fields:
        checks.extend(emit_field_validation("elem", f, ast.enum_map, indent))
    return checks


def emit_encode_fn(ast: IpcAst, m: MessageDecl) -> List[str]:
    p = ast.protocol.prefix
    P = p.upper()
    out: List[str] = [encode_sig(p, m) + " {"]
    out.append(f"    {p}_msg_hdr_t hdr;")
    out.append("    uint32_t max_body;")
    out.append("    uint64_t payload_len = 0u;")
    out.append("    size_t total;")
    if m.tail is not None:
        out.append("    uint64_t tail_bytes = 0u;")
    out.append("    if (!dst || !out_len) { return -1; }")
    if m.struct_name is not None:
        out.append("    if (!msg) { return -1; }")
    out.extend([
        f"    if (version == {P}_PROTO_VERSION) {{",
        f"        max_body = {P}_MAX_PAYLOAD_BYTES;",
        f"    }} else if (version == {P}_PROTO_VERSION_V2) {{",
        f"        max_body = {P}_V2_MAX_PAYLOAD_BYTES;",
        "    } else {",
        "        return -1;",
        "    }",
    ])
    for f in m.fields:
        out.extend(emit_field_validation("msg", f, ast.enum_map, "    "))
    if m.struct_name is not None:
        out.append(f"    payload_len = (uint64_t)sizeof({m.struct_name}_t);")
    if m.tail is not None:
        out.append(f"    tail_bytes = (uint64_t)msg->{m.tail.len_field} * (uint64_t)sizeof({m.tail.elem_c_type});")
        out.append(f"    if (tail_bytes > 0u && !{m.tail.name}) {{ return -1; }}")
        tail_checks = emit_tail_struct_checks(ast, m, "        ")
        if tail_checks:
            out.append(f"    for (size_t i = 0; i < (size_t)msg->{m.tail.len_field}; ++i) {{")
            out.append(f"        const {m.tail.elem_c_type} *elem = &{m.tail.name}[i];")
            out.extend(tail_checks)
            out.append("    }")
        out.append("    payload_len += tail_bytes;")
    out.extend([
        "    if (payload_len > (uint64_t)max_body) { return -1; }",
        f"    total = sizeof({p}_msg_hdr_t) + (size_t)payload_len;",
        "    if (dst_cap < total) { return -1; }",
        f"    hdr.magic = {P}_PROTO_MAGIC;",
        "    hdr.version = version;",
        f"    hdr.type = {enum_opcode_name(p, m)};",
        "    hdr.length = (uint32_t)payload_len;",
        "    hdr.object_id = object_id;",
        "    memcpy(dst, &hdr, sizeof(hdr));",
    ])
    if m.struct_name is not None:
        out.append(f"    memcpy(dst + sizeof(hdr), msg, sizeof({m.struct_name}_t));")
    if m.tail is not None:
        out.append("    if (tail_bytes > 0u) {")
        out.append(f"        memcpy(dst + sizeof(hdr) + sizeof({m.struct_name}_t), {m.tail.name}, (size_t)tail_bytes);")
        out.append("    }")
    out.append("    *out_len = total;")
    out.append("    return 0;")
    out.append("}")
    out.append("")
    return out


def emit_decode_fn(ast: IpcAst, m: MessageDecl) -> List[str]:
    p = ast.protocol.prefix
    out: List[str] = [decode_sig(p, m) + " {"]
    if m.struct_name is None:
        out.append("    (void)payload;")
        out.append("    return (payload_len == 0u) ? 0 : -1;")
        out.append("}")
        out.append("")
        return out

    out.append("    if (!out || !payload) { return -1; }")
    if m.tail is None:
        out.append(f"    if (payload_len != (uint32_t)sizeof({m.struct_name}_t)) {{ return -1; }}")
        out.append(f"    memcpy(out, payload, sizeof({m.struct_name}_t));")
        for f in m.fields:
            out.extend(emit_field_validation("out", f, ast.enum_map, "    "))
        out.append("    return 0;")
        out.append("}")
        out.append("")
        return out

    out.append(f"    if (payload_len < (uint32_t)sizeof({m.struct_name}_t)) {{ return -1; }}")
    out.append(f"    memcpy(&out->hdr, payload, sizeof({m.struct_name}_t));")
    for f in m.fields:
        out.extend(emit_field_validation("(&out->hdr)", f, ast.enum_map, "    "))
    out.append(
        f"    uint64_t tail_bytes = (uint64_t)out->hdr.{m.tail.len_field} * (uint64_t)sizeof({m.tail.elem_c_type});"
    )
    out.append(
        f"    if ((uint64_t)(payload_len - (uint32_t)sizeof({m.struct_name}_t)) != tail_bytes) {{ return -1; }}"
    )
    out.append(
        f"    out->{m.tail.name} = (tail_bytes > 0u) ? (const {m.tail.elem_c_type} *)(payload + sizeof({m.struct_name}_t)) : NULL;"
    )
    tail_checks = emit_tail_struct_checks(ast, m, "        ")
    if tail_checks:
        out.append(f"    for (size_t i = 0; i < (size_t)out->hdr.{m.tail.len_field}; ++i) {{")
        out.append(f"        {m.tail.elem_c_type} elem_val;")
        out.append(f"        const {m.tail.elem_c_type} *elem = &elem_val;")
        out.append(
            f"        memcpy(&elem_val, payload + sizeof({m.struct_name}_t) + i * sizeof(elem_val), sizeof(elem_val));"
        )
        out.extend(tail_checks)
        out.append("    }")
    out.append("    return 0;")
    out.append("}")
    out.append("")
    return out


def generate_client_source(ast: IpcAst, input_rel: str, inc_prefix: str) -> str:
    p = ast.protocol.prefix
    P = p.upper()
    out: List[str] = [
        gen_banner(input_rel),
        f'#include "{inc_prefix}{p}_proto_client_gen.h"',
        "",
        "#include <string.h>",
        "",
    ]
    for m in ast.messages:
        if m.direction == "req":
            out.extend(emit_encode_fn(ast, m))
    for m in ast.messages:
        if m.direction == "evt":
            out.extend(emit_decode_fn(ast, m))

    out.extend([
        f"int {p}_proto_dispatch_evt(const {p}_proto_channel_ctx_t *chan,",
        f"                           const {p}_msg_hdr_t *hdr,",
        "                           const uint8_t *payload,",
        f"                           const {p}_proto_evt_ops_t *ops,",
        "                           void *user_ctx) {",
        f"    const {p}_proto_msg_meta_t *meta;",
        "    if (!chan || !hdr || !ops) { return -1; }",
        f"    meta = {p}_proto_find_msg_meta(hdr->type);",
        "    if (!meta) { return 0; } /* Forward-compatible ignore for unknown events */",
        f"    if (meta->direction != {P}_PROTO_DIR_EVT) {{ return -1; }}",
        f"    if (meta->phase == {P}_PROTO_PHASE_HANDSHAKE && chan->greeted) {{ return -1; }}",
        f"    if (meta->phase == {P}_PROTO_PHASE_READY && !chan->greeted) {{ return -1; }}",
        f"    if (meta->obj_scope == {P}_PROTO_OBJ_ROOT && hdr->object_id != 0u) {{ return -1; }}",
        f"    if (meta->obj_scope == {P}_PROTO_OBJ_SURFACE && hdr->object_id == 0u) {{ return -1; }}",
        "    switch (hdr->type) {",
    ])
    for m in ast.messages:
        if m.direction != "evt":
            continue
        op = enum_opcode_name(p, m)
        out.append(f"    case {op}: {{")
        if m.struct_name is None:
            out.append(f"        if ({p}_proto_decode_evt_{m.name}(payload, hdr->length) != 0) {{ return -1; }}")
            out.append(f"        return ops->on_{m.name} ? ops->on_{m.name}(user_ctx, hdr) : 0;")
        elif m.tail is None:
            out.append(f"        {m.struct_name}_t ev;")
            out.append(f"        if ({p}_proto_decode_evt_{m.name}(payload, hdr->length, &ev) != 0) {{ return -1; }}")
            out.append(f"        return ops->on_{m.name} ? ops->on_{m.name}(user_ctx, hdr, &ev) : 0;")
        else:
            out.append(f"        {m.struct_name}_view_t ev;")
            out.append(f"        if ({p}_proto_decode_evt_{m.name}(payload, hdr->length, &ev) != 0) {{ return -1; }}")
            out.append(f"        return ops->on_{m.name} ? ops->on_{m.name}(user_ctx, hdr, &ev) : 0;")
        out.append("    }")
    out.extend([
        "    default:",
        "        return 0;",
        "    }",
        "}",
        "",
    ])
    return "\n".join(out)


def generate_server_source(ast: IpcAst, input_rel: str, inc_prefix: str) -> str:
    p = ast.protocol.prefix
    P = p.upper()
    err_proto = f"{P}_ERR_PROTOCOL"
    err_inv = f"{P}_ERR_INVALID_ARG"
    out: List[str] = [
        gen_banner(input_rel),
        f'#include "{inc_prefix}{p}_proto_server_gen.h"',
        "",
        "#include <string.h>",
        "",
    ]
    for m in ast.messages:
        if m.direction == "req":
            out.extend(emit_decode_fn(ast, m))
    for m in ast.messages:
        if m.direction == "evt":
            out.extend(emit_encode_fn(ast, m))

    out.extend([
        f"static void {p}_proto_set_err({p}_proto_dispatch_err_t *out_err,",
        f"                               {ast.protocol.error_enum}_t code,",
        "                               uint32_t object_id,",
        "                               uint16_t req_type,",
        "                               uint32_t detail,",
        "                               uint8_t fatal_drop) {",
        "    if (!out_err) { return; }",
        "    out_err->code = code;",
        "    out_err->object_id = object_id;",
        "    out_err->req_type = req_type;",
        "    out_err->detail = detail;",
        "    out_err->fatal_drop = fatal_drop;",
        "}",
        "",
        f"int {p}_proto_dispatch_req(const {p}_proto_channel_ctx_t *chan,",
        f"                           const {p}_msg_hdr_t *hdr,",
        "                           const uint8_t *payload,",
        "                           int attached_fd,",
        f"                           const {p}_proto_req_ops_t *ops,",
        "                           void *user_ctx,",
        f"                           {p}_proto_dispatch_err_t *out_err) {{",
        f"    const {p}_proto_msg_meta_t *meta;",
        "    uint8_t tbit;",
        "    if (!chan || !hdr || !ops) {",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr ? hdr->object_id : 0u, hdr ? hdr->type : 0u, 0u, 0u);",
        "        return -1;",
        "    }",
        f"    meta = {p}_proto_find_msg_meta(hdr->type);",
        f"    if (!meta || meta->direction != {P}_PROTO_DIR_REQ) {{",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, (uint8_t)(!chan->greeted));",
        "        return -1;",
        "    }",
        f"    if (meta->phase == {P}_PROTO_PHASE_HANDSHAKE && chan->greeted) {{",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, 1u);",
        "        return -1;",
        "    }",
        f"    if (meta->phase == {P}_PROTO_PHASE_READY && !chan->greeted) {{",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, 1u);",
        "        return -1;",
        "    }",
        f"    tbit = (chan->transport == {P}_PROTO_TRANSPORT_TCP) ? {P}_PROTO_TMASK_TCP : {P}_PROTO_TMASK_UNIX;",
        "    if ((meta->transport_mask & tbit) == 0u) {",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, 0u);",
        "        return -1;",
        "    }",
        "    if (chan->greeted && chan->negotiated_version < (uint32_t)meta->min_version) {",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, chan->negotiated_version, 0u);",
        "        return -1;",
        "    }",
        "    if (meta->required_cap != 0u && (chan->negotiated_caps & meta->required_cap) != meta->required_cap) {",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, meta->required_cap, 0u);",
        "        return -1;",
        "    }",
        "    if ((meta->expects_fd && attached_fd < 0) || (!meta->expects_fd && attached_fd >= 0)) {",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, 0u);",
        "        return -1;",
        "    }",
        f"    if ((meta->obj_scope == {P}_PROTO_OBJ_ROOT && hdr->object_id != 0u) ||",
        f"        (meta->obj_scope == {P}_PROTO_OBJ_SURFACE && hdr->object_id == 0u)) {{",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, hdr->object_id, (uint8_t)(!chan->greeted));",
        "        return -1;",
        "    }",
        "    switch (hdr->type) {",
    ])
    for m in ast.messages:
        if m.direction != "req":
            continue
        op = enum_opcode_name(p, m)
        fatal_expr = "(uint8_t)(!chan->greeted)" if m.phase == "handshake" else "0u"
        fd_call = ", attached_fd" if m.fd == 1 else ""
        out.append(f"    case {op}: {{")
        if m.struct_name is None:
            out.append(f"        if ({p}_proto_decode_req_{m.name}(payload, hdr->length) != 0) {{")
            out.append(f"            {p}_proto_set_err(out_err, {err_inv}, hdr->object_id, hdr->type, hdr->length, {fatal_expr});")
            out.append("            return -1;")
            out.append("        }")
            out.append(f"        if (!ops->on_{m.name}) {{")
            out.append(f"            {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, 0u);")
            out.append("            return -1;")
            out.append("        }")
            out.append(f"        return ops->on_{m.name}(user_ctx, hdr{fd_call});")
        elif m.tail is None:
            out.append(f"        {m.struct_name}_t req;")
            out.append(f"        if ({p}_proto_decode_req_{m.name}(payload, hdr->length, &req) != 0) {{")
            out.append(f"            {p}_proto_set_err(out_err, {err_inv}, hdr->object_id, hdr->type, hdr->length, {fatal_expr});")
            out.append("            return -1;")
            out.append("        }")
            out.append(f"        if (!ops->on_{m.name}) {{")
            out.append(f"            {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, 0u);")
            out.append("            return -1;")
            out.append("        }")
            out.append(f"        return ops->on_{m.name}(user_ctx, hdr, &req{fd_call});")
        else:
            out.append(f"        {m.struct_name}_view_t req;")
            out.append(f"        if ({p}_proto_decode_req_{m.name}(payload, hdr->length, &req) != 0) {{")
            out.append(f"            {p}_proto_set_err(out_err, {err_inv}, hdr->object_id, hdr->type, hdr->length, {fatal_expr});")
            out.append("            return -1;")
            out.append("        }")
            out.append(f"        if (!ops->on_{m.name}) {{")
            out.append(f"            {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, 0u);")
            out.append("            return -1;")
            out.append("        }")
            out.append(f"        return ops->on_{m.name}(user_ctx, hdr, &req{fd_call});")
        out.append("    }")
    out.extend([
        "    default:",
        f"        {p}_proto_set_err(out_err, {err_proto}, hdr->object_id, hdr->type, 0u, 0u);",
        "        return -1;",
        "    }",
        "}",
        "",
    ])
    return "\n".join(out)


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="OS01 declarative .ipc IDL compiler")
    ap.add_argument("--input", required=True, type=pathlib.Path, help="Input .ipc schema file")
    ap.add_argument("--header-dir", required=True, type=pathlib.Path, help="Output directory for generated .h files")
    ap.add_argument("--client-src", required=True, type=pathlib.Path, help="Output directory for common & client .c files")
    ap.add_argument("--server-src", required=True, type=pathlib.Path, help="Output directory for server .c file")
    ap.add_argument("--include-prefix", default="", help="Optional #include prefix for generated headers (e.g. 'wm/')")
    ap.add_argument("--source-label", default=None, help="Optional relative path label used in generated banner")
    ap.add_argument("--check", action="store_true", help="Verify generated files match on-disk outputs without modifying them")
    args = ap.parse_args(argv)

    try:
        text = args.input.read_text(encoding="utf-8")
        tokens = tokenize(text)
        ast = Parser(tokens).parse()
        validate_and_resolve(ast)
    except (OSError, ParseError) as exc:
        print(f"gen_ipc: ERROR: {exc}", file=sys.stderr)
        return 1

    input_rel = args.source_label if args.source_label else args.input.name
    p = ast.protocol.prefix
    inc_prefix = args.include_prefix

    outputs: Dict[pathlib.Path, str] = {
        args.header_dir / f"{p}_proto_wire_gen.h": generate_wire_header(ast, input_rel),
        args.header_dir / f"{p}_proto_client_gen.h": generate_client_header(ast, input_rel, inc_prefix),
        args.header_dir / f"{p}_proto_server_gen.h": generate_server_header(ast, input_rel, inc_prefix),
        args.client_src / f"{p}_proto_common_gen.c": generate_common_source(ast, input_rel, inc_prefix),
        args.client_src / f"{p}_proto_client_gen.c": generate_client_source(ast, input_rel, inc_prefix),
        args.server_src / f"{p}_proto_server_gen.c": generate_server_source(ast, input_rel, inc_prefix),
    }

    if args.check:
        dirty = False
        for path, expected in outputs.items():
            if not path.exists():
                print(f"gen_ipc: MISSING {path}", file=sys.stderr)
                dirty = True
                continue
            actual = path.read_text(encoding="utf-8")
            if actual != expected:
                dirty = True
                diff = difflib.unified_diff(
                    actual.splitlines(keepends=True),
                    expected.splitlines(keepends=True),
                    fromfile=str(path),
                    tofile=f"{path} (generated)",
                    n=2,
                )
                sys.stderr.writelines(list(diff)[:80])
        if dirty:
            print("gen_ipc: generated files are out of date; re-run scripts/gen_ipc.py", file=sys.stderr)
            return 1
        return 0

    for path, content in outputs.items():
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
