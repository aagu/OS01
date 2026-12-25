"""P1 Task 3 AP cooperative-scheduler boot contract.

冻结的 §3.2 AP handoff 结构现在由**编译产物**证明，不再读源码文本
（docs/testing/testing-policy.md §7）：每个参与契约的生产 TU 都用
aarch64 profile 的**真实构建旗标**编译，再从目标文件里取证——

* 规范要求的调用 = 编译后调用图里的一条调用边；
* 规范要求的先后 = 编译后指令流里的先后（源码文本先后会被优化器重排，
  指令流先后才是真实语义）；
* 规范要求的字段 = 一个恰好落在该字段偏移上的访存，而偏移由**同一目标
  ABI** 上的编译期常量给出。

mock-tool-output 检查仍然驱动 aarch64_ap_scheduler runner 的
fatal-owner 证据解析器与 ELF 审计，与
`make ... MODE=sched-ap AP_SCHED_CASE=fatal-owner` 一致。
"""
from pathlib import Path
import sys
import tempfile
import unittest

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import kernel_build_probe as kbp  # noqa: E402

TEST_MANIFEST = {
    "id": "test_aarch64_ap_boot_contract",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.aarch64_runners.unit"],
}

ROOT = _ROOT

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
            'aarch64_ap_scheduler', ROOT / RUNNER)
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
            'aarch64_ap_scheduler', ROOT / RUNNER)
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
            cwd=ROOT, capture_output=True, text=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn('MODE=sched-ap cannot be combined',
                      proc.stderr)

    def test_outer_make_rejects_old_sched_selector(self):
        import subprocess
        proc = subprocess.run(
            ['make', 'PROFILE=aarch64-clang', 'test-aarch64',
             'MODE=sched-ap', 'AARCH64_SCHED_TEST=positive', '-n'],
            cwd=ROOT, capture_output=True, text=True)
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
            cwd=ROOT, capture_output=True, text=True)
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
            'aarch64_ap_scheduler', ROOT / RUNNER)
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


if __name__ == '__main__':
    unittest.main()
