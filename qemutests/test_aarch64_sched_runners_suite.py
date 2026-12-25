"""Consolidated AArch64 AP boot contract, AP scheduler, sched tick, and EL0 selftest runner tests."""

TEST_MANIFEST = {
    "id": "qemutests.test_aarch64_sched_runners_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.aarch64_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_aarch64_ap_boot_contract.py
# ==========================================================================

from pathlib import Path
import sys
import tempfile
import unittest

_aarch64_ap_boot_contract___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_ap_boot_contract___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_ap_boot_contract___ROOT))

from qemutests import kernel_build_probe as kbp  # noqa: E402


_aarch64_ap_boot_contract__ROOT = _aarch64_ap_boot_contract___ROOT

AARCH64 = 'aarch64-clang'
RUNNER = 'qemutests/aarch64_ap_scheduler.py'

# 参与契约的生产 TU：全部用生产构建旗标编译，再从目标文件取证。
AP_SCHED_C = 'kernel/arch/aarch64/cpu/ap_sched.c'
AP_SCHED_H = 'kernel/include/arch/aarch64/ap_sched.h'
SMP_C = 'kernel/arch/aarch64/smp/smp.c'
SMP_H = 'kernel/include/arch/aarch64/smp.h'
TASK_ARCH_C = 'kernel/arch/aarch64/cpu/task_arch.c'
SCHED_BOOT_C = 'kernel/arch/aarch64/cpu/sched_boot.c'
USERSPC_C = 'kernel/init/userspace.c'
THREAD_ENTRY_S = 'kernel/arch/aarch64/cpu/thread_entry.S'
IDLE_C = 'kernel/arch/aarch64/cpu/idle.c'
IDLE_WAIT_S = 'kernel/arch/aarch64/cpu/idle_wait.S'
BOOT_MAIN_C = 'kernel/arch/aarch64/boot/main.c'
KTHREAD_C = 'kernel/sched/kthread.c'
CORE_SMP_C = 'kernel/core/smp.c'
SHOOTDOWN_C = 'kernel/arch/aarch64/boot/shootdown_probe.c'

# 参与契约的编译单元（.S 汇编单元一并编译：汇编同样只能取编译证据）。
PRODUCTION_UNITS = (
    AP_SCHED_C, SMP_C, TASK_ARCH_C, SCHED_BOOT_C, USERSPC_C, THREAD_ENTRY_S,
    IDLE_C, IDLE_WAIT_S, BOOT_MAIN_C, KTHREAD_C, CORE_SMP_C, SHOOTDOWN_C,
)

# -fno-inline 只是诊断旗标：它不改变语义，只让被内联掉的 helper 变成
# 目标文件里可见的调用边，于是「谁调用了谁」成为可观测事实。
DIAG_FLAGS = ('-fno-inline',)

_PROBE_DIR = None
_UNITS = None
_LAYOUT = None


def probe_dir():
    """探针的临时输出目录（进程内只建一次）。"""
    global _PROBE_DIR
    if _PROBE_DIR is None:
        _PROBE_DIR = tempfile.mkdtemp(prefix='ap-contract-probe-')
    return _PROBE_DIR


def probe_units():
    """按生产构建旗标编译全部参与契约的生产 TU（进程内只做一次）。"""
    global _PROBE_DIR, _UNITS
    if _UNITS is not None:
        return _UNITS
    if not kbp.toolchain_available():
        return None
    probe_dir()
    units = {}
    for rel in PRODUCTION_UNITS:
        obj = kbp.compile_probe(AARCH64, rel, _PROBE_DIR,
                                extra_flags=DIAG_FLAGS)
        if obj is None:
            return None
        units[rel] = kbp.ObjectFacts(obj)
    _UNITS = units
    return _UNITS


def probe_layout():
    """在目标 ABI 上求值 percpu_t 的字段偏移与 SMP 阶段枚举值。"""
    global _PROBE_DIR, _LAYOUT
    if _LAYOUT is not None:
        return _LAYOUT
    if not kbp.toolchain_available():
        return None
    source = (
        '#include <stddef.h>\n'
        '#include <percpu/percpu.h>\n'
        '#include <arch/smp.h>\n'
        '#include <errno.h>\n'
    )
    exprs = {
        'os01_probe_off_scheduler_ok': 'offsetof(percpu_t, scheduler_ok)',
        'os01_probe_off_idle': 'offsetof(percpu_t, idle)',
        'os01_probe_off_online': 'offsetof(percpu_t, online)',
        'os01_probe_stage_online': 'SMP_STAGE_ONLINE',
        'os01_probe_etimeout': 'ETIMEDOUT',
    }
    _LAYOUT = kbp.probe_constants(AARCH64, CORE_SMP_C, probe_dir(), source,
                                  exprs)
    return _LAYOUT


def signed64(value: int) -> int:
    """把探针里的 unsigned long 常量还原成有符号 64 位值。"""
    if value >= (1 << 63):
        return value - (1 << 64)
    return value


# 冻结接口的编译期探针：把每个入口绑到**精确**的函数指针类型上。
# 签名一旦漂移，这段 TU 就编译不过（clang 对不兼容的函数指针赋值报错）。
FROZEN_SIGNATURE_PROBE = """
#include <arch/aarch64/ap_sched.h>
#include <arch/aarch64/smp.h>
#include <stdint.h>
#include <stdbool.h>

__attribute__((used)) static void (*const p_prepare)(void) =
    aarch64_ap_sched_prepare;
__attribute__((used)) static void (*const p_release)(void) =
    aarch64_ap_sched_release;
__attribute__((used)) static bool (*const p_released)(uint32_t) =
    aarch64_ap_sched_released;
__attribute__((used)) static void (*const p_enter)(uint32_t) =
    aarch64_ap_sched_enter;
__attribute__((used)) static void (*const p_handoff)(uint32_t) =
    aarch64_ap_idle_handoff;
__attribute__((used)) static void (*const p_stack)(uint64_t, thread_t *,
                                                  uint32_t) =
    aarch64_ap_stack_enter;
__attribute__((used)) static const cpumask_t *(*const p_mask)(void) =
    aarch64_smp_accepted_mask;
"""

# 反向对照：把 released() 绑到错误签名上，编译必须失败——否则上面的
# 正向探针证明不了任何东西。
FROZEN_SIGNATURE_NEGATIVE = """
#include <arch/aarch64/ap_sched.h>
#include <stdint.h>

__attribute__((used)) static uint32_t (*const p_bad)(uint64_t) =
    aarch64_ap_sched_released;
"""


def _ack_gates(events, ack):
    """ACK 调用之前的「闸门」事件（与 NO_ACK 故障点有关的比较/条件分支）。

    编译产物里这道闸门有两种形态：故障点折叠为常量 0（生产旗标）时
    是一条 cbz，活跃时（自测旗标）是比较 a64_no_ack_cpu 返回值的
    cmp + 条件分支；两种都算数。
    """
    gates = []
    for event in events[:ack]:
        if event[0] == 'imm' and event[1][0].startswith('cmp'):
            gates.append(event)
        elif event[0] == 'other' and event[1] in ('cbz', 'cbnz', 'tbz',
                                                  'tbnz'):
            gates.append(event)
    return gates


class ApHandoffCompileContract(unittest.TestCase):
    """冻结的 §3.2 接口与接线：由**编译产物**证明。

    每条断言都落在编译后的事实上：

    * 接口存在且签名精确 → 探针 TU 能否编译；
    * 谁调用了谁 → 目标文件里的调用边；
    * 先后顺序 → 目标文件里的指令流顺序；
    * 字段访问 → 落在该字段偏移上的访存指令。
    """

    @classmethod
    def setUpClass(cls):
        cls.units = probe_units()
        cls.layout = probe_layout()
        if cls.units is None or cls.layout is None:
            raise unittest.SkipTest(
                '编译探针不可用：需要 clang/llvm 工具链与生产构建旗标')

    def unit(self, rel):
        return self.units[rel]

    def test_frozen_interface_signatures_are_compile_checked(self):
        """冻结接口必须以**精确签名**存在（由编译器裁决）。

        正向探针把六个入口绑到精确的函数指针类型上；反向对照证明这个
        探针确实敏感——错误签名必须编译失败。
        """
        flags = ('-fno-inline',
                 '-Werror=incompatible-function-pointer-types')
        good = kbp.compile_probe_source(
            AARCH64, AP_SCHED_C, probe_dir(), FROZEN_SIGNATURE_PROBE,
            extra_flags=flags)
        self.assertIsNotNone(good, '冻结接口的签名探针必须编译通过')
        bad = kbp.compile_probe_source(
            AARCH64, AP_SCHED_C, probe_dir(), FROZEN_SIGNATURE_NEGATIVE,
            extra_flags=flags)
        self.assertIsNone(bad,
                          '反向对照：错误签名必须编译失败，'
                          '否则正向探针证明不了任何东西')

    def test_release_gate_reads_the_frozen_accepted_mask(self):
        """放行闸门必须读冻结的准入位（§3.2）。"""
        unit = self.unit(AP_SCHED_C)
        for func in ('aarch64_ap_sched_released',
                     'aarch64_ap_sched_prepare',
                     'aarch64_ap_sched_release'):
            with self.subTest(func=func):
                self.assertTrue(
                    unit.has_call(func, 'aarch64_smp_accepted_mask'),
                    f'{func} 必须调用 aarch64_smp_accepted_mask')
        # 闸门本身还必须带获取语义（acquire load）。
        self.assertIn('ldar',
                      unit.mnemonics('aarch64_ap_sched_released'),
                      '放行闸门必须用 acquire 语义读取')

    def test_bsp_release_waits_on_scheduler_ok_with_a_cycle_deadline(self):
        """BSP 必须等 AP 的 scheduler_ok，并用硬件计数器兜底。"""
        unit = self.unit(AP_SCHED_C)
        release = 'aarch64_ap_sched_release'
        self.assertTrue(unit.has_call(release, 'arch_cycle_counter'))
        self.assertTrue(unit.has_call(release, 'arch_cycle_freq'))
        # 等的是 percpu_data[cpu].scheduler_ok：偏移取自目标 ABI。
        off = self.layout['os01_probe_off_scheduler_ok']
        self.assertTrue(unit.refs_symbol(release, 'percpu_data'))
        acquires = [offset for mnemonic, offset in unit.access_offsets(release)
                    if mnemonic.startswith('ldar')]
        self.assertIn(off, acquires,
                      '放行路径必须 acquire 读取 '
                      'percpu_data[cpu].scheduler_ok')

    def test_prepare_constructs_permanent_idles_without_current(self):
        """prepare 构造永久 idle，且不碰 current / 不分配 PID。"""
        unit = self.unit(AP_SCHED_C)
        prepare = 'aarch64_ap_sched_prepare'
        # 独立的链表节点 + 挂到全局任务链表（持全局锁）。
        self.assertTrue(unit.has_call(prepare, 'list_init'))
        self.assertTrue(unit.has_call(prepare, 'list_add_to_before'))
        # 锁地址可能被常量传播进同 TU 的静态 helper（-fno-inline 下
        # arch_atomic_cas 会被特化成只操作 task_list_lock 的副本），
        # 因此沿直接调用边查一层，仍然只认编译产物里的重定位证据。
        lock_holders = [prepare] + unit.call_targets(prepare)
        self.assertTrue(
            any(unit.refs_symbol(fn, 'task_list_lock') for fn in lock_holders),
            'prepare 必须在持有 task_list_lock 时挂入全局任务链表')
        self.assertTrue(unit.refs_symbol(prepare, 'idle_resume'))
        # 启动栈没有 current，构造器也不拥有 PID 分配。
        for banned in ('arch_current_task', 'get_current_task', 'alloc_pid'):
            with self.subTest(banned=banned):
                self.assertFalse(unit.has_call(prepare, banned),
                                 f'prepare 不得调用 {banned}')

    def test_ap_enter_idle_polls_the_release_gate(self):
        """AP 的空闲循环必须轮询放行闸门。"""
        unit = self.unit(SMP_C)
        idle = 'arch_smp_ap_enter_idle'
        self.assertTrue(unit.has_call(idle, 'aarch64_ap_sched_released'))
        self.assertTrue(unit.has_call(idle, 'aarch64_ap_sched_enter'))

    def test_bsp_releases_after_publishing_own_readiness(self):
        """AP 闸门只能在 BSP 发布自己的 scheduler_ok 之后打开。

        产品构建（OS01_HAS_USERSPACE=1）把这条序列放在
        kernel/init/userspace.c → kernel/arch/aarch64/cpu/sched_boot.c：
        userspace 入口先 sched_boot_start()（发布 BSP 的 scheduler_ok），
        再进 arch_sched_boot_idle()，后者才调用 aarch64_ap_sched_release()。
        """
        userspace = self.unit(USERSPC_C)
        boot = self.unit(SCHED_BOOT_C)
        start = userspace.call_index('kernel_start_userspace',
                                     'sched_boot_start')
        idle = userspace.call_index('kernel_start_userspace',
                                    'arch_sched_boot_idle')
        self.assertIsNotNone(start, 'userspace 入口必须调用 sched_boot_start')
        self.assertIsNotNone(idle, 'userspace 入口必须调用 arch_sched_boot_idle')
        self.assertLess(start, idle,
                        'AP 闸门只能在 BSP 发布 scheduler_ok 之后打开')
        self.assertTrue(boot.has_call('arch_sched_boot_idle',
                                      'aarch64_ap_sched_release'))

    def test_bsp_prepare_runs_before_the_stack_switch(self):
        """AP idle 的构造必须发生在切换到 BSP 任务栈之前。"""
        unit = self.unit(BOOT_MAIN_C)
        func = 'arch_start_kernel_idle'
        prepare = unit.call_index(func, 'aarch64_ap_sched_prepare')
        switch = unit.call_index(func, 'arch_aarch64_prepare_bsp_handoff')
        self.assertIsNotNone(prepare)
        self.assertIsNotNone(switch)
        self.assertLess(prepare, switch,
                        'AP idle 的构造必须发生在栈切换之前')

    def test_handoff_installs_idle_and_publishes_scheduler_ok(self):
        """handoff 必须装上 rq->idle，并以 release 语义发布 scheduler_ok。"""
        unit = self.unit(AP_SCHED_C)
        handoff = 'aarch64_ap_idle_handoff'
        self.assertTrue(unit.refs_symbol(handoff, 'percpu_data'))
        idle_off = self.layout['os01_probe_off_idle']
        ok_off = self.layout['os01_probe_off_scheduler_ok']
        stores = [off for m, off in unit.access_offsets(handoff)
                  if m.startswith('str') and not m.startswith('stlr')]
        self.assertIn(idle_off, stores,
                      'handoff 必须把 idle 写进 percpu_data[cpu].idle')
        releases = [off for m, off in unit.access_offsets(handoff)
                    if m.startswith('stlr')]
        self.assertIn(ok_off, releases,
                      'handoff 必须以 release 语义发布 scheduler_ok')
        self.assertTrue(unit.has_call(handoff, 'arch_current_task'),
                        'handoff 必须核对当前任务')

    def test_arm_idle_uses_the_masked_wait_helper(self):
        """aarch64 空闲必须走被审计的等待 helper（P2 §5.3）。"""
        unit = self.unit(IDLE_C)
        step = 'arch_aarch64_idle_step'
        self.assertTrue(unit.has_call(step, 'ap_work_run_one'))
        self.assertTrue(unit.has_call(step, 'aarch64_idle_wait_irq'))
        # 目标文件里根本没有 wfi 指令（源码文本扫描证明不了这一点）。
        self.assertNotIn('wfi', unit.all_mnemonics(),
                         'aarch64 空闲 C 代码里不得出现内联 wfi')
        # 等待之前必须已经释放 rq 锁：等待调用前一条调用即解锁。
        calls = unit.call_targets(step)
        wait = calls.index('aarch64_idle_wait_irq')
        self.assertGreater(wait, 0)
        self.assertEqual(calls[wait - 1], 'arch_local_irq_restore',
                         '等待 helper 之前必须先释放 rq 锁')

    def test_kthread_prepare_accepts_verified_ap_targets(self):
        """通用构造器必须同时校验 online 与 scheduler_ok。"""
        unit = self.unit(KTHREAD_C)
        on_off = self.layout['os01_probe_off_online']
        ok_off = self.layout['os01_probe_off_scheduler_ok']
        hits = []
        for func in unit.func_order:
            if not unit.refs_symbol(func, 'percpu_data'):
                continue
            loads = [off for m, off in unit.access_offsets(func)
                     if m.startswith('ldar')]
            if on_off in loads and ok_off in loads:
                hits.append(func)
        self.assertTrue(hits,
                        '通用构造器必须 acquire 读取 percpu_data[cpu].online '
                        '与 percpu_data[cpu].scheduler_ok')

    def test_ap_trampoline_validates_stack_geometry(self):
        """汇编跳板必须校验栈几何后再交给 C handoff。"""
        unit = self.unit(THREAD_ENTRY_S)
        tramp = 'aarch64_ap_stack_enter'
        self.assertTrue(unit.has_function(tramp))
        self.assertIn('b.ne', unit.mnemonics(tramp),
                      '跳板必须用条件分支校验栈几何')
        self.assertIn('aarch64_ap_idle_handoff', unit.call_targets(tramp),
                      '跳板必须转交给 C handoff')


class Boot1PublicationCompileContract(unittest.TestCase):
    """BOOT-1：AP 通过统一 common entry 发布自己的 runtime online。

    online=1 必须以 release 语义**严格早于** post-online 握手；aarch64
    的握手钩子负责 boot-slot ACK，NO_ACK 注入只关掉 ACK、绝不动发布；
    NO_ACK 的 AP 在 stage 8 fail-closed，不再有降级观测。
    """

    @classmethod
    def setUpClass(cls):
        cls.units = probe_units()
        cls.layout = probe_layout()
        if cls.units is None or cls.layout is None:
            raise unittest.SkipTest(
                '编译探针不可用：需要 clang/llvm 工具链与生产构建旗标')

    def unit(self, rel):
        return self.units[rel]

    def test_ap_publishes_runtime_online_before_boot_ack(self):
        """common entry 是唯一的 online 发布点，且严格早于握手。"""
        unit = self.unit(CORE_SMP_C)
        entry = 'smp_ap_common_entry'
        off = self.layout['os01_probe_off_online']
        events = unit.events(entry)
        store = None
        post = None
        for idx, event in enumerate(events):
            if (store is None and event[0] == 'mem'
                    and event[1][0].startswith('stlr')
                    and event[1][1] == off):
                store = idx
            if (post is None and event[0] == 'call'
                    and event[1] == 'arch_smp_ap_post_online'):
                post = idx
        self.assertIsNotNone(store,
                             'common entry 必须以 release 语义发布 online')
        self.assertIsNotNone(post, 'common entry 必须调用 post-online 握手')
        self.assertLess(store, post,
                        'online 的 release 发布必须严格早于 post-online 握手')

    def test_no_ack_injection_gates_only_the_ack(self):
        """NO_ACK 注入只关掉 ACK，绝不动 online 的发布。

        NO_ACK 已迁移为运行期故障点 ``KTEST_FAILPOINT("aarch64.smp.no_ack")``。
        差分探针编译两份 SMP_C：生产旗标（故障点折叠为常量 0）与自测旗标
        （``-DOS01_SELFTEST=1``，故障点活跃、调用 ktest_fault_active）。
        ACK 前的闸门必须跟着变——生产形态是「常量 0 的 cbz」，活跃形态
        是「比较 a64_no_ack_cpu 返回值的 cmp」——这才证明这道闸门真的由
        那个故障点驱动（而不是别的巧合分支）。
        """
        unit = self.unit(SMP_C)
        post = 'arch_smp_ap_post_online'
        events = unit.events(post)
        ack = None
        for idx, event in enumerate(events):
            if event[0] == 'call' and event[1] == 'boot_online_set':
                ack = idx
                break
        self.assertIsNotNone(ack, 'post-online 钩子必须发出 boot-slot ACK')
        gates = _ack_gates(events, ack)
        self.assertTrue(gates, 'ACK 之前必须有 NO_ACK 闸门')
        # 差分探针：把故障点编译为活动态（自测构建的真实旗标，见
        # kernel/Makefile 的 -DOS01_SELFTEST=1），闸门必须跟着变。
        alt = kbp.compile_probe(
            AARCH64, SMP_C, probe_dir(),
            extra_flags=DIAG_FLAGS + ('-DOS01_SELFTEST=1',))
        self.assertIsNotNone(alt, '差分探针必须编译通过')
        alt_facts = kbp.ObjectFacts(alt)
        alt_events = alt_facts.events(post)
        alt_ack = None
        for idx, ev in enumerate(alt_events):
            if ev[0] == 'call' and ev[1] == 'boot_online_set':
                alt_ack = idx
                break
        self.assertIsNotNone(alt_ack)
        alt_gates = _ack_gates(alt_events, alt_ack)
        self.assertNotEqual(gates, alt_gates,
                            'NO_ACK failpoint 必须真的驱动 ACK 闸门')
        # 活跃形态的闸门证据：ACK 之前调用故障点选择器 a64_no_ack_cpu，
        # 并对其返回值做寄存器比较 + 条件分支（生产形态里调用被常量折叠，
        # 只剩一条对 cpu_id 的裸 cbz）。
        pre_ack_ops = list(alt_events[:alt_ack])
        self.assertIn(('call', 'a64_no_ack_cpu'), pre_ack_ops,
                      '活跃形态必须在 ACK 之前调用 a64_no_ack_cpu')
        pre_ack_mnemonics = [ev[1] for ev in pre_ack_ops if ev[0] == 'other']
        self.assertIn('cmp', pre_ack_mnemonics,
                      '活跃形态闸门必须比较 a64_no_ack_cpu 的返回值')
        # a64_no_ack_cpu 的主体必须调用 ktest_fault_active——闸门由
        # KTEST_FAILPOINT("aarch64.smp.no_ack") 驱动。
        self.assertIn(('call', 'ktest_fault_active'),
                      list(alt_facts.events('a64_no_ack_cpu')))
        self.assertIn(b'aarch64.smp.no_ack', alt_facts.raw_bytes())

    def test_no_ack_fails_closed_at_stage_online(self):
        """NO_ACK 的 AP 在 stage 8 fail-closed，没有降级观测。"""
        main = self.unit(BOOT_MAIN_C)
        blob = main.raw_bytes()
        self.assertNotIn(b'boot1_no_ack_observation', blob)
        self.assertNotIn(b'a64-no-ack', blob)
        unit = self.unit(SMP_C)
        stage = self.layout['os01_probe_stage_online']
        etimeout = signed64(self.layout['os01_probe_etimeout'])
        boot = 'arch_smp_boot_aps'
        events = unit.events(boot)
        timeout_imm = -abs(etimeout)
        failed = False
        for idx, event in enumerate(events):
            if event != ('imm', ('mov', stage)):
                continue
            window = events[idx:idx + 4]
            if ('imm', ('mov', timeout_imm)) not in window:
                continue
            if any(ev[0] == 'other' and ev[1].startswith('b') for ev in window):
                failed = True
                break
        self.assertTrue(failed,
                        'arch_smp_boot_aps 必须以 SMP_STAGE_ONLINE / '
                        '-ETIMEDOUT fail-closed')
        self.assertTrue(unit.has_call(boot, 'a64_smp_fail'))
        # 页表探针的降级调用已经退役：只能以 true 收尾。
        probe = None
        for idx, event in enumerate(events):
            if (event[0] == 'call'
                    and event[1] == 'aarch64_page_table_probe_finish'):
                probe = idx
                break
        self.assertIsNotNone(probe, 'boot_aps 必须收尾页表探针')
        window = [ev[1][1] for ev in events[max(0, probe - 4):probe]
                  if ev[0] == 'imm']
        self.assertTrue(window, '页表探针收尾必须带参数')
        self.assertEqual(window[-1], 1, '页表探针只能以 true 收尾')
        # 统一失败出口带着 "smp" 组件标签。
        core = self.unit(CORE_SMP_C)
        self.assertTrue(
            any(core.has_call(func, 'boot_failure_stop')
                for func in core.func_order),
            'core/smp.c 必须走 boot_failure_stop')
        self.assertIn(b'\x00smp\x00', core.raw_bytes(),
                      'core/smp.c 必须带 "smp" 组件标签调用 boot_failure_stop')

    def test_probe_gate_waits_for_all_ipi_ready_before_runtime_reads(self):
        """探针必须先等 ipi_ready 计数到达发现的核心数。"""
        unit = self.unit(SHOOTDOWN_C)
        relocs = unit.relocation_symbols()
        self.assertIn('ipi_ready_count_get', relocs,
                      '探针必须接上 ipi_ready 计数器')
        self.assertIn('dtb_cpu_count', relocs,
                      '探针必须读发现的核心数')
        self.assertTrue(
            any(unit.has_call(func, 'dtb_cpu_count')
                for func in unit.func_order),
            '探针必须调用发现的核心数')


class AcceptedMaskCompileContract(unittest.TestCase):
    """冻结的 boot ACK 掩码：发布一次、按 acquire 读取、来自 boot 结果。"""

    @classmethod
    def setUpClass(cls):
        cls.units = probe_units()
        if cls.units is None:
            raise unittest.SkipTest(
                '编译探针不可用：需要 clang/llvm 工具链与生产构建旗标')

    def unit(self, rel):
        return self.units[rel]

    def test_smp_header_declares_accepted_mask(self):
        """掩码入口必须在公开头文件里以精确签名声明。

        签名探针只 include 公开头文件，并把入口绑到精确的函数指针类型
        上：签名漂移会让探针 TU 编译失败。
        """
        self.assertIn('#include <arch/aarch64/smp.h>', FROZEN_SIGNATURE_PROBE)
        self.assertIn('aarch64_smp_accepted_mask', FROZEN_SIGNATURE_PROBE)
        self.assertIn('cpumask_t *(*const p_mask)(void)', FROZEN_SIGNATURE_PROBE)

    def test_frozen_from_boot_result_in_all_paths(self):
        """掩码来自 boot 结果，发布后只读，且带 acquire 语义。"""
        unit = self.unit(SMP_C)
        getter = 'aarch64_smp_accepted_mask'
        self.assertTrue(unit.has_function(getter))
        # 读取已发布的掩码指针：acquire load + 指向那个静态槽位。
        self.assertTrue(unit.refs_local(getter, 'a64_accepted_mask_published'),
                        '掩码读取必须来自已发布的槽位')
        self.assertIn('ldar', unit.mnemonics(getter),
                      '掩码读取必须带 acquire 语义')
        # 掩码来自 boot 结果（UP / PSCI 不可用时结果从未被写入）。
        self.assertTrue(unit.refs_local('arch_smp_boot_aps', 'boot_result'),
                        '掩码必须来自 boot 结果')
        # 发布只发生一次，且是 release 语义。
        self.assertTrue(
            [m for m in unit.mnemonics('arch_smp_boot_aps')
             if m.startswith('stlr')],
            '掩码发布必须带 release 语义')


class FatalOwnerEvidenceContract(unittest.TestCase):
    """Mock-tool-output unittests for the fatal-owner runner branch."""

    @classmethod
    def setUpClass(cls):
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            'aarch64_ap_scheduler', _aarch64_ap_boot_contract__ROOT / RUNNER)
        cls.runner = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.runner)

    def test_fatal_line_parser_accepts_the_exact_evidence(self):
        parse = self.runner.parse_ap_fatal_line
        self.assertEqual(parse('[ap-fatal] owner=0 arrivals_mask=3 '
                               'entrants=1 losers=1'), (0, 3, 1, 1))
        self.assertEqual(parse('[ap-fatal] owner=1 arrivals_mask=3 '
                               'entrants=1 losers=1'), (1, 3, 1, 1))

    def test_fatal_line_parser_rejects_wrong_values(self):
        parse = self.runner.parse_ap_fatal_line
        for line in (
            '[ap-fatal] owner=2 arrivals_mask=3 entrants=1 losers=1',
            '[ap-fatal] owner=0 arrivals_mask=1 entrants=1 losers=1',
            '[ap-fatal] owner=0 arrivals_mask=3 entrants=2 losers=1',
            '[ap-fatal] owner=0 arrivals_mask=3 entrants=1 losers=0',
            '[ap-fatal] owner=0 arrivals_mask=3 entrants=1 losers=2',
            '[ap-fatal] owner=0 arrivals_mask=3 entrants=1',
            'owner=0 arrivals_mask=3 entrants=1 losers=1',
        ):
            self.assertIsNone(parse(line), line)

    def test_fatal_evidence_gate_requires_exactly_one_owner_line(self):
        ok, errors = self.runner.check_fatal_evidence([
            '[ap-fatal] owner=0 arrivals_mask=3 entrants=1 losers=1'])
        self.assertEqual((ok, errors), (0, []))
        ok, errors = self.runner.check_fatal_evidence([])
        self.assertNotEqual(ok, 0)
        ok, errors = self.runner.check_fatal_evidence([
            '[ap-fatal] owner=0 arrivals_mask=3 entrants=1 losers=1',
            '[ap-fatal] owner=1 arrivals_mask=3 entrants=1 losers=1'])
        self.assertNotEqual(ok, 0)

    def test_fatal_boot_must_not_report_success_end(self):
        ok, errors = self.runner.check_fatal_evidence([
            '[TEST] END failed=0',
            '[ap-fatal] owner=0 arrivals_mask=3 entrants=1 losers=1'])
        self.assertNotEqual(ok, 0)

    def test_normal_elf_audit_rejects_injection_symbols(self):
        class FakeNM:
            def __init__(self, symbols):
                self.symbols = symbols
                self.calls = []

            def __call__(self, _nm, elf):
                self.calls.append(elf)
                return 0, ''.join(f'00000000 T {s}\n'
                                  for s in self.symbols), ''

        # Audit convention: ok==1 means the ELF is clean; any injection
        # symbol is a failure (ok==0) naming the symbol.
        nm = FakeNM(['aarch64_ap_fatal_owner_enter',
                     'aarch64_context_fatal_asm'])
        ok, err, _sha = self.runner.audit_no_injection_symbols(
            nm, 'kernel.elf', 'llvm-nm')
        self.assertEqual(ok, 0)
        self.assertIn('aarch64_ap_fatal_owner_enter', err)

        nm = FakeNM(['aarch64_context_fatal_asm', 'idle_resume'])
        ok, err, _sha = self.runner.audit_no_injection_symbols(
            nm, 'kernel.elf', 'llvm-nm')
        self.assertEqual((ok, err), (1, ''))

    def test_missing_elf_fails_the_audit(self):
        ok, err, _sha = self.runner.audit_no_injection_symbols(
            None, '/nonexistent/kernel.elf', 'llvm-nm')
        self.assertEqual(ok, 0)
        self.assertIn('ELF not found', err)


class RunnerSessionCleanupContract(unittest.TestCase):
    """A mock QemuSession proves the runner stops, joins and reports on
    timeout and on exception — never a bare Popen reimplementation."""

    @classmethod
    def setUpClass(cls):
        import importlib.util
        import types
        spec = importlib.util.spec_from_file_location(
            'aarch64_ap_scheduler', _aarch64_ap_boot_contract__ROOT / RUNNER)
        cls.runner = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.runner)
        # No real QEMU/dtb generation in these contract tests.
        cls.runner.generate_diagnostic_dtb = lambda *a, **k: '/dev/null'
        # Real files for the metadata SHA256 step.
        tmp = Path(tempfile.mkdtemp(prefix='ap-runner-mock-'))
        for name in ('img', 'fw', 'elf'):
            (tmp / name).write_bytes(b'mock-' + name.encode())
        cls.args = types.SimpleNamespace(
            qemu='qemu', llvm_nm='llvm-nm', build_dir=None,
            profile='test', log_dir=str(tmp), timeout=120,
            case='fatal-owner', image=str(tmp / 'img'),
            firmware=str(tmp / 'fw'), elf=str(tmp / 'elf'),
            normal_elf=None, phase='ap')

    def _make_factory(self, behavior):
        events = {'started': 0, 'stopped': 0, 'joined': 0, 'closed': 0,
                  'text': ''}

        class MockSession:
            def __init__(self, **kw):
                events['started'] += 1
                self.timed_out = False
                self.returncode = None
                self.text = ''
                self.stopped_by_runner = False

            def start(self):
                events['started'] += 1

            def wait_for(self, predicate):
                behavior(self, predicate)
                return ''

            def observe(self, seconds):
                return ''

            def stop(self):
                events['stopped'] += 1
                self.stopped_by_runner = True

            def close(self):
                events['closed'] += 1

            def join(self, timeout=None):
                events['joined'] += 1

        return MockSession, events

    def test_timeout_stops_and_closes_the_session(self):
        def timeout_behavior(session, predicate):
            session.timed_out = True
            session.text = 'no evidence ever'
        factory, events = self._make_factory(timeout_behavior)
        code = self.runner.run_fatal_boot(
            self.args,
            {'image': self.args.image, 'firmware': self.args.firmware,
             'elf': self.args.elf},
            session_factory=factory)
        self.assertEqual(code, 1)   # timeout is a FAIL, not an ERROR
        self.assertEqual(events['stopped'], 1)
        self.assertEqual(events['closed'], 1)

    def test_exception_stops_and_closes_the_session(self):
        def boom(session, predicate):
            raise RuntimeError('mid-boot failure')
        factory, events = self._make_factory(boom)
        code = self.runner.run_fatal_boot(
            self.args,
            {'image': self.args.image, 'firmware': self.args.firmware,
             'elf': self.args.elf},
            session_factory=factory)
        self.assertEqual(code, 2)   # runner error
        self.assertEqual(events['closed'], 1)

    def test_duplicate_owner_evidence_fails(self):
        import types
        text = ('[ap-fatal] owner=0 arrivals_mask=3 entrants=1 losers=1\n'
                '[ap-fatal] owner=1 arrivals_mask=3 entrants=1 losers=1\n')
        ok, errors = self.runner.check_fatal_evidence(
            self.runner.extract_ap_fatal_lines(text))
        self.assertNotEqual(ok, 0)
        self.assertTrue(any('exactly one owner line' in e for e in errors))

    def test_participant_missing_fails(self):
        # arrivals_mask=1 means only ONE of the two CPUs arrived — the
        # frozen evidence requires both.
        ok, errors = self.runner.check_fatal_evidence(
            self.runner.extract_ap_fatal_lines(
                '[ap-fatal] owner=0 arrivals_mask=1 entrants=1 losers=0\n'))
        self.assertNotEqual(ok, 0)


class ModeConflictContract(unittest.TestCase):
    """MODE=sched-ap must be rejected at the OUTER make for conflicting
    selectors (never only inside the profile sub-make)."""

    def test_outer_make_rejects_kernel_selftest_override(self):
        import subprocess
        proc = subprocess.run(
            ['make', 'PROFILE=aarch64-clang', 'test-aarch64',
             'MODE=sched-ap', 'KERNEL_SELFTEST=1', '-n'],
            cwd=_aarch64_ap_boot_contract__ROOT, capture_output=True, text=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn('MODE=sched-ap cannot be combined',
                      proc.stderr)

    def test_outer_make_rejects_old_sched_selector(self):
        import subprocess
        proc = subprocess.run(
            ['make', 'PROFILE=aarch64-clang', 'test-aarch64',
             'MODE=sched-ap', 'AARCH64_SCHED_TEST=positive', '-n'],
            cwd=_aarch64_ap_boot_contract__ROOT, capture_output=True, text=True)
        self.assertNotEqual(proc.returncode, 0)
        # The outer make must refuse the combination — either through
        # the MODE=sched-ap guard or the profile's selector validation.
        combined = ('MODE=sched-ap cannot be combined' in proc.stderr or
                    'cannot be combined' in proc.stderr or
                    'requires KERNEL_SELFTEST' in proc.stderr)
        self.assertTrue(combined, proc.stderr[-500:])

    def test_outer_make_rejects_invalid_mode_value(self):
        import subprocess
        proc = subprocess.run(
            ['make', 'PROFILE=aarch64-clang', 'test-aarch64',
             'MODE=sched-ap', 'AP_SCHED_CASE=bogus', '-n'],
            cwd=_aarch64_ap_boot_contract__ROOT, capture_output=True, text=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("invalid AP_SCHED_CASE='bogus'", proc.stderr)


class IdleWaitHelperAudit(unittest.TestCase):
    """P2 Task 3: the REAL aarch64_idle_wait_irq body must be exactly
    dsb sy / wfi / ret with NO DAIF-setting instruction (opening IRQs
    before the WFI would consume a pending SGI and sleep with work
    pending).  The ASSEMBLED body pins it; the harness audits the real
    ELF after prepare — here with simulated objdump output."""

    def test_helper_is_exactly_the_three_instructions(self):
        """等待 helper 必须恰好是 dsb sy / wfi / ret，且不动 DAIF。

        证据来自**汇编产物**：.S 用生产旗标汇编后，目标文件里的机器码
        就是那三条指令——比读汇编源码文本强得多。
        """
        obj = kbp.compile_probe(AARCH64, IDLE_WAIT_S, probe_dir(),
                                extra_flags=DIAG_FLAGS)
        self.assertIsNotNone(obj, 'idle_wait.S 必须能用生产旗标汇编')
        facts = kbp.ObjectFacts(obj)
        helper = 'aarch64_idle_wait_irq'
        self.assertTrue(facts.has_function(helper))
        pairs = [(mnemonic, ops) for _addr, mnemonic, ops
                 in facts.instructions(helper)]
        self.assertEqual([m for m, _ops in pairs], ['dsb', 'wfi', 'ret'])
        self.assertEqual(pairs[0][1], 'sy')
        for _mnemonic, ops in pairs:
            self.assertNotIn('daif', ops.lower())

    def test_simulated_objdump_audit(self):
        import importlib.util
        import types
        spec = importlib.util.spec_from_file_location(
            'aarch64_ap_scheduler', _aarch64_ap_boot_contract__ROOT / RUNNER)
        runner = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(runner)

        def audit(instrs):
            text = ('ffff000040000000 <aarch64_idle_wait_irq>:\n' +
                    '\n'.join(f'  ffff00004000{4 * i:04x}:\t{m}'
                              for i, m in enumerate(instrs)))
            return runner.audit_idle_wait_disassembly(text)

        ok, err = audit(['dsb sy', 'wfi', 'ret'])
        self.assertEqual((ok, err), (1, ''))
        ok, err = audit(['dsb sy', 'msr daifclr, #2', 'wfi', 'ret'])
        self.assertEqual(ok, 0)   # DAIF op: rejected (ok==0)
        self.assertIn('daif', err)
        ok, err = audit(['dsb sy', 'nop', 'wfi', 'ret'])
        self.assertEqual(ok, 0)   # extra instruction: rejected (ok==0)
        ok, err = audit(['dsb sy', 'wfi'])
        self.assertEqual(ok, 0)   # missing ret: rejected (ok==0)


# ==========================================================================
# Merged from qemutests/test_aarch64_ap_scheduler.py
# ==========================================================================

from pathlib import Path
import importlib.util
import unittest

_aarch64_ap_scheduler__ROOT = Path(__file__).resolve().parents[1]

_spec = importlib.util.spec_from_file_location(
    'aarch64_ap_scheduler', _aarch64_ap_scheduler__ROOT / 'qemutests' / 'aarch64_ap_scheduler.py')
ap_sched = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ap_sched)


def case_line(case, cpu, fields):
    kv = " ".join(f"{k}={v}" for k, v in fields.items())
    return f"[ap-sched] phase=ap case={case} cpu={cpu} {kv}"


def build_trace(cpus):
    """A complete, valid positive trace at @cpus."""
    lines = [f"[ap-sched] START phase=ap cpus={cpus} "
             f"accepted_mask={(1 << cpus) - 1}"]
    for cpu in range(cpus):
        lines += [
            case_line("ready", cpu, {"scheduler_ok": 1, "idle_on_cpu": 1,
                                     "idle_on_rq": 0, "unique_stack": 1}),
            case_line("entry", cpu, {"entries": 2, "wrong_cpu": 0,
                                     "bad_mask": 0, "bad_sp": 0,
                                     "bad_regs": 0}),
            case_line("yield", cpu, {"tasks": 2, "yields": 64,
                                     "bad_canary": 0, "irq_switches": 0}),
            case_line("reap", cpu, {"tasks": 256, "stack_alloc": 256,
                                    "stack_free": 256, "ctx_alloc": 256,
                                    "ctx_free": 256, "bad_stack": 0,
                                    "duplicate": 0, "overflow": 0,
                                    "idle_freed": 0}),
            case_line("work", cpu, {"pre_handoff": 1, "post_handoff": 1,
                                    "seq_ok": 1}),
        ]
    lines.append(
        case_line("admission", 0,
                  {"invalid_rejected": 1, "zero_publish": 1,
                   "unready_rejected": 0 if cpus == 1 else 1,
                   "unready_na": 1 if cpus == 1 else 0}))
    lines.append(
        case_line("default-mask", 0,
                  {"default_cpu0": 1,
                   "ap_to_bsp": 0 if cpus == 1 else 1,
                   "bsp_to_ap": 0 if cpus == 1 else 1,
                   "ap_to_ap": 0 if cpus == 1 else 1,
                   "na": 1 if cpus == 1 else 0}))
    lines.append("[ap-sched] END phase=ap failed=0")
    lines.append("[TEST] END suite=kernel-selftest total=12 passed=12 failed=0 skipped=0")
    return "\n".join(lines) + "\n"


class StartLineTests(unittest.TestCase):
    def test_start_accepts_full_masks(self):
        for cpus in (1, 2, 4, 8):
            line = (f"[ap-sched] START phase=ap cpus={cpus} "
                    f"accepted_mask={(1 << cpus) - 1}")
            self.assertEqual(ap_sched.parse_ap_start(line),
                             (cpus, (1 << cpus) - 1, 'ap'))

    def test_start_rejects_missing_ap_downgrade(self):
        # a 4-CPU boot whose mask claims only 2 accepted APs must never
        # parse: a missing AP may not downgrade to PASS.
        self.assertIsNone(ap_sched.parse_ap_start(
            "[ap-sched] START phase=ap cpus=4 accepted_mask=3"))
        self.assertIsNone(ap_sched.parse_ap_start(
            "[ap-sched] START phase=ap cpus=2 accepted_mask=0"))
        self.assertIsNone(ap_sched.parse_ap_start(
            "[ap-sched] START phase=ap cpus=2 accepted_mask=x"))


class PositiveGateTests(unittest.TestCase):
    def _ok(self, text, cpus):
        return ap_sched.check_ap_positive_evidence(text, cpus)

    def test_complete_traces_pass(self):
        for cpus in (1, 2, 4, 8):
            ok, errors = self._ok(build_trace(cpus), cpus)
            self.assertEqual((ok, errors), (0, []), f"cpus={cpus}")

    def test_missing_cpu_rejected(self):
        text = build_trace(2).replace(
            case_line("yield", 1, {"tasks": 2, "yields": 64,
                                   "bad_canary": 0, "irq_switches": 0}) + "\n",
            "")
        ok, errors = self._ok(text, 2)
        self.assertNotEqual(ok, 0)
        self.assertTrue(any("yield cpu=1" in e for e in errors))

    def test_duplicate_cpu_rejected(self):
        dup = case_line("entry", 0, {"entries": 2, "wrong_cpu": 0,
                                     "bad_mask": 0, "bad_sp": 0,
                                     "bad_regs": 0})
        text = build_trace(2).replace(
            "[ap-sched] END phase=ap failed=0", dup + "\n" +
            "[ap-sched] END phase=ap failed=0")
        ok, errors = self._ok(text, 2)
        self.assertNotEqual(ok, 0)

    def test_broken_positive_evidence_rejected(self):
        """Every broken positive-gate trace must be rejected.

        One subTest per broken shape:

        * a worker that returned but whose stack was never released
          (half release);
        * the context allocation count is over-counted;
        * a bad admission mask was published;
        * the END record is missing;
        * the END record reports a failure;
        * the framework END record is missing.
        """
        cases = [
            ("half-release", 1, "stack_free=256", "stack_free=255"),
            ("resource-overcount", 1, "ctx_alloc=256", "ctx_alloc=257"),
            ("mask-error", 2, "bad_mask=0", "bad_mask=1"),
            ("missing-end", 1, "[ap-sched] END phase=ap failed=0\n", ""),
            ("failed-end", 1, "[ap-sched] END phase=ap failed=0",
             "[ap-sched] END phase=ap failed=1"),
            ("missing-framework-end", 1,
             "[TEST] END suite=kernel-selftest total=12 passed=12 "
             "failed=0 skipped=0\n",
             ""),
        ]
        for name, cpus, old, new in cases:
            with self.subTest(case=name):
                text = build_trace(cpus).replace(old, new)
                ok, errors = self._ok(text, cpus)
                self.assertNotEqual(ok, 0)

    def test_wrong_cpu_count_rejected(self):
        ok, errors = self._ok(build_trace(2), 4)
        self.assertNotEqual(ok, 0)

    def test_admission_on_nonzero_cpu_rejected(self):
        text = build_trace(2).replace(
            "[ap-sched] END phase=ap failed=0",
            case_line("admission", 1,
                      {"invalid_rejected": 1, "zero_publish": 1,
                       "unready_rejected": 1, "unready_na": 0}) + "\n" +
            "[ap-sched] END phase=ap failed=0")
        ok, errors = self._ok(text, 2)
        self.assertNotEqual(ok, 0)

    def test_up_na_semantics_pass_and_smp_na_rejected(self):
        ok, errors = self._ok(build_trace(1), 1)
        self.assertEqual((ok, errors), (0, []))
        # an SMP boot claiming na=1 (no-AP semantics) is a downgrade
        text = build_trace(2).replace("na=0", "na=1").replace(
            "ap_to_bsp=1", "ap_to_bsp=0").replace(
            "bsp_to_ap=1", "bsp_to_ap=0").replace(
            "ap_to_ap=1", "ap_to_ap=0")
        ok, errors = self._ok(text, 2)
        self.assertNotEqual(ok, 0)

    def test_unknown_and_malformed_lines_rejected(self):
        base = build_trace(1)
        # Non-[ap-sched] kernel output is tolerated (real serial logs
        # carry boot banners between protocol lines), but an unknown
        # CASE line and malformed values are rejected.
        ok, _ = self._ok(base.replace(
            "[ap-sched] END phase=ap failed=0",
            "[clocksource] active=true\n"
            "[ap-sched] END phase=ap failed=0"), 1)
        self.assertEqual(ok, 0)
        ok, _ = self._ok(base.replace(
            "[ap-sched] END phase=ap failed=0",
            case_line("bogus", 0, {"x": 1}) +
            "\n[ap-sched] END phase=ap failed=0"), 1)
        self.assertNotEqual(ok, 0)
        ok, _ = self._ok(base.replace("yields=64", "yields=abc"), 1)
        self.assertNotEqual(ok, 0)
        ok, _ = self._ok(base.replace("tasks=2", "tasks=2 tasks=2"), 1)
        self.assertNotEqual(ok, 0)




class WakeGateTests(unittest.TestCase):
    """P2 Task 4: the phase=wake envelope (P1-ready + six wake cases),
    per-CPU sgi rows and the UP NA shapes."""

    def _ok(self, text, cpus):
        return ap_sched.check_ap_positive_evidence(text, cpus, "wake")

    def _wake_trace(self, cpus):
        lines = build_trace(cpus).replace('phase=ap', 'phase=wake').splitlines()
        extra = []
        for cpu in (range(1, cpus) if cpus > 1 else (0,)):
            na = int(cpus == 1)
            rows = {
                'remote-wake': dict(rounds=100, completed=100, duplicate=0,
                                    explicit=100, scan=0, na=0),
                'wake-switch': dict(rounds=100, completed=100, duplicate=0,
                                    on_cpu_wakes=100, finish_enqueues=100, na=0),
                'idle-race': dict(before_check=100, after_check=100, at_wait=100,
                                  completed=300, lost=0, wfi_enter=100,
                                  wfi_return=100, masked=300, restored=300,
                                  na=0),
                'work-sleep': dict(ready_overlap=1, pending_before=100,
                                   after_wait=100, completed=201, bad_seq=0,
                                   masked=200, restored=200, na=0),
                'scan-fallback': dict(rounds=100, completed=100, explicit=0,
                                      scan=100, na=0),
            }
            for case, fields in rows.items():
                if na and case != 'scan-fallback':
                    fields = {key: int(key == 'na') for key in fields}
                extra.append(case_line(case, cpu, fields).replace('phase=ap', 'phase=wake'))
        for cpu in range(cpus):
            extra.append(case_line('sgi', cpu, dict(handler=3, eoi=3, bad_iar=0,
                              irq_switches=0, tlb_ack_ok=1)).replace('phase=ap', 'phase=wake'))
        lines[-2:-2] = extra
        return '\n'.join(lines) + '\n'

    def test_case_phase_must_match_envelope(self):
        text = self._wake_trace(2).replace('phase=wake case=entry', 'phase=ap case=entry')
        self.assertNotEqual(self._ok(text, 2)[0], 0)

    def test_wake_inherits_every_p1_case(self):
        lines = self._wake_trace(2).splitlines()
        text = '\n'.join(line for line in lines if 'case=reap ' not in line)
        self.assertNotEqual(self._ok(text, 2)[0], 0)

    def test_each_ap_requires_wake_evidence(self):
        text = '\n'.join(line for line in self._wake_trace(4).splitlines()
                         if 'case=remote-wake cpu=2 ' not in line)
        self.assertNotEqual(self._ok(text, 4)[0], 0)

    def test_unknown_field_and_cpu_rejected(self):
        for text in (self._wake_trace(2).replace('case=ready cpu=1', 'case=ready cpu=7'),
                     self._wake_trace(2).replace('bad_seq=0', 'bad_seq=0 invented=1')):
            self.assertNotEqual(self._ok(text, 2)[0], 0)

    def test_duplicate_end_and_outside_case_rejected(self):
        trace = self._wake_trace(2)
        for suffix in ('[ap-sched] END phase=wake failed=0\n',
                       '[ap-sched] phase=wake case=sgi cpu=1 handler=3 eoi=3 bad_iar=0 irq_switches=0 tlb_ack_ok=1\n'):
            self.assertNotEqual(self._ok(trace + suffix, 2)[0], 0)

    def test_complete_wake_traces_pass(self):
        for cpus in (1, 2, 4, 8):
            ok, errors = self._ok(self._wake_trace(cpus), cpus)
            self.assertEqual((ok, errors), (0, []), f"cpus={cpus}")

    def test_broken_wake_evidence_rejected(self):
        """Every broken wake-gate trace must be rejected.

        One subTest per broken shape:

        * the trace carries the ap phase instead of the wake phase;
        * the masked-window field is missing;
        * an explicit wake is backed by a scan fallback;
        * a completed count is short by one;
        * the EOI count does not match the handler count.
        """
        cases = [
            ("wrong-phase", "phase=wake", "phase=ap"),
            ("missing-mask-field", " masked=300", ""),
            ("explicit-backed-by-scan", "scan=0", "scan=50"),
            ("completed-short-by-one", "completed=100", "completed=99"),
            ("eoi-mismatch", "eoi=3", "eoi=2"),
        ]
        for name, old, new in cases:
            with self.subTest(case=name):
                text = self._wake_trace(2).replace(old, new)
                ok, errors = self._ok(text, 2)
                self.assertNotEqual(ok, 0)

    def test_unprotected_window_rejected(self):
        """A window that was not masked (or not restored) is a hard
        failure: the periodic tick could have rescued the window."""
        for old, new in (('masked=300', 'masked=0'),
                         ('restored=300', 'restored=0'),
                         ('masked=200', 'masked=199'),
                         ('restored=200', 'restored=0')):
            with self.subTest(old=old, new=new):
                text = self._wake_trace(2).replace(old, new)
                ok, errors = self._ok(text, 2)
                self.assertNotEqual(ok, 0)

    def test_missing_ap_sgi_row_rejected(self):
        text = self._wake_trace(2).replace(
            case_line("sgi", 1, {"handler": 3, "eoi": 3, "bad_iar": 0,
                                 "irq_switches": 0,
                                 "tlb_ack_ok": 1}).replace("phase=ap", "phase=wake") + "\n", "")
        ok, errors = self._ok(text, 2)
        self.assertNotEqual(ok, 0)

    def test_na_pseudo_success_rejected(self):
        # a 2-CPU boot claiming the UP na=1 shape is a downgrade
        text = self._wake_trace(2).replace("na=0", "na=1").replace(
            "rounds=100", "rounds=0").replace(
            "explicit=100", "explicit=0").replace(
            "scan=100", "scan=0").replace(
            "on_cpu_wakes=100", "on_cpu_wakes=0").replace(
            "finish_enqueues=100", "finish_enqueues=0").replace(
            "before_check=100", "before_check=0").replace(
            "after_check=100", "after_check=0").replace(
            "at_wait=100", "at_wait=0").replace(
            "completed=300", "completed=0").replace(
            "completed=200", "completed=0").replace(
            "ready_overlap=1", "ready_overlap=0").replace(
            "pending_before=100", "pending_before=0").replace(
            "after_wait=100", "after_wait=0").replace(
            "wfi_enter=100", "wfi_enter=0").replace(
            "wfi_return=100", "wfi_return=0")
        ok, errors = self._ok(text, 2)
        self.assertNotEqual(ok, 0)

class PreparedElfAuditTests(unittest.TestCase):
    def test_prepared_elf_wait_instructions_are_audited(self):
        from unittest import mock
        import tempfile
        import types
        with tempfile.TemporaryDirectory() as directory:
            elf = Path(directory) / 'kernel.elf'
            elf.write_bytes(b'ELF')
            with mock.patch.object(ap_sched.subprocess, 'run', return_value=types.SimpleNamespace(
                    returncode=0, stdout='0000 <aarch64_idle_wait_irq>:\n  0:\tdsb\tsy\n  4:\twfi\n  8:\tret\n', stderr='')) as run:
                self.assertEqual(ap_sched.audit_idle_wait_elf(elf, 'llvm-objdump'), (1, '', None))
                self.assertIn('--disassemble-symbols=aarch64_idle_wait_irq', run.call_args.args[0])
            self.assertEqual(ap_sched.audit_idle_wait_elf(elf.parent / 'absent', 'llvm-objdump')[0], 0)


# ==========================================================================
# Merged from qemutests/test_aarch64_sched_tick.py
# ==========================================================================

import os
import stat
import subprocess
import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path


_aarch64_sched_tick___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_sched_tick___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_sched_tick___ROOT))

from qemutests import aarch64_sched_tick as _aarch64_sched_tick__runner  # noqa: E402


def _elf_bytes(machine=_aarch64_sched_tick__runner.EM_AARCH64):
    """A minimal ELF64 little-endian header with the given e_machine."""
    header = bytearray(64)
    header[0:4] = b"\x7fELF"
    header[4] = 2          # ELFCLASS64
    header[5] = 1          # ELFDATA2LSB
    header[6] = 1          # EV_CURRENT
    header[16:18] = (2).to_bytes(2, "little")   # e_type = ET_EXEC
    header[18:20] = machine.to_bytes(2, "little")
    return bytes(header)


class EvidenceParserTests(unittest.TestCase):
    """The strict evidence gate."""

    def _ok(self, text, cpus):
        return _aarch64_sched_tick__runner.parse_sched_tick_evidence(text, cpus)

    def _good(self, cpus=2):
        return _aarch64_sched_tick__runner._fixture(cpus)

    def _bad(self, text, cpus=2):
        ok, errors = self._ok(text, cpus)
        self.assertFalse(ok, errors)
        self.assertTrue(errors)

    def test_complete_traces_pass(self):
        for cpus in (1, 2, 4, 8):
            ok, errors = self._ok(self._good(cpus), cpus)
            self.assertTrue(ok, errors)
            self.assertEqual(errors, [], f"cpus={cpus}")

    def test_broken_traces_rejected(self):
        """Every broken per-CPU tick trace must be rejected by the gate.

        One subTest per broken trace shape.  Each case rewrites one line
        of the good fixture and asserts that the evidence parser refuses
        the result (ok is false and the error list is non-empty):

        * a dropped AP row and a duplicated CPU row;
        * a mixed-round row -- a row of one case carrying another case's
          fields is rejected by the frozen per-case schema;
        * an AP that claims a global tick, and an empty window
          (0 == 0 + 0) which proves nothing and is rejected;
        * a BSP whose local samples, or whose jiffies delta, disagree with
          the global tick count -- every BSP tick IS a global tick;
        * busy and runtime that disagree;
        * a switch inside the deadline IRQ window;
        * a missing END and a failed END;
        * an unknown case ID;
        * the wrong SMP count;
        * a missing field, an unknown field and a negative field value;
        * a CPU index outside the range.
        """
        cases = [
            ("missing-ap-row",
             "[sched-tick] case=tick-busy cpu=1 samples=7 busy=7 idle=0 "
             "runtime=7 vruntime=7\n",
             ""),
            ("duplicate-cpu-row",
             "[sched-tick] case=tick-busy cpu=1 samples=7 busy=7 idle=0 "
             "runtime=7 vruntime=7\n",
             "[sched-tick] case=tick-busy cpu=1 samples=7 busy=7 idle=0 "
             "runtime=7 vruntime=7\n"
             "[sched-tick] case=tick-busy cpu=1 samples=9 busy=9 idle=0 "
             "runtime=9 vruntime=9\n"),
            ("mixed-round-rows",
             "[sched-tick] case=tick-busy cpu=0 samples=7 busy=7 idle=0 "
             "runtime=7 vruntime=7",
             "[sched-tick] case=tick-busy cpu=0 started=1 valid=1 hz=100"),
            ("ap-global-tick",
             "case=tick-global cpu=1 local_samples=10 busy=7 idle=3 "
             "global_ticks=0",
             "case=tick-global cpu=1 local_samples=10 busy=7 idle=3 "
             "global_ticks=4"),
            ("empty-global-window",
             "case=tick-global cpu=1 local_samples=10 busy=7 idle=3 "
             "global_ticks=0",
             "case=tick-global cpu=1 local_samples=0 busy=0 idle=0 "
             "global_ticks=0"),
            ("bsp-local-samples-must-match-global-ticks",
             "case=tick-global cpu=0 local_samples=10 busy=7 idle=3 "
             "global_ticks=10 jiffies_delta=10",
             "case=tick-global cpu=0 local_samples=10 busy=7 idle=3 "
             "global_ticks=4 jiffies_delta=4"),
            ("bsp-jiffies-delta-must-match-global-ticks",
             "case=tick-global cpu=0 local_samples=10 busy=7 idle=3 "
             "global_ticks=10 jiffies_delta=10",
             "case=tick-global cpu=0 local_samples=10 busy=7 idle=3 "
             "global_ticks=10 jiffies_delta=9"),
            ("busy-runtime-mismatch",
             "case=tick-busy cpu=0 samples=7 busy=7 idle=0 runtime=7 "
             "vruntime=7",
             "case=tick-busy cpu=0 samples=7 busy=7 idle=0 runtime=8 "
             "vruntime=7"),
            ("irq-switches",
             "case=tick-deadline cpu=0 need=1 irq_switches=0",
             "case=tick-deadline cpu=0 need=1 irq_switches=1"),
            ("missing-end",
             "[sched-tick] END failed=0\n",
             ""),
            ("failed-end",
             "[sched-tick] END failed=0",
             "[sched-tick] END failed=1"),
            ("unknown-case-id",
             "[sched-tick] case=tick-ready cpu=0",
             "[sched-tick] case=tick-ghost cpu=0"),
            ("wrong-smp-count",
             "[sched-tick] START cpus=2",
             "[sched-tick] START cpus=4"),
            ("missing-field",
             " started=1 valid=1 hz=100",
             " valid=1 hz=100"),
            ("unknown-field",
             " started=1 valid=1 hz=100",
             " started=1 valid=1 hz=100 invented=1"),
            ("negative-value",
             " started=1 valid=1 hz=100",
             " started=1 valid=1 hz=-100"),
            ("out-of-range-cpu",
             "case=tick-busy cpu=1",
             "case=tick-busy cpu=9"),
        ]
        for name, old, new in cases:
            with self.subTest(case=name):
                self._bad(self._good().replace(old, new))

    def test_duplicate_case_line_rejected(self):
        self._bad(self._good() +
                  "[sched-tick] case=tick-ready cpu=0 started=1 valid=1 hz=100\n")

    def test_wrong_admission_mask_rejected(self):
        for mask in ("1", "7"):
            with self.subTest(mask=mask):
                self._bad(self._good().replace("accepted_mask=3",
                                               f"accepted_mask={mask}"))

    def test_fatal_and_panic_rejected(self):
        for marker in ("[aarch64] context fatal code=1 sp=0x1 base=0x2 top=0x3\n",
                       "kernel panic - not syncing: boom\n"):
            with self.subTest(marker=marker):
                self._bad(self._good() + marker)

    def test_failed_late_case_rejected(self):
        text = self._good().replace("[TEST] PASS tick-busy",
                                    "[TEST] FAIL tick-busy reason=boom")
        text = text.replace(f"passed={len(_aarch64_sched_tick__runner.EXPECTED_IDS)} failed=0",
                            f"passed={len(_aarch64_sched_tick__runner.EXPECTED_IDS) - 1} failed=1")
        self._bad(text)

    def test_missing_late_case_rejected(self):
        text = self._good().replace("[TEST] BEGIN tick-yield\n", "")
        text = text.replace("[TEST] PASS tick-yield\n", "")
        text = text.replace(f"expected={len(_aarch64_sched_tick__runner.EXPECTED_IDS)}",
                            f"expected={len(_aarch64_sched_tick__runner.EXPECTED_IDS) - 1}")
        text = text.replace(f"total={len(_aarch64_sched_tick__runner.EXPECTED_IDS)} "
                            f"passed={len(_aarch64_sched_tick__runner.EXPECTED_IDS)}",
                            f"total={len(_aarch64_sched_tick__runner.EXPECTED_IDS) - 1} "
                            f"passed={len(_aarch64_sched_tick__runner.EXPECTED_IDS) - 1}")
        self._bad(text)

    def test_evidence_after_record_late_rejected(self):
        text = self._good().replace(
            "[sched-tick] case=tick-ready cpu=0 started=1 valid=1 hz=100\n", "")
        text = text.replace(
            "[TEST] PASS tick-ready\n",
            "[TEST] PASS tick-ready\n"
            "[sched-tick] case=tick-ready cpu=0 started=1 valid=1 hz=100\n")
        self._bad(text)

    def test_end_before_selftest_end_rejected(self):
        text = self._good().replace(
            "[TEST] END suite=kernel-selftest",
            "[sched-tick] END failed=0\n[TEST] END suite=kernel-selftest")
        text = text.replace("[sched-tick] END failed=0\n[sched-tick] END "
                             "failed=0\n", "[sched-tick] END failed=0\n")
        self._bad(text)

    def test_empty_trace_rejected(self):
        self._bad("")

    def test_single_cpu_remote_is_na(self):
        ok, errors = self._ok(self._good(1), 1)
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [])
        # A single-CPU boot may not claim a real remote observation.
        self._bad(self._good(1).replace(
            "case=tick-remote cpu=0 sgi_ok=0 tlb_ok=0 wfi_enter=0 "
            "timer_live=0 na=1",
            "case=tick-remote cpu=0 sgi_ok=1 tlb_ok=1 wfi_enter=1 "
            "timer_live=1 na=0"))


class ArtifactAuditTests(unittest.TestCase):
    """The artifact audit: content and provenance, never the file name."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.build = self.root / "build" / "aarch64-clang"
        (self.build / "kernel" / "sched-tick").mkdir(parents=True)
        (self.build / "image" / "sched-tick").mkdir(parents=True)
        self.elf = self.build / "kernel" / "sched-tick" / "kernel.elf"
        self.elf.write_bytes(_elf_bytes())
        self.image = self.build / "image" / "sched-tick" / "disk.img"
        self.image.write_bytes(b"image")
        self.firmware = self.build / "image" / "sched-tick" / "QEMU_EFI.fd"
        self.firmware.write_bytes(b"firmware")
        self.nm = self.root / "fake-nm"
        self.nm.write_text(
            "#!/bin/sh\n"
            "for s in " + " ".join(_aarch64_sched_tick__runner.TICK_SYMBOLS) + "; do\n"
            "  echo \"0000000000000000 T $s\"\n"
            "done\n")
        self.nm.chmod(self.nm.stat().st_mode | stat.S_IEXEC)

    def tearDown(self):
        self.tmp.cleanup()

    def _audit(self, **kwargs):
        params = dict(llvm_nm=str(self.nm), build_dir=str(self.build),
                      profile="aarch64-clang", image=str(self.image),
                      firmware=str(self.firmware), elf=str(self.elf))
        params.update(kwargs)
        return _aarch64_sched_tick__runner.audit_artifacts(**params)

    def test_valid_artifacts_pass(self):
        ok, errors, records = self._audit()
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [], records)

    def test_valid_artifacts_unified_firmware_pass(self):
        unified_firmware = self.build / "firmware" / "QEMU_EFI.fd"
        unified_firmware.parent.mkdir(parents=True, exist_ok=True)
        unified_firmware.write_bytes(b"firmware")
        ok, errors, records = self._audit(firmware=str(unified_firmware))
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [], records)

    def test_not_an_aarch64_elf_rejected(self):
        self.elf.write_bytes(_elf_bytes(machine=62))     # EM_X86_64
        ok, errors, _ = self._audit()
        self.assertFalse(ok)

    def test_non_elf_rejected(self):
        self.elf.write_bytes(b"not an elf at all")
        ok, errors, _ = self._audit()
        self.assertFalse(ok)

    def test_missing_dedicated_symbol_rejected(self):
        self.nm.write_text("#!/bin/sh\necho '0000000000000000 T other'\n")
        self.nm.chmod(self.nm.stat().st_mode | stat.S_IEXEC)
        ok, errors, _ = self._audit()
        self.assertFalse(ok)

    def test_wrong_variant_directory_rejected(self):
        other = self.build / "image" / "sched"
        other.mkdir(parents=True)
        shutil_image = self.image
        image = other / "disk.img"
        image.write_bytes(b"image")
        ok, errors, _ = self._audit(image=str(image))
        self.assertFalse(ok)

    def test_wrong_profile_rejected(self):
        ok, errors, _ = self._audit(profile="x86_64-clang")
        self.assertFalse(ok)

    def test_missing_file_rejected(self):
        ok, errors, _ = self._audit(elf=str(self.build / "kernel" /
                                            "sched-tick" / "absent.elf"))
        self.assertFalse(ok)

    def test_symbol_leak_into_ordinary_product_rejected(self):
        ordinary = self.build / "kernel" / "kernel.elf"
        ordinary.write_bytes(_elf_bytes())
        ok, errors, _ = self._audit()
        self.assertFalse(ok)


class BootBehaviourTests(unittest.TestCase):
    """The live-boot behaviour: the absolute deadline and the drain."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.log_dir = self.root / "logs"
        self.log_dir.mkdir()

    def tearDown(self):
        self.tmp.cleanup()

    def _fake_qemu(self, body):
        script = self.root / "fake-qemu"
        script.write_text("#!/bin/sh\n" + body)
        script.chmod(script.stat().st_mode | stat.S_IEXEC)
        return str(script)

    def _args(self, qemu):
        image = self.root / "image.img"
        image.write_bytes(b"image")
        firmware = self.root / "QEMU_EFI.fd"
        firmware.write_bytes(b"firmware")
        return Namespace(qemu=qemu, image=str(image), firmware=str(firmware),
                         elf=str(image), build_dir=None,
                         profile="aarch64-clang", log_dir=str(self.log_dir))

    def test_continuous_ticks_cannot_extend_the_deadline(self):
        """A fake QEMU that never stops printing ticks must still hit the
        absolute budget (shortened here — the unit test must not really
        wait 120 s)."""
        qemu = self._fake_qemu(
            'i=0\nwhile :; do echo "[tick] $i"; i=$((i+1)); sleep 0.05; done\n')
        args = self._args(qemu)
        code = _aarch64_sched_tick__runner.run_boot(args, cpus=2, repetition=1, deadline_s=2.0,
                               dtb_factory=lambda q, d, c: str(self.root /
                                                               "fake.dtb"))
        self.assertEqual(code, 1)
        metadata = (self.log_dir / "cpus-2-run-1" / "metadata.json").read_text()
        self.assertIn('"timeout": true', metadata)

    def test_qemu_exit_before_the_drain_is_a_failure(self):
        qemu = self._fake_qemu('echo "[sched-tick] END failed=0"\n')
        args = self._args(qemu)
        code = _aarch64_sched_tick__runner.run_boot(args, cpus=2, repetition=1, deadline_s=5.0,
                               dtb_factory=lambda q, d, c: str(self.root /
                                                               "fake.dtb"))
        self.assertEqual(code, 1)

    def test_a_complete_trace_passes(self):
        """A boot that publishes the whole evidence batch and stays alive
        (like the real ``-no-shutdown`` QEMU) is accepted."""
        qemu = self._fake_qemu(
            'cat "' + str(self.root / "trace.txt") + '"\nsleep 30\n')
        (self.root / "trace.txt").write_text(_aarch64_sched_tick__runner._fixture(2))
        args = self._args(qemu)
        code = _aarch64_sched_tick__runner.run_boot(args, cpus=2, repetition=1, deadline_s=10.0,
                               dtb_factory=lambda q, d, c: str(self.root /
                                                               "fake.dtb"))
        self.assertEqual(code, 0)


class SelfTestEntryPointTests(unittest.TestCase):
    def test_module_self_test_passes(self):
        _aarch64_sched_tick__runner.self_test()


class SelectorMatrixTests(unittest.TestCase):
    """The build-selector contract of the tick variant (Task 4 Step 1).

    ``AARCH64_SCHED_TICK_TEST=1`` is a compile-affecting variant like
    every other aarch64 test variant: it needs ``KERNEL_SELFTEST=1``,
    it refuses every other variant, only the value ``1`` is accepted,
    and the x86_64 profile rejects it outright.  ``make -n`` evaluates
    the parse-time gates without building anything.
    """

    AARCH64_TARGET = "kernel"

    def _make(self, *args, profile="aarch64-clang", target=None):
        return subprocess.run(
            ["make", "-n", f"PROFILE={profile}", *args,
             target or self.AARCH64_TARGET],
            cwd=_aarch64_sched_tick___ROOT, capture_output=True, text=True, timeout=180)

    def test_tick_selector_alone_is_accepted(self):
        proc = self._make("KERNEL_SELFTEST=1", "AARCH64_SCHED_TICK_TEST=1")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("AARCH64_SCHED_TICK_TEST=1", proc.stdout)
        self.assertIn("-DAARCH64_SCHED_TICK_TEST=1", proc.stdout)
        # The variant owns an ISOLATED kernel tree.
        self.assertIn("kernel/sched-tick", proc.stdout)

    def test_invalid_tick_selector_combinations_rejected(self):
        """Every invalid combination of the tick selector must fail the
        build gate and name the selector in the error output.

        * the tick variant without its mandatory KERNEL_SELFTEST=1;
        * an invalid selector value (AARCH64_SCHED_TICK_TEST=2);
        * the x86_64 profile, which does not know the aarch64 variant.
        """
        cases = [
            ("missing-kernel-selftest",
             ("AARCH64_SCHED_TICK_TEST=1",), {}),
            ("invalid-selector-value",
             ("KERNEL_SELFTEST=1", "AARCH64_SCHED_TICK_TEST=2"), {}),
            ("x86-profile",
             ("KERNEL_SELFTEST=1", "AARCH64_SCHED_TICK_TEST=1"),
             {"profile": "x86_64-clang", "target": "kernel.bin"}),
        ]
        for name, args, kwargs in cases:
            with self.subTest(case=name):
                proc = self._make(*args, **kwargs)
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn("AARCH64_SCHED_TICK_TEST", proc.stderr)

    def test_tick_selector_conflicts_with_every_other_variant(self):
        conflicts = (
            "AARCH64_SCHED_TEST=positive",
            "AARCH64_AP_SCHED_TEST=ap",
            "KERNEL_TEST_FORCE_NO_RNDRRS=1",
            "OS01_SYSTEST=1",
        )
        for conflict in conflicts:
            with self.subTest(conflict=conflict):
                proc = self._make("KERNEL_SELFTEST=1",
                                  "AARCH64_SCHED_TICK_TEST=1", conflict)
                self.assertNotEqual(proc.returncode, 0, proc.stdout)
                self.assertIn("AARCH64_SCHED_TICK_TEST", proc.stderr)

    def test_mode_sched_tick_sets_its_own_selector(self):
        proc = subprocess.run(
            ["make", "-n", "PROFILE=aarch64-clang", "test-aarch64",
             "MODE=sched-tick"],
            cwd=_aarch64_sched_tick___ROOT, capture_output=True, text=True, timeout=300)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("AARCH64_SCHED_TICK_TEST=1", proc.stdout)
        self.assertIn("qemutests/aarch64_sched_tick.py", proc.stdout)

    def test_mode_sched_tick_rejects_foreign_overrides(self):
        for override in ("KERNEL_SELFTEST=1",
                         "AARCH64_SCHED_TEST=positive",
                         "AARCH64_AP_SCHED_TEST=ap"):
            with self.subTest(override=override):
                proc = subprocess.run(
                    ["make", "-n", "PROFILE=aarch64-clang", "test-aarch64",
                     "MODE=sched-tick", "KERNEL_SELFTEST=1", override],
                    cwd=_aarch64_sched_tick___ROOT, capture_output=True, text=True, timeout=300)
                self.assertNotEqual(proc.returncode, 0, proc.stdout)
                self.assertIn("sched-tick", proc.stderr)


# ==========================================================================
# Merged from qemutests/test_aarch64_el0_selftest.py
# ==========================================================================

import json
import sys
import unittest
from pathlib import Path
from unittest import mock


_aarch64_el0_selftest___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_el0_selftest___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_el0_selftest___ROOT))

from qemutests import aarch64_el0_selftest as _aarch64_el0_selftest__runner  # noqa: E402
from qemutests.harness.proto_v2 import TestChanReader, format_v2_frame  # noqa: E402


def _make_v2_stream(cases: dict[str, str], include_end: bool = True) -> bytes:
    seq = 0
    chunks: list[bytes] = []

    def emit(payload: dict) -> None:
        nonlocal seq
        chunks.append(format_v2_frame(seq, payload))
        seq += 1

    emit({"ev": "start", "id": "kernel-selftest"})
    for cid in cases:
        emit({"ev": "select", "id": cid})
    for cid, status in cases.items():
        emit({"ev": "pass" if status == "PASS" else "fail", "id": cid})
    if include_end:
        emit({"ev": "end", "id": "kernel-selftest"})
    return b"".join(chunks)


class _FakeMachineSession:
    def __init__(self, v2_bytes: bytes):
        self._v2_bytes = v2_bytes
        self.stopped = False
        self.forensics: list[str] = []

    def __call__(self, profile, *, run_dir: Path):
        self.profile = profile
        self.run_dir = Path(run_dir)
        self.testchan_log = self.run_dir / "testchan.log"
        self.reader = TestChanReader(self.testchan_log)
        return self

    def start(self) -> None:
        if self._v2_bytes:
            self.testchan_log.write_bytes(self._v2_bytes)

    def wait_for_event(self, ev_type: str, *, case_id=None, timeout: float = 30.0):
        for ev in self.reader.poll():
            p = ev.payload
            if (p.get("ev") or p.get("type")) == ev_type:
                return p
        return None

    def finish_testchan(self):
        return self.reader.finish()

    def capture_failure(self, reason: str, panic_event=None) -> dict:
        self.forensics.append(reason)
        data = {"reason": reason}
        (self.run_dir / "forensics.json").write_text(json.dumps(data))
        return data

    def stop(self) -> None:
        self.stopped = True


class Aarch64El0SelftestTest(unittest.TestCase):
    def _run_with_fake(self, fake: _FakeMachineSession) -> tuple[bool, str]:
        with mock.patch.object(_aarch64_el0_selftest__runner, "generate_diagnostic_dtb",
                               return_value="virt.dtb"):
            ok, msg = _aarch64_el0_selftest__runner.run_el0_selftest(
                "disk.img", "fw.fd", timeout=75.0, session_factory=fake
            )
        self.assertTrue(fake.stopped)
        self.assertEqual(fake.profile.arch, "aarch64")
        self.assertEqual(fake.profile.cpus, 2)
        self.assertTrue(fake.profile.pvpanic)
        return ok, msg

    def test_full_pass(self) -> None:
        stream = _make_v2_stream({
            "aarch64_user_vm": "PASS",
            "aarch64_user_exec": "PASS",
            "aarch64_user_waitpid": "PASS",
            "exec_retire": "PASS",
        })
        fake = _FakeMachineSession(stream)
        ok, msg = self._run_with_fake(fake)
        self.assertTrue(ok, msg)
        self.assertIn("PASS:", msg)
        self.assertEqual(fake.forensics, [])

    def test_failure_modes_fail(self) -> None:
        cases = [
            ("missing_required_case_fails",
             _make_v2_stream({
                 "aarch64_user_vm": "PASS",
                 "aarch64_user_exec": "PASS",
                 "aarch64_user_waitpid": "PASS",
             }),
             "exec_retire"),
            ("missing_waitpid_case_fails",
             _make_v2_stream({
                 "aarch64_user_vm": "PASS",
                 "aarch64_user_exec": "PASS",
                 "exec_retire": "PASS",
             }),
             "aarch64_user_waitpid"),
            ("failed_case_fails",
             _make_v2_stream({
                 "aarch64_user_vm": "FAIL",
                 "aarch64_user_exec": "PASS",
                 "aarch64_user_waitpid": "PASS",
                 "exec_retire": "PASS",
             }),
             "FAIL:"),
            ("timeout_fails",
             _make_v2_stream({
                 "aarch64_user_vm": "PASS",
                 "aarch64_user_exec": "PASS",
                 "aarch64_user_waitpid": "PASS",
                 "exec_retire": "PASS",
             }, include_end=False),
             "timed out"),
        ]
        for name, stream, needle in cases:
            with self.subTest(case=name):
                fake = _FakeMachineSession(stream)
                ok, msg = self._run_with_fake(fake)
                self.assertFalse(ok)
                self.assertIn(needle, msg)
                self.assertTrue(fake.forensics)


if __name__ == "__main__":
    import unittest
    unittest.main()
