#!/usr/bin/env python3
"""Unit fixtures for the isolated x86 #BP / NMI dispatch acceptance runner.

Task 5 of the intr-dispatch phase-2 plan (spec §9.3) adds a destructive
acceptance suite for the two fatal entries the phase cannot route through
the normal boot path: the kernel ``#BP`` (``int3``) trap and a real
hardware NMI delivered over QMP ``inject-nmi``.

The runner is ``qemutests/x86_intr_fault.py``.  Its decision logic is
pure (``fault_evidence``) so the fixtures below can drive it with
synthetic serial logs, and its process/QMP boundary is injectable
(``session_factory`` / ``qmp_factory`` / ``symbol_resolver``) so the
lifecycle failure modes can be exercised without QEMU.

The judgement rules implemented here are the spec §9.3 ones:

  * the guest serial stream defines the ordering — never the host's QMP
    response timestamp;
  * a timeout is never a pass, and a normal completion is never a pass;
  * exactly one armed marker, exactly one complete fatal diagnostic,
    armed before the fatal;
  * the ``#BP`` saved RIP must equal the resume label resolved from the
    variant ELF (never a hardcoded address);
  * after the complete diagnostic a bounded observation window (>= 1 s)
    must show no new complete heartbeat, no continuation marker, no
    second fatal and no panic.

Run with::

    python3 -m unittest qemutests.test_x86_intr_fault
"""

from __future__ import annotations

import argparse
import itertools
import json
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_x86_intr_fault",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import qemutests.x86_intr_fault as xif   # noqa: E402


# ───────────────────────────────────────────────────────────────────
# Synthetic serial logs
#
# The formats mirror the CURRENT production output:
#   * kernel/arch/x86_64/intr/trap.c prints
#       do_int3(3),ERROR_CODE:%#018lx,RSP:%#018lx,RIP:%#018lx
#       do_nmi(2),ERROR_CODE:%#018lx,RSP:%#018lx,RIP:%#018lx
#     (the kernel printf renders zero as ``0x0000000000000000``,
#     as confirmed by the real guest archive).
#   * kernel/arch/x86_64/intr/fault_probe.c prints the ``[x86-intr-fault]``
#     markers.
#   * kernel/random/random.c prints the isolated-variant marker.
# ───────────────────────────────────────────────────────────────────

BP_RESUME = 0xFFFFFFFF81001234
NMI_RIP = 0xFFFFFFFF8100ABCD

BP_LOG = (
    "serial port init succeed\n"
    "EFER: NXE enabled\n"
    "frame buffer remap succeed\n"
    "[x86-intr-fault] variant=intr-x86-fault-bp\n"
    "[x86-intr-fault] stage=post-percpu\n"
    "[x86-intr-fault] bp armed\n"
    "do_int3(3),ERROR_CODE:0x0000000000000000,"
    "RSP:0xffffffffffffe000,RIP:0xffffffff81001234\n"
    "====================== Kernel Stack Backtrace ======================\n"
    "+---> address:0xffffffff81001234 \t(+) 0000 function:bp_probe_inner\n"
    "  +---> address:0xffffffff81001250 \t(+) 0016 function:bp_probe_middle\n"
    "    +---> address:0xffffffff81001280 \t(+) 0016 function:bp_probe\n"
    "====================== End Kernel Stack Backtrace ======================\n"
)

NMI_LOG = (
    "[x86-intr-fault] variant=intr-x86-fault-nmi\n"
    "[x86-intr-fault] stage=post-percpu\n"
    "[x86-intr-fault] nmi armed\n"
    "[x86-intr-fault] nmi heartbeat 0\n"
    "[x86-intr-fault] nmi heartbeat 1\n"
    "do_nmi(2),ERROR_CODE:0x0000000000000000,"
    "RSP:0xffffffffffffe000,RIP:0xffffffff8100abcd\n"
    "====================== Kernel Stack Backtrace ======================\n"
    "+---> address:0xffffffff8100abcd \t(no symbol)\n"
    "====================== End Kernel Stack Backtrace ======================\n"
)


# ───────────────────────────────────────────────────────────────────
# Fakes
# ───────────────────────────────────────────────────────────────────


class FakeSession:
    """``ProcessSession`` stand-in that delivers serial text in chunks.

    Each ``wait_for`` delivers the next staged chunk and evaluates the
    predicate against ``text[cursor:]`` exactly like the real session,
    so a diagnostic split across two reads is only accepted once the
    second half has arrived.
    """

    def __init__(self, chunks=(), *, text="", self_exited=False,
                 returncode=0, start_exc=None, exit_in_window=False):
        self._chunks = list(chunks)
        self._text = text
        self._cursor = 0
        self._returncode = returncode if self_exited else None
        self._rc = returncode
        self._stopped_by_runner = False
        self._timed_out = False
        self._start_exc = start_exc
        self._exit_in_window = exit_in_window
        self.run_dir = None
        self.calls = []
        self.argv = []

    # -- lifecycle ------------------------------------------------
    def start(self):
        self.calls.append("start")
        self.deadline = xif.time.monotonic() + self.timeout_s
        if self._start_exc is not None:
            raise self._start_exc

    def _deliver(self):
        if self._chunks:
            self._text += self._chunks.pop(0)
            return True
        return False

    def wait_for(self, predicate):
        self.calls.append("wait_for")
        while True:
            # The real session drains first and then evaluates the
            # predicate against text[cursor:]; evaluating before the
            # delivery is equivalent and lets a predicate that already
            # matches the accumulated text win without another chunk.
            if predicate(self._text[self._cursor:]):
                old = self._cursor
                self._cursor = len(self._text)
                return self._text[old:self._cursor]
            if not self._deliver():
                self._timed_out = True
                return ""

    def observe(self, seconds):
        self.calls.append(("observe", seconds))
        while self._deliver():
            pass
        if self._exit_in_window:
            self._returncode = self._rc
        old = self._cursor
        self._cursor = len(self._text)
        return self._text[old:self._cursor]

    def stop(self):
        self.calls.append("stop")
        if self._returncode is None:
            self._stopped_by_runner = True
            self._returncode = self._rc
        return self._returncode

    def close(self):
        self.calls.append("close")

    # -- observable state -----------------------------------------
    @property
    def text(self):
        return self._text

    @property
    def returncode(self):
        return self._returncode

    @property
    def stopped_by_runner(self):
        return self._stopped_by_runner

    @property
    def timed_out(self):
        return self._timed_out


class FakeQmp:
    """QMP client stand-in.

    ``error`` models a QMP command error, ``no_response`` models a
    command that never answers, and ``on_execute`` lets a fixture make
    the response arrive only after the guest already printed its
    diagnostic.
    """

    def __init__(self, path, *, error=None, no_response=False,
                 connect_error=None, on_execute=None):
        self.path = path
        self.error = error
        self.no_response = no_response
        self.connect_error = connect_error
        self.on_execute = on_execute
        self.commands = []
        self.closed = False

    def connect(self, *, deadline=None):
        if self.connect_error is not None:
            raise RuntimeError(self.connect_error)

    def execute(self, cmd, args=None, *, deadline=None):
        self.commands.append(cmd)
        if self.on_execute is not None:
            self.on_execute(cmd)
        if self.error is not None:
            raise RuntimeError(self.error)
        if self.no_response:
            raise TimeoutError("QMP response timeout")
        return {}

    def close(self):
        self.closed = True


def _session_factory(session):
    def make(**kwargs):
        session.timeout_s = kwargs["timeout_s"]
        session.run_dir = kwargs.get("run_dir")
        session.argv = list(kwargs.get("argv", []))
        return session
    return make


def _qmp_factory(qmp):
    def make(path):
        qmp.path = path
        return qmp
    return make


def _symbol_resolver(addr):
    def resolve(elf, symbol):
        return addr
    return resolve


def _args(tmp, case="bp", **kw):
    fw = tmp / "firmware.fd"
    fw.write_bytes(b"fw")
    img = tmp / "disk.img"
    img.write_bytes(b"img")
    elf = tmp / "kernel.elf"
    elf.write_bytes(b"elf")
    base = dict(
        case=case,
        qemu="qemu-system-x86_64",
        firmware=str(fw),
        image=str(img),
        elf=str(elf),
        nm="llvm-nm",
        log_dir=str(tmp / "logs"),
        qmp_socket=str(tmp / "qmp.sock"),
        timeout=5.0,
    )
    base.update(kw)
    return argparse.Namespace(**base)


# ───────────────────────────────────────────────────────────────────
# Evidence (pure) fixtures
# ───────────────────────────────────────────────────────────────────


class EvidenceTests(unittest.TestCase):
    """The pure parser contract."""

    def test_final_review_six_false_accepts(self):
        extra = ("do_page_fault(14),ERROR_CODE:0x0000000000000000,"
                 "RSP:0xffff800000200000,RIP:0xffff800000100000\n")
        for case, log, resume in (("bp", BP_LOG, BP_RESUME),
                                  ("nmi", NMI_LOG, None)):
            fatal = log.split("\n======================")[0]
            for kind, text in (("different fatal", log + extra),
                               ("unfinished", fatal),
                               ("overlong RIP", fatal + "f\n")):
                with self.subTest(case=case, kind=kind):
                    self.assertFalse(xif.fault_evidence(
                        text, case=case, resume_addr=resume))

    def test_other_malformed_fatal_prefixes_rejected(self):
        for name in ("page_fault", "general_protection", "double_fault",
                     "machine_check", "invalid_TSS", "SIMD_exception"):
            with self.subTest(name=name):
                self.assertFalse(xif.fault_evidence(
                    NMI_LOG + "do_" + name + "(", case="nmi"))

    def test_valid_bp_log_accepted(self):
        self.assertTrue(xif.fault_evidence(
            BP_LOG, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_bp_frames_may_name_any_probe_function(self):
        """The #BP frames must be the probe's functions, in any layout.

        Which function each frame names is the compiler's code layout,
        not evidence: the pinned CI toolchain lays the probe out
        differently from a local build, and the kernel's kallsyms table
        comes from a separate link of the same objects, so a frame can
        be attributed to the neighbouring probe function.  The evidence
        the runner needs is that the backtrace unwinds through the
        probe's own functions.
        """
        log = BP_LOG.replace("function:bp_probe_middle", "function:bp_probe")
        self.assertTrue(xif.fault_evidence(
            log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_bp_frame_outside_the_probe_rejected(self):
        """A frame that names a function outside the probe is refused."""
        log = BP_LOG.replace("function:bp_probe_middle",
                              "function:unrelated_kernel_function")
        self.assertFalse(xif.fault_evidence(
            log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_valid_nmi_log_accepted(self):
        self.assertTrue(xif.fault_evidence(
            NMI_LOG, case=xif.CASE_NMI))

    def test_crlf_normalised(self):
        self.assertTrue(xif.fault_evidence(
            BP_LOG.replace("\n", "\r\n"), case=xif.CASE_BP,
            resume_addr=BP_RESUME))

    def test_missing_fatal_rejected(self):
        log = BP_LOG.split("do_int3")[0]
        self.assertFalse(xif.fault_evidence(
            log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_duplicate_fatal_rejected(self):
        log = BP_LOG + BP_LOG.split("[x86-intr-fault] variant=")[1]
        self.assertFalse(xif.fault_evidence(
            log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_rejected_evidence_variants(self):
        """A tampered #BP evidence line must never be accepted.

        One subTest per tampered line of the otherwise valid #BP log:

        * ``malformed_fatal_rejected`` — a truncated field width is
          not a complete diagnostic;
        * ``returned_marker_rejected`` — a "bp returned" marker
          proves the guest survived the trap;
        * ``missing_armed_rejected`` — without the armed marker the
          arm-before-fatal order is unproven;
        * ``precondition_failure_rejected`` — a failed precondition
          is not an armed marker;
        * ``wrong_variant_marker_rejected`` — the guest must be the
          ISOLATED variant, not the normal build;
        * ``nonzero_error_code_rejected`` — a nonzero error code is
          not the expected fatal.
        """
        cases = [
            ("malformed_fatal_rejected",
             BP_LOG.replace("RIP:0xffffffff81001234",
                            "RIP:0xffffffff8100123")),
            ("returned_marker_rejected",
             BP_LOG.replace(
                 "====================== Kernel Stack Backtrace",
                 "[x86-intr-fault] bp returned\n"
                 "====================== Kernel Stack Backtrace")),
            ("missing_armed_rejected",
             BP_LOG.replace("[x86-intr-fault] bp armed\n", "")),
            ("precondition_failure_rejected",
             BP_LOG.replace("[x86-intr-fault] bp armed",
                            "[x86-intr-fault] precondition FAIL")),
            ("wrong_variant_marker_rejected",
             BP_LOG.replace("[x86-intr-fault] variant=intr-x86-fault-bp",
                            "[x86-intr-fault] variant=default")),
            ("nonzero_error_code_rejected",
             BP_LOG.replace("ERROR_CODE:0x0000000000000000",
                            "ERROR_CODE:0x0000000000000010")),
        ]
        for name, log in cases:
            with self.subTest(case=name):
                self.assertFalse(xif.fault_evidence(
                    log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_rejected_evidence_shapes(self):
        """Every evidence shape the runner must refuse must be refused.

        One subTest per refused shape:

        * ``malformed_second_fatal_rejected`` — a second, corrupt
          fatal record is still a second fatal;
        * ``late_fatal_rejected`` — the guest continued (a boot
          marker) and only then hit the fatal, so the diagnostic is too
          late to be the boundary;
        * ``heartbeat_after_diagnostic_rejected`` — a heartbeat after
          the diagnostic means the guest survived;
        * ``continuation_marker_after_diagnostic_rejected`` — a
          continuation marker after the diagnostic means the guest
          survived;
        * ``second_fatal_after_diagnostic_rejected`` — a second fatal
          after the diagnostic is still a second fatal;
        * ``panic_rejected`` — a kernel panic after the diagnostic is
          not a clean fatal;
        * ``duplicate_armed_rejected`` — exactly one armed marker;
        * ``armed_after_fatal_rejected`` — the arm must precede the
          fatal;
        * ``bp_rip_must_match_elf_resume_label`` — the saved RIP must
          equal the ELF-resolved resume label;
        * ``bp_rip_must_not_be_the_int3_address`` — the saved RIP is
          the address AFTER the int3, so the int3's own address must not
          satisfy the check;
        * ``bp_requires_a_resume_address`` — the #BP case needs a
          resume address;
        * ``bp_log_rejected_for_the_nmi_case`` — a #BP log proves
          nothing for the NMI case;
        * ``nmi_log_rejected_for_the_bp_case`` — an NMI log proves
          nothing for the #BP case;
        * ``empty_log_rejected`` — an empty log proves nothing.
        """
        cases = [
            ("malformed_second_fatal_rejected",
             BP_LOG + "do_int3(3),ERROR_CODE:garbage\n",
             xif.CASE_BP, BP_RESUME),
            ("late_fatal_rejected",
             ("[x86-intr-fault] variant=intr-x86-fault-bp\n"
              "[x86-intr-fault] stage=post-percpu\n"
              "[x86-intr-fault] bp armed\n"
              "tty: console TTY created\n"
              "do_int3(3),ERROR_CODE:0x0000000000000000,"
              "RSP:0xffffffffffffe000,RIP:0xffffffff81001234\n"),
             xif.CASE_BP, BP_RESUME),
            ("heartbeat_after_diagnostic_rejected",
             NMI_LOG + "[x86-intr-fault] nmi heartbeat 2\n",
             xif.CASE_NMI, None),
            ("continuation_marker_after_diagnostic_rejected",
             NMI_LOG + "OS01 Init v1.0\n",
             xif.CASE_NMI, None),
            ("second_fatal_after_diagnostic_rejected",
             NMI_LOG + ("do_nmi(2),ERROR_CODE:0x0000000000000000,"
                        "RSP:0xffffffffffffe000,RIP:0xffffffff8100abcd\n"),
             xif.CASE_NMI, None),
            ("panic_rejected",
             NMI_LOG + "Kernel panic - not syncing: boom\n",
             xif.CASE_NMI, None),
            ("duplicate_armed_rejected",
             BP_LOG + "[x86-intr-fault] bp armed\n",
             xif.CASE_BP, BP_RESUME),
            ("armed_after_fatal_rejected",
             ("do_int3(3),ERROR_CODE:0x0000000000000000,"
              "RSP:0xffffffffffffe000,RIP:0xffffffff81001234\n"
              "[x86-intr-fault] variant=intr-x86-fault-bp\n"
              "[x86-intr-fault] bp armed\n"),
             xif.CASE_BP, BP_RESUME),
            ("bp_rip_must_match_elf_resume_label",
             BP_LOG, xif.CASE_BP, BP_RESUME + 1),
            ("bp_rip_must_not_be_the_int3_address",
             BP_LOG, xif.CASE_BP, BP_RESUME - 1),
            ("bp_requires_a_resume_address",
             BP_LOG, xif.CASE_BP, None),
            ("bp_log_rejected_for_the_nmi_case",
             BP_LOG, xif.CASE_NMI, None),
            ("nmi_log_rejected_for_the_bp_case",
             NMI_LOG, xif.CASE_BP, BP_RESUME),
            ("empty_log_rejected",
             "", xif.CASE_NMI, None),
        ]
        for name, log, case, resume in cases:
            with self.subTest(case=name):
                self.assertFalse(xif.fault_evidence(
                    log, case=case, resume_addr=resume))

    def test_missing_or_late_stage_rejected(self):
        marker = "[x86-intr-fault] stage=post-percpu\n"
        for log in (NMI_LOG.replace(marker, ""),
                    NMI_LOG.replace(marker, "") + marker,
                    NMI_LOG + marker):
            with self.subTest(log=log):
                self.assertFalse(xif.fault_evidence(log, case=xif.CASE_NMI))

    def test_partial_heartbeat_before_the_diagnostic_accepted(self):
        # The NMI may land in the middle of a heartbeat write; the
        # diagnostic itself must still be complete.
        log = NMI_LOG.replace(
            "[x86-intr-fault] nmi heartbeat 1\n",
            "[x86-intr-fault] nmi heartbe")
        self.assertTrue(xif.fault_evidence(log, case=xif.CASE_NMI))


class ApNmiOrderingTests(unittest.TestCase):
    """NMI ignores IF: enabling its LVT route requires usable IDT and IST.

    The AP start path itself - the GDT/IDT/TSS loads before the NMI
    route is unmasked, and the online publication before the IPI-ready
    flag - is judged from the PRODUCTION IMAGE by
    qemutests/intr_dispatch_audit.py: the compiled order, never the
    source order.

    What stays here is the AP trampoline, which is ASSEMBLY.  Its
    instruction order is decided by the source, not by the optimiser, so
    assembling the production file and reading the emitted instructions
    proves the order without reading a line of production source text.
    """

    def _assembled_trampoline(self) -> str:
        with tempfile.TemporaryDirectory() as tmp:
            obj = Path(tmp) / "trampoline.o"
            compiled = subprocess.run(
                ["clang", "-c", "-I", str(ROOT / "kernel/include"),
                 "-o", str(obj),
                 str(ROOT / "kernel/arch/x86_64/trampoline.S")],
                capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            disasm = subprocess.run(
                ["llvm-objdump", "-d", "--no-show-raw-insn", str(obj)],
                capture_output=True, text=True)
            self.assertEqual(disasm.returncode, 0, disasm.stderr)
            return disasm.stdout

    def test_trampoline_establishes_gs_base_before_the_entry_call(self):
        world = self._assembled_trampoline()
        # Only the 64-bit half of the trampoline matters: the per-CPU GS
        # base is written through IA32_GS_BASE before the entry call, and
        # the unified arguments are loaded before that call.
        body = world[world.index("<trampoline_long>:"):]
        gs_msr = body.index("$0xc0000101")
        wrmsr = body.index("wrmsr", gs_msr)
        cpu_id = body.index("), %edi", wrmsr)
        entry_call = body.index("callq", cpu_id)
        hlt = body.index("hlt", entry_call)
        self.assertLess(gs_msr, wrmsr)
        self.assertLess(wrmsr, cpu_id)
        self.assertLess(cpu_id, entry_call)
        self.assertLess(entry_call, hlt)


class QmpTransportTests(unittest.TestCase):
    def test_failed_connection_closes_every_attempt(self):
        sockets = []
        def create_socket(*args):
            sock = mock.Mock()
            sock.connect.side_effect = OSError("not listening")
            sockets.append(sock)
            return sock
        from qemutests.harness import qmp as qmp_mod
        with mock.patch.object(qmp_mod.socket, "socket", side_effect=create_socket), \
             mock.patch.object(qmp_mod.time, "sleep"), \
             mock.patch.object(qmp_mod.time, "monotonic", side_effect=(tick / 10 for tick in itertools.count())):
            with self.assertRaises(RuntimeError):
                xif.QmpClient("sock", timeout=1).connect()
        self.assertTrue(sockets)
        for sock in sockets:
            sock.close.assert_called_once()

    def test_shared_deadline_covers_greeting_events_and_partial_reads(self):
        # Transport returns partial bytes and events while advancing time;
        # no individual read gets a fresh timeout budget.
        for payloads in ((b'{"QMP":', b'{}', b'}\n'),
                         (b'{"event":"STOP"}\n',) * 3):
            with self.subTest(payloads=payloads):
                clock = [4.0]
                sock = mock.Mock()
                chunks = iter(payloads)
                def recv(size):
                    clock[0] += 0.4
                    return next(chunks)
                sock.recv.side_effect = recv
                client = xif.QmpClient("sock", timeout=15)
                from qemutests.harness import qmp as qmp_mod
                with mock.patch.object(qmp_mod.socket, "socket", return_value=sock), \
                     mock.patch.object(qmp_mod.time, "monotonic", side_effect=lambda: clock[0]):
                    with self.assertRaises(TimeoutError):
                        client.connect(deadline=5.0)
                sock.close.assert_called_once()
                self.assertTrue(all(call.args[0] <= 1.0
                                    for call in sock.settimeout.call_args_list))

    def test_event_stream_cannot_extend_command_deadline(self):
        client = xif.QmpClient("sock", timeout=1)
        client.sock = mock.Mock()
        # Fail safely on the old loop instead of hanging the unit test.
        ticks = iter([0, 0.1, 0.5, 1.1])
        def now():
            try:
                return next(ticks)
            except StopIteration:
                raise AssertionError("total deadline was never enforced")
        from qemutests.harness import qmp as qmp_mod
        with mock.patch.object(qmp_mod.time, "monotonic", side_effect=now):
            # Bound old code's event stream to make RED finite.
            client.sock.recv.side_effect = [b'{"event":"STOP"}\n'] * 4 + [b'']
            with self.assertRaises(TimeoutError):
                client.execute("inject-nmi")


class SymbolResolutionTests(unittest.TestCase):
    """The resume label comes from the variant ELF, never a constant."""

    NM_TEXT = (
        "ffffffff81001230 T x86_intr_fault_bp_probe\n"
        "ffffffff81001234 T x86_intr_fault_bp_resume\n"
        "ffffffff81001240 t local_helper\n"
    )

    def test_symbol_parsed(self):
        symbols = xif.parse_nm_symbols(self.NM_TEXT)
        self.assertEqual(symbols.get("x86_intr_fault_bp_resume"),
                         0xFFFFFFFF81001234)

    def test_resolve_returns_the_address(self):
        self.assertEqual(
            xif.resolve_symbol(self.NM_TEXT, "x86_intr_fault_bp_resume"),
            0xFFFFFFFF81001234)

    def test_missing_symbol_returns_none(self):
        self.assertIsNone(
            xif.resolve_symbol(self.NM_TEXT, "x86_intr_fault_missing"))


# ───────────────────────────────────────────────────────────────────
# Lifecycle fixtures
# ───────────────────────────────────────────────────────────────────


class LifecycleTests(unittest.TestCase):
    """The runner's process/QMP boundary."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-x86f-"))
        self.build = self.tmp / "build"

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run(self, case, session, qmp=None, resume=BP_RESUME):
        args = _args(self.tmp, case=case)
        return xif.run_case(
            args,
            session_factory=_session_factory(session),
            qmp_factory=_qmp_factory(qmp) if qmp is not None else None,
            symbol_resolver=_symbol_resolver(resume),
            build_dir=str(self.build),
            profile="test",
        )

    def _archive(self):
        base = Path(self.build) / "logs" / "tests" / xif.SUITE
        results = sorted(base.glob("*/result.json"))
        self.assertEqual(len(results), 1,
                         f"expected exactly one archive under {base}")
        return json.loads(results[0].read_text())

    # -- the passing paths ----------------------------------------
    def test_fatal_newline_must_arrive_before_observation(self):
        fatal, bt = BP_LOG.split("\n======================", 1)
        session = FakeSession(chunks=[fatal, "\n======================" + bt])
        original = session.observe
        def observe(seconds):
            self.assertEqual(session.text, BP_LOG)
            return original(seconds)
        session.observe = observe
        self.assertEqual(self._run("bp", session), 0)

    def test_qmp_uses_the_same_deadline_for_connect_and_inject(self):
        clock = [0.0]
        session = FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock")
        def connect(*, deadline):
            self.assertEqual(deadline, 5.0)
            clock[0] = 4.0
        def execute(cmd, *, deadline):
            self.assertEqual(deadline, 5.0)
            clock[0] = 5.1
        qmp.connect, qmp.execute = connect, execute
        with mock.patch.object(xif.time, "monotonic", side_effect=lambda: clock[0]):
            self.assertEqual(self._run("nmi", session, qmp), 1)
        self.assertFalse(any(isinstance(call, tuple) and call[0] == "observe"
                             for call in session.calls))
        self.assertTrue(qmp.closed)

    def test_overall_deadline_rejects_late_fatal_and_observation(self):
        for arrival, overrun in ((4.0, 0.0), (3.0, 2.1), (3.5, 0.0)):
            with self.subTest(arrival=arrival):
                clock = [0.0]
                session = FakeSession(chunks=[BP_LOG])
                wait = session.wait_for
                def delayed_wait(predicate):
                    result = wait(predicate)
                    clock[0] = arrival
                    return result
                session.wait_for = delayed_wait
                observe = session.observe
                def delayed_observe(seconds):
                    clock[0] += seconds + overrun
                    return observe(seconds)
                session.observe = delayed_observe
                with mock.patch.object(xif.time, "monotonic", side_effect=lambda: clock[0]):
                    self.assertEqual(self._run("bp", session), 1)

    def test_bp_case_passes(self):
        session = FakeSession(chunks=[BP_LOG])
        self.assertEqual(self._run(xif.CASE_BP, session), 0)
        data = self._archive()
        self.assertEqual(data["status"], "PASS")
        self.assertEqual(data["count_unit"], "suite")
        self.assertIsNone(data["declared_ids"])
        self.assertIsNone(data["observed_ids"])
        self.assertTrue(data["stopped_by_runner"])

    def test_nmi_case_passes(self):
        session = FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock")
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 0)
        data = self._archive()
        self.assertEqual(data["status"], "PASS")
        self.assertIn("inject-nmi", qmp.commands)
        self.assertTrue(qmp.closed)

    def test_observation_window_is_at_least_one_second(self):
        session = FakeSession(chunks=[BP_LOG])
        self._run(xif.CASE_BP, session)
        windows = [c[1] for c in session.calls if isinstance(c, tuple)]
        self.assertTrue(windows, "the runner must observe a window")
        self.assertGreaterEqual(windows[-1], 1.0)

    def test_runner_owns_the_qemu_stop(self):
        session = FakeSession(chunks=[BP_LOG])
        self._run(xif.CASE_BP, session)
        self.assertIn("stop", session.calls)

    def test_diagnostic_split_across_chunks_passes(self):
        # The diagnostic arrives in two reads: the first half with the
        # armed marker, the rest in the next read.  The runner must
        # judge the WHOLE stream, not the host's read boundaries.
        head, tail = BP_LOG.split("do_int3(3),ERROR_CODE:0x00000000")
        session = FakeSession(chunks=[
            head + "do_int3(3),ERROR_CODE:0x00000000",
            tail,
        ])
        self.assertEqual(self._run(xif.CASE_BP, session), 0)

    def test_qmp_response_after_the_diagnostic_still_passes(self):
        # The QMP response and the serial bytes have no defined order:
        # a late response must not turn a good run into a failure.
        head, diagnostic = NMI_LOG.split("do_nmi(2)")
        session = FakeSession(chunks=[head])
        def deliver_before_response(cmd):
            self.assertNotIn("do_nmi(2)", session.text)
            session._text += "do_nmi(2)" + diagnostic
            self.assertIn("do_nmi(2)", session.text)
        qmp = FakeQmp("sock", on_execute=deliver_before_response)
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 0)
        self.assertTrue(qmp.closed)

    def test_archive_write_failure_is_nonzero_and_process_closed(self):
        session = FakeSession(chunks=[BP_LOG])
        with mock.patch.object(xif.RunArchive, "write", side_effect=OSError("disk full")):
            self.assertNotEqual(self._run(xif.CASE_BP, session), 0)
        self.assertIn("stop", session.calls)
        self.assertIn("close", session.calls)
        metadata = next(self.build.glob("logs/tests/intr-x86/*/metadata.json"))
        self.assertEqual(json.loads(metadata.read_text())["result"], "ERROR")

    # -- the failing paths ----------------------------------------
    def test_timeout_is_not_a_pass(self):
        session = FakeSession(chunks=["serial port init succeed\n"])
        self.assertEqual(self._run(xif.CASE_BP, session), 1)
        self.assertEqual(self._archive()["status"], "FAIL")

    def test_silence_is_not_a_pass(self):
        session = FakeSession(chunks=[])
        self.assertEqual(self._run(xif.CASE_BP, session), 1)

    def test_normal_completion_is_not_a_pass(self):
        # The guest booted normally (no fatal diagnostic at all).
        log = ("[x86-intr-fault] variant=intr-x86-fault-bp\n"
               "[x86-intr-fault] stage=post-percpu\n"
               "[x86-intr-fault] bp armed\n"
               "tty: console TTY created\n")
        session = FakeSession(chunks=[log])
        self.assertEqual(self._run(xif.CASE_BP, session), 1)

    def test_qemu_self_exit_after_evidence_is_not_a_pass(self):
        session = FakeSession(chunks=[BP_LOG], self_exited=True)
        self.assertEqual(self._run(xif.CASE_BP, session), 1)
        data = self._archive()
        self.assertFalse(data["stopped_by_runner"])

    def test_qmp_error_is_a_failure(self):
        session = FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock", error="QMP error inject-nmi: unsupported")
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 1)
        self.assertEqual(self._archive()["status"], "FAIL")

    def test_qmp_no_response_is_a_failure(self):
        session = FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock", no_response=True)
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 1)
        self.assertEqual(self._archive()["status"], "FAIL")

    def test_qmp_connect_failure_is_a_failure(self):
        session = FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock", connect_error="QMP connect failed")
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 1)

    def test_exit_during_observation_rejected_and_closed(self):
        session = FakeSession(chunks=[BP_LOG], exit_in_window=True)
        self.assertEqual(self._run(xif.CASE_BP, session), 1)
        self.assertIn("stop", session.calls)
        self.assertIn("close", session.calls)

    def test_qmp_failure_cleans_private_socket_and_process(self):
        for kind in ("error", "no_response", "connect_error"):
            with self.subTest(kind=kind):
                args = _args(self.tmp, case=xif.CASE_NMI)
                args.qmp_socket = None
                private = self.tmp / kind
                private.mkdir()
                qmp = FakeQmp("sock", **{kind: True})
                session = FakeSession(chunks=[NMI_LOG])
                with mock.patch.object(xif.tempfile, "mkdtemp", return_value=str(private)):
                    rc = xif.run_case(args,
                        session_factory=_session_factory(session),
                        qmp_factory=_qmp_factory(qmp),
                        build_dir=str(self.build), profile="test")
                self.assertEqual(rc, 1)
                self.assertTrue(qmp.closed)
                self.assertIn("stop", session.calls)
                self.assertIn("close", session.calls)
                self.assertFalse(private.exists())

    def test_spawn_error_exits_2(self):
        session = FakeSession(chunks=[BP_LOG],
                              start_exc=OSError("no such qemu"))
        self.assertEqual(self._run(xif.CASE_BP, session), 2)
        self.assertEqual(self._archive()["status"], "ERROR")

    def test_missing_resume_symbol_is_a_config_error(self):
        session = FakeSession(chunks=[BP_LOG])
        args = _args(self.tmp, case=xif.CASE_BP)
        rc = xif.run_case(
            args,
            session_factory=_session_factory(session),
            symbol_resolver=_symbol_resolver(None),
            build_dir=str(self.build),
            profile="test",
        )
        self.assertEqual(rc, 2)
        self.assertEqual(self._archive()["status"], "ERROR")


if __name__ == "__main__":
    unittest.main(verbosity=2)
